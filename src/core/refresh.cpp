#include "adapters/sqlite.hpp"

#include <set>
#include <sstream>

namespace lore {
void update_files(Database& db, const Inventory& inv, Embeddings& embeddings, bool replace) {
    std::set<string> reused;
    std::vector<string> removed;
    if (replace) {
        db.exec("DELETE FROM docs; DELETE FROM spans; DELETE FROM syntax_outputs");
    } else {
        Statement old(db, "SELECT path,body FROM docs");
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
        if (!inv.files.contains(path)) ++changed;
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
    std::map<string, std::vector<float>> vectors;
    for (const auto& [path, text] : inv.files) {
        if (reused.contains(path)) continue;
        file.bind(1, path);
        file.bind(2, text);
        file.write();
        std::istringstream input(text);
        string line;
        int number = 0;
        while (std::getline(input, line)) {
            ++number;
            if (line.ends_with('\r')) line.pop_back();
            if (line.size() > max_line || line.find_first_not_of(" \t") == string::npos) continue;
            span.bind(1, path);
            span.bind(2, number);
            span.bind(3, line);
            if (!embeddings.key.empty()) {
                if (vectors.size() >= 1024) vectors.clear();
                auto [it, added] = vectors.try_emplace(line);
                if (added) it->second = embeddings.encode(line, false);
                span.bind(4, it->second);
            }
            span.write();
        }
    }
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
}
}
