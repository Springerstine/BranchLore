#include "adapters/sqlite.hpp"
#include "core/call_graph.hpp"

#include <set>

namespace lore {
namespace {
// Before the snapshot of an index that lacks files since a command that does not update the index removed them.
constexpr string_view reduced = "reduced:";

class Excluded {
    std::set<string_view> paths;
public:
    explicit Excluded(const Inventory& inv) {
        for (const auto& entry : inv.exclusions) paths.insert(entry.path);
    }
    // The path itself may be excluded, or a folder above it.
    bool operator()(string_view path) const {
        for (auto end = path.size(); end != string_view::npos; end = path.rfind('/', end - 1))
            if (paths.contains(path.substr(0, end))) return true;
        return false;
    }
};

class Removal {
    Statement doc, spans, syntax;
public:
    explicit Removal(Database& db) : doc(db, "DELETE FROM docs WHERE path=?"), spans(db, "DELETE FROM spans WHERE path=?"),
                                     syntax(db, "DELETE FROM syntax_outputs WHERE path=?") {}
    void operator()(const string& path) {
        for (auto* statement : {&doc, &spans, &syntax}) {
            statement->bind(1, path);
            statement->write();
        }
    }
};

// Deleting a row leaves its words in the search index, and receipts copy lines.
constexpr auto forget_removed = "INSERT INTO docs(docs) VALUES('optimize'); DELETE FROM receipts";
}

bool drop_excluded(Database& db, const Inventory& inv) {
    if (inv.exclusions.empty()) return false;
    const Excluded now_excluded(inv);
    std::vector<string> gone;
    {
        Statement old(db, "SELECT path FROM docs");
        while (old.row())
            // A file with a line that is too long is listed too, and stays in the index.
            if (auto path = old.text(0); !inv.files.contains(path) && now_excluded(path)) gone.push_back(std::move(path));
    }
    // Graph tables can hold a path that never reached docs, for example a file
    // the index skipped. Exclusion still has to drop that source text.
    drop_call_graph_path(db, "");
    std::set<string> graph_gone;
    auto consider = [&](string path) {
        if (!path.empty() && !inv.files.contains(path) && now_excluded(path)) graph_gone.insert(std::move(path));
    };
    {
        Statement defs(db, "SELECT path FROM call_graph_defs");
        while (defs.row()) consider(defs.text(0));
    }
    {
        Statement sites(db, "SELECT path FROM call_graph_sites");
        while (sites.row()) consider(sites.text(0));
    }
    {
        Statement edges(db, "SELECT caller_path, callee_path FROM call_graph_edges");
        while (edges.row()) {
            consider(edges.text(0));
            consider(edges.text(1));
        }
    }
    if (gone.empty() && graph_gone.empty()) return false;
    Removal remove(db);
    for (const auto& path : gone) {
        remove(path);
        drop_call_graph_path(db, path);
    }
    for (const auto& path : graph_gone) drop_call_graph_path(db, path);
    if (!gone.empty()) db.exec(forget_removed);
    Statement mark(db, "UPDATE meta SET snapshot=?1 || snapshot,staged_digest='' WHERE snapshot NOT LIKE ?1 || '%'");
    mark.bind(1, reduced);
    mark.write();
    db.request_erase();
    return true;
}

bool update_files(Database& db, const Inventory& inv, Embeddings& embeddings, bool replace) {
    std::set<string> reused;
    std::vector<string> removed;
    const Excluded now_excluded(inv);
    bool left = replace, erase = false;
    if (replace) {
        {
            Statement old(db, "SELECT path FROM docs");
            while (old.row()) erase = erase || now_excluded(old.text(0));
        }
        db.exec("DELETE FROM docs; DELETE FROM spans; DELETE FROM syntax_outputs");
    } else {
        Statement old(db, "SELECT path,body FROM docs ORDER BY path");
        while (old.row()) {
            auto path = old.text(0);
            auto current = inv.files.find(path);
            if (current != inv.files.end() && current->second == old.text(1)) reused.insert(path);
            else removed.push_back(path);
        }
    }
    Removal remove(db);
    size_t changed = inv.files.size() - reused.size();
    for (const auto& path : removed) {
        if (!inv.files.contains(path)) {
            ++changed;
            left = true;
            erase = erase || now_excluded(path);
        }
        remove(path);
    }
    // Even reused lines cannot be expanded with a handle from a different snapshot.
    if (!reused.empty()) db.exec("UPDATE spans SET handle=lower(hex(randomblob(16)))");
    Statement file(db, "INSERT INTO docs(path,body) VALUES(?,?)");
    Statement span(db, "INSERT INTO spans VALUES(?,?,?,lower(hex(randomblob(16))),?)");
    struct Pending {
        string_view path, line;
        int number = 0;
    };
    std::vector<Pending> pending;
    auto flush = [&]() {
        if (pending.empty()) return;
        std::vector<std::vector<float>> vectors;
        if (!embeddings.key.empty()) {
            std::vector<string> texts;
            texts.reserve(pending.size());
            for (const auto& item : pending) texts.push_back(string(item.path) + "\n" + string(item.line));
            vectors = embeddings.encode_many(texts, false);
            if (vectors.size() != pending.size()) throw Error("incompatible_vectors");
        }
        for (size_t i = 0; i < pending.size(); ++i) {
            span.bind(1, pending[i].path);
            span.bind(2, pending[i].number);
            span.bind(3, pending[i].line);
            if (!embeddings.key.empty()) span.bind(4, vectors[i]);
            span.write();
        }
        pending.clear();
    };
    for (const auto& [path, text] : inv.files) {
        if (reused.contains(path)) continue;
        file.bind(1, path);
        file.bind(2, text);
        file.write();
        each_line(text, [&](int number, string_view line) {
            pending.push_back({path, line, number});
            if (pending.size() == 32) flush();
        });
    }
    flush();
    if (left) db.exec(forget_removed);
    string prior;
    {
        Statement current(db, "SELECT snapshot FROM meta");
        if (!current.row()) throw Error("storage_corrupt");
        prior = current.text(0);
        if (prior.starts_with(reduced)) prior.erase(0, reduced.size());
    }
    Statement update(db, "UPDATE meta SET prior_snapshot=?,snapshot=?,model=?,generation=lower(hex(randomblob(16))),changed=?");
    update.bind(1, prior);
    update.bind(2, inv.snapshot);
    update.bind(3, embeddings.key);
    update.bind(4, static_cast<int>(changed));
    update.write();
    return erase;
}
}
