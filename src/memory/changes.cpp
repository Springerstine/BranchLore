#include "memory/memory.hpp"
#ifdef BRANCHLORE_STRUCTURE
#include "adapters/structure.hpp"
#endif

#include <algorithm>
#include <map>
#include <set>

namespace lore {
namespace {
using json::array;
using json::object;

string prior_snapshot(Database& db) {
    Statement row(db, "SELECT prior_snapshot FROM meta");
    if (!row.row()) throw Error("storage_corrupt");
    return row.text(0);
}

array changed_files(Database& db, const Inventory& inv, const string& prior) {
    array files;
    if (prior.empty()) return files;
    Statement rows(db, "SELECT path,value,revision,superseded_by FROM facts "
                       "WHERE lineage=? AND relation='content' ORDER BY revision");
    rows.bind(1, inv.lineage);
    std::map<string, string> latest_prior;
    std::map<string, string> current;
    while (rows.row()) {
        auto path = rows.text(0);
        auto value = rows.text(1);
        if (rows.number(3) == 0) current[path] = value;
        else latest_prior[path] = value;
    }
    std::set<string> paths;
    for (const auto& [path, _] : inv.files) paths.insert(path);
    for (const auto& [path, _] : current) paths.insert(path);
    for (const auto& [path, _] : latest_prior) paths.insert(path);
    for (const auto& path : paths) {
        auto now = inv.files.find(path);
        bool present = now != inv.files.end();
        if (latest_prior.contains(path)) {
            auto before = latest_prior.at(path);
            if (!present || digest(now->second) != before) {
                if (before == "absent" && present)
                    files.emplace_back(object{{"path", path}, {"status", "added"}, {"kind", "file_added"}});
                else if (!present || digest(now->second) == "absent")
                    files.emplace_back(object{{"path", path}, {"status", "removed"}, {"kind", "file_removed"}});
                else files.emplace_back(object{{"path", path}, {"status", "changed"}, {"kind", "file_changed"}});
            }
            continue;
        }
        if (present && current.contains(path) && current.at(path) != "absent") {
            // Added after the prior snapshot: no superseded predecessor.
            Statement created(db, "SELECT snapshot FROM facts WHERE lineage=? AND path=? AND "
                                  "relation='content' AND superseded_by IS NULL");
            created.bind(1, inv.lineage);
            created.bind(2, path);
            if (created.row() && created.text(0) == inv.snapshot && prior != inv.snapshot)
                files.emplace_back(object{{"path", path}, {"status", "added"}, {"kind", "file_added"}});
        } else if (!present && current.contains(path) && current.at(path) == "absent") {
            files.emplace_back(object{{"path", path}, {"status", "removed"}, {"kind", "file_removed"}});
        }
    }
    return files;
}

array report_checks(Database& db, const Inventory& inv, bool current) {
    array out;
    Statement rows(db, current ? "SELECT id,snapshot,payload FROM reports WHERE snapshot=? ORDER BY rowid"
                               : "SELECT id,snapshot,payload FROM reports WHERE snapshot!=? ORDER BY rowid");
    rows.bind(1, inv.snapshot);
    while (rows.row()) {
        string raw = rows.text(2);
        if (digest(raw) != rows.text(0)) throw Error("storage_corrupt");
        auto report = object_from(raw);
        object item{{"check", field(report, "check")}, {"snapshot", rows.text(1)},
                    {"outcome", field(report, "outcome")}};
        if (!current) item["reason"] = "stale_snapshot";
        out.emplace_back(std::move(item));
    }
    return out;
}

array report_decisions(Database& db, const Inventory& inv) {
    array out;
    Statement rows(db, "SELECT id,proposal,fingerprints,status FROM decisions "
                       "WHERE status IN ('approved','needs_review') AND lineage=? ORDER BY rowid");
    rows.bind(1, inv.lineage);
    while (rows.row()) {
        auto proposal = object_from(rows.text(1));
        auto hashes = object_from(rows.text(2));
        bool changed = rows.text(3) == "needs_review";
        for (const auto& entry : hashes) {
            auto file = inv.files.find(string(entry.key()));
            if (file == inv.files.end() || digest(file->second) != string(entry.value().as_string()))
                changed = true;
        }
        out.emplace_back(object{{"id", rows.text(0)}, {"status", changed ? "needs_review" : rows.text(3)},
                                {"scope", proposal.at("scope")}, {"anchors", proposal.at("anchors")},
                                {"lesson", proposal.at("lesson")}});
    }
    return out;
}
}

json::array snapshot_changes(Database& db, const Inventory& inv) {
    return changed_files(db, inv, prior_snapshot(db));
}

json::object change_report(Database& db, const Inventory& inv, const Project& project, const Index& index) {
    auto prior = prior_snapshot(db);
    auto files = changed_files(db, inv, prior);
    std::vector<string> seeds;
    for (const auto& item : files) {
        auto status = field(item.as_object(), "status");
        if (status == "changed" || status == "added") seeds.push_back(field(item.as_object(), "path", 2048));
    }
    json::object impact{{"max_hops", 0}, {"impact", array{}}, {"gaps", array{}}};
    (void)project;
#ifdef BRANCHLORE_STRUCTURE
    impact = reverse_impact(inv, index, seeds, load_bindings(db, inv, index.project), &db, 6);
#else
    impact["gaps"] = array{"structure_unavailable"};
#endif
    auto current = report_checks(db, inv, true);
    auto stale = report_checks(db, inv, false);
    auto decisions = report_decisions(db, inv);
    array gaps = impact.at("gaps").as_array();
    auto add_gap = [&](string_view gap) {
        if (std::ranges::find(gaps, json::value(string(gap))) == gaps.end()) gaps.emplace_back(gap);
    };
    if (prior.empty()) add_gap("no_prior_snapshot");
    if (!stale.empty()) add_gap("stale_check_report");
    if (current.empty()) add_gap("no_current_check");
    bool review = false, ambiguous = false, lookalike = false;
    for (const auto& item : decisions)
        if (field(item.as_object(), "status") == "needs_review") review = true;
    for (const auto& item : impact.at("impact").as_array()) {
        auto* status = item.as_object().if_contains("status");
        if (status && status->is_string() && status->as_string() == "ambiguous") ambiguous = true;
        if (status && status->is_string() && (status->as_string() == "lookalike" ||
            (status->as_string() == "ambiguous" && item.as_object().if_contains("kind") &&
             item.as_object().at("kind").as_string() == "definition" &&
             item.as_object().at("hop").as_int64() == 0 &&
             std::ranges::find(seeds, string(item.as_object().at("path").as_string())) == seeds.end())))
            lookalike = true;
    }
    if (review) add_gap("decision_needs_review");
    if (ambiguous) add_gap("ambiguous_calls");
    bool confident = !prior.empty() && !seeds.empty() && !ambiguous && !lookalike && !review &&
                     stale.empty() && std::ranges::find(gaps, json::value("grammar_unavailable")) == gaps.end();
    object recommendation{{"confident", confident},
                          {"reason", confident ? "unique_changed_definitions" : "incomplete_or_ambiguous_evidence"}};
    return {{"version", 1}, {"prior_snapshot", prior.empty() ? json::value(nullptr) : json::value(prior)},
            {"snapshot", inv.snapshot}, {"files", std::move(files)},
            {"impact", impact.at("impact")}, {"max_hops", impact.at("max_hops")},
            {"decisions", std::move(decisions)},
            {"checks", object{{"current", std::move(current)}, {"stale", std::move(stale)}}},
            {"gaps", std::move(gaps)}, {"recommendation", std::move(recommendation)}};
}
}
