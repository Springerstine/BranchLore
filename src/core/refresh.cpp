#include "adapters/sqlite.hpp"

#include <set>

namespace lore {
bool update_files(Database& db, const Inventory& inv, Embeddings& embeddings, bool replace) {
    std::set<string> reused;
    std::vector<string> removed;
    std::set<string_view> excluded;
    for (const auto& entry : inv.exclusions) excluded.insert(entry.path);
    // The path itself may be excluded, or a folder above it.
    auto now_excluded = [&](string_view path) {
        for (auto end = path.size(); end != string_view::npos; end = path.rfind('/', end - 1))
            if (excluded.contains(path.substr(0, end))) return true;
        return false;
    };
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
    Statement remove_doc(db, "DELETE FROM docs WHERE path=?");
    Statement remove_spans(db, "DELETE FROM spans WHERE path=?");
    Statement remove_syntax(db, "DELETE FROM syntax_outputs WHERE path=?");
    size_t changed = inv.files.size() - reused.size();
    for (const auto& path : removed) {
        if (!inv.files.contains(path)) {
            ++changed;
            left = true;
            erase = erase || now_excluded(path);
        }
        remove_doc.bind(1, path);
        remove_doc.write();
        remove_spans.bind(1, path);
        remove_spans.write();
        remove_syntax.bind(1, path);
        remove_syntax.write();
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
    // Deleting a row leaves its words in the search index, and receipts copy lines.
    if (left) db.exec("INSERT INTO docs(docs) VALUES('optimize'); DELETE FROM receipts");
    string prior;
    {
        Statement current(db, "SELECT snapshot FROM meta");
        if (!current.row()) throw Error("storage_corrupt");
        prior = current.text(0);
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
