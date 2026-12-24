#include "memory/memory.hpp"
#include "adapters/structure.hpp"

#include <algorithm>
#include <set>
#include <sstream>
#include <tuple>

namespace lore {
using json::object;
using json::array;

namespace {
int location(const Inventory& inv, const string& path, const object& fields, const char* key) {
    auto* line = fields.if_contains(key);
    if (!inv.files.contains(path) || !line || !line->is_int64() ||
        line->as_int64() < 1 || line->as_int64() > 4194304) throw Error("invalid_report");
    std::istringstream input(inv.files.at(path));
    string text;
    for (int64_t n = 0; n < line->as_int64(); ++n)
        if (!std::getline(input,text)) throw Error("invalid_report");
    if (text.size() > max_line || text.find_first_not_of(" \t\r") == string::npos)
        throw Error("invalid_report");
    return static_cast<int>(line->as_int64());
}

Bindings parse_bindings(const object& data, const Inventory& inv, const string& project) {
    const auto* calls = data.if_contains("calls");
    if (data.size() != 4 || field(data,"project",32,"invalid_report") != project ||
        field(data,"snapshot",64,"invalid_report") != inv.snapshot || !calls ||
        !calls->is_array() || calls->as_array().empty() || calls->as_array().size() > 128)
        throw Error("invalid_report");
    Bindings result{project,inv.snapshot,field(data,"producer",128,"invalid_report"),{}};
    if (lower(result.producer) == "unknown") throw Error("invalid_report");
    for (const auto& value : calls->as_array()) {
        if (!value.is_object() || value.as_object().size() != 5) throw Error("invalid_report");
        const auto& call = value.as_object();
        auto path = field(call,"path",2048,"invalid_report");
        auto target = field(call,"target",2048,"invalid_report");
        result.calls.push_back({path,field(call,"symbol",192,"invalid_report"),target,
                                location(inv,path,call,"line"),location(inv,target,call,"target_line")});
    }
    return result;
}
}

Bindings load_bindings(Database& db, const Inventory& inv, const string& project) {
    Statement row(db,"SELECT digest,payload FROM bindings WHERE snapshot=?");
    row.bind(1,inv.snapshot);
    if (!row.row()) return {};
    auto payload = row.text(1);
    if (digest(payload) != row.text(0)) throw Error("storage_corrupt");
    return parse_bindings(object_from(payload),inv,project);
}

json::object import_report(Database& db, const Inventory& inv, const object& data) {
    auto encoded = json::serialize(data);
    auto id = digest(encoded);
    if (data.contains("calls")) {
        parse_bindings(data,inv,scalar(db,"SELECT project FROM meta"));
        Statement save(db,"INSERT OR REPLACE INTO bindings VALUES(?,?,?)");
        save.bind(1,inv.snapshot);
        save.bind(2,id);
        save.bind(3,encoded);
        save.write();
        return {{"id",id},{"status","imported_bindings"}};
    }
    auto get = [&](const char* key) { return field(data,key,256,"invalid_report"); };
    auto* complete = data.if_contains("complete");
    auto* evidence = data.if_contains("evidence");
    auto kind = get("granularity"), outcome = get("outcome");
    if (data.size() != 10 || get("project") != scalar(db,"SELECT project FROM meta") ||
        get("snapshot") != inv.snapshot || !complete || !complete->is_bool() ||
        !evidence || !evidence->is_array() || evidence->as_array().empty() || evidence->as_array().size() > 128 ||
        (kind != "aggregate" && kind != "per_test" && kind != "call_edge") ||
        (outcome != "passed" && outcome != "failed" && outcome != "inconclusive"))
        throw Error("invalid_report");
    for (auto key : {"check","origin","environment","build"}) {
        auto value = lower(get(key));
        if (value == "unknown" || value == "unspecified") throw Error("invalid_report");
    }
    if (kind == "call_edge" && evidence->as_array().size() != 2) throw Error("invalid_report");
    for (const auto& item : evidence->as_array()) {
        if (!item.is_object() || item.as_object().size() != 2) throw Error("invalid_report");
        const auto& loc = item.as_object();
        location(inv,field(loc,"path",2048,"invalid_report"),loc,"line");
    }
    Statement save(db,"INSERT OR IGNORE INTO reports VALUES(?,?,?)");
    save.bind(1,id);
    save.bind(2,inv.snapshot);
    save.bind(3,encoded);
    save.write();
    return {{"id",id},{"status","imported"}};
}

void checks(Database& db, const Inventory& inv, object& packet, bool traces,
            std::vector<const Span*>& spans, const Index& index) {
    Statement rows(db,"SELECT id,payload FROM reports WHERE snapshot=? ORDER BY rowid DESC");
    rows.bind(1,inv.snapshot);
    std::set<string> relevant;
    for (auto* s : spans) relevant.emplace(s->path);
    std::map<const Span*,std::set<string>> attribution;
    array conflicts;
    std::map<string,string> outcomes;
    while (rows.row()) {
        string raw = rows.text(1);
        if (digest(raw) != rows.text(0)) throw Error("storage_corrupt");
        auto report = object_from(raw);
        bool related = false;
        for (const auto& loc : report.at("evidence").as_array())
            related |= relevant.contains(field(loc.as_object(),"path",2048));
        if (!related) continue;
        auto name = field(report,"check");
        if (!report.at("complete").as_bool() || inv.partial || field(report,"outcome") == "inconclusive") {
            packet.at("unknowns").as_array().emplace_back("Incomplete observation: " + name);
            continue;
        }
        auto outcome = field(report,"outcome");
        string key = json::serialize(array{name,report.at("environment"),report.at("build")});
        if (outcomes.contains(key) && outcomes.at(key) != outcome)
            conflicts.emplace_back(object{{"check",name},{"reason","contradictory_observations"}});
        outcomes[key] = outcome;
        if (outcome == "failed") {
            for (const auto& lesson : packet.at("decisions").as_array()) {
                const auto& anchors = lesson.as_object().at("anchors").as_array();
                for (const auto& loc : report.at("evidence").as_array()) {
                    if (std::ranges::find(anchors,loc.as_object().at("path")) != anchors.end()) {
                        conflicts.emplace_back(object{{"decision",lesson.as_object().at("id")},
                            {"check",name},{"reason","failed_check_on_approved_anchor"}});
                        break;
                    }
                }
            }
        }
        if (traces && field(report,"granularity") != "aggregate") {
            for (const auto& loc : report.at("evidence").as_array()) {
                auto path = field(loc.as_object(),"path",2048);
                auto line = loc.as_object().at("line").as_int64();
                auto it = std::ranges::find_if(index.spans,[&](const Span& s) {
                    return s.path == path && s.line == line;
                });
                if (it != index.spans.end()) attribution[&*it].insert(name);
            }
        } else if (!traces) report.erase("evidence");
        report.erase("project");
        report["kind"] = "observed";
        report["evidence_digest"] = rows.text(0);
        packet.at("checks").as_array().emplace_back(report);
    }
    if (!conflicts.empty()) packet["conflicts"] = conflicts;
    if (!attribution.empty()) {
        std::vector<const Span*> promoted;
        for (const auto& [span,names] : attribution) promoted.push_back(span);
        std::stable_sort(promoted.begin(),promoted.end(),[&](auto* a, auto* b) {
            auto x = attribution.at(a).size(), y = attribution.at(b).size();
            return x != y ? x < y : std::tie(a->path,a->line) < std::tie(b->path,b->line);
        });
        std::erase_if(spans, [&](const Span* s) { return attribution.contains(s); });
        spans.insert(spans.begin(),promoted.begin(),promoted.end());
    }
    if (packet.at("checks").as_array().empty())
        packet.at("unknowns").as_array().push_back("No matching check report for this snapshot.");
}
}
