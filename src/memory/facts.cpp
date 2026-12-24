#include "adapters/sqlite.hpp"

#include <set>
#include <sstream>

namespace lore {
void record_facts(Database& db, const Inventory& inv) {
    using Key = std::pair<string, string>;
    std::map<Key, string> slots;
    for (const auto& [path, body] : inv.files) {
        slots[{path, "content"}] = digest(body);
        std::istringstream lines(body);
        string line, layout;
        int number = 0;
        while (std::getline(lines, line)) {
            ++number;
            if (line.find_first_not_of(" \t\r") != string::npos)
                layout += std::to_string(number) + ":" + std::to_string(line.size()) + ";";
        }
        slots[{path, "locations"}] = digest(layout);
    }
    Statement old(db, "SELECT path,relation,value,revision FROM facts WHERE lineage=? AND superseded_by IS NULL "
                      "ORDER BY path,relation,revision");
    old.bind(1, inv.lineage);
    std::map<Key, int> close;
    while (old.row()) {
        Key key{old.text(0), old.text(1)};
        if (!slots.contains(key)) {
            if (inv.partial) continue;
            slots[key] = "absent";
        }
        if (slots.at(key) == old.text(2)) slots.erase(key);
        else close[key] = old.number(3);
    }
    // Only these single-valued observed outputs can supersede one another, never intent or callers.
    Statement retire(db, "UPDATE facts SET superseded_by=(SELECT max(revision)+1 FROM facts) WHERE revision=?");
    Statement add(db, "INSERT INTO facts(lineage,path,relation,value,snapshot) VALUES(?,?,?,?,?)");
    for (const auto& [key, value] : slots) {
        if (close.contains(key)) {
            retire.bind(1, close.at(key));
            retire.write();
        }
        add.bind(1, inv.lineage);
        add.bind(2, key.first);
        add.bind(3, key.second);
        add.bind(4, value);
        add.bind(5, inv.snapshot);
        add.write();
    }
}

json::array history(Database& db, const Inventory& inv, const std::vector<const Span*>& selected) {
    json::array result;
    std::set<string_view> seen;
    for (auto* span : selected) {
        if (result.size() == 12) break;
        if (!seen.insert(span->path).second) continue;
        Statement rows(db, "SELECT revision,snapshot,value,superseded_by FROM facts "
                           "WHERE lineage=? AND path=? AND relation='content' ORDER BY revision DESC LIMIT 6");
        rows.bind(1, inv.lineage);
        rows.bind(2, span->path);
        while (result.size() < 12 && rows.row())
            result.emplace_back(json::object{{"kind","observed"}, {"path",span->path},
                {"relation","content"}, {"revision",rows.number(0)}, {"snapshot",rows.text(1)},
                {"digest",rows.text(2)}, {"current",rows.number(3) == 0}});
    }
    return result;
}
}
