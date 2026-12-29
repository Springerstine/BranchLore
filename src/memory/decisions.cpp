#include "memory/memory.hpp"
#include "core/call_graph.hpp"

#include <algorithm>
#include <iostream>
#include <set>
#include "adapters/posix.hpp"

namespace lore {
string field(const json::object& obj, const char* key, size_t limit, const char* error) {
    auto* value = obj.if_contains(key);
    if (!value || !value->is_string()) throw Error(error);
    string text(value->as_string());
    if (text.size() > limit || text.find_first_not_of(" \n\r\t\v\f") == string::npos ||
        text.find('\0') != string::npos || !utf8(text)) throw Error(error);
    return text;
}

void check_path(const string& path, const char* error) {
    fs::path p(path);
    if (path.empty() || path.size() > 2048 || p.is_absolute() || p.generic_string() != path ||
        path.find_first_of("\\:") != string::npos || path.find('\0') != string::npos)
        throw Error(error);
    for (const auto& part : p)
        if (part.empty() || part.string().starts_with('.')) throw Error(error);
}

void confirm(const json::object& preview) {
    if (!lore_isatty(STDIN_FILENO) || !lore_isatty(STDERR_FILENO)) throw Error("interactive_required");
    std::cerr << json::serialize(preview) << "\nType yes to proceed. Confirm: " << std::flush;
    string answer;
    if (!std::getline(std::cin, answer) || answer != "yes") throw Error("cancelled");
}

Staleness decision_staleness(const Inventory& inv, const string& lineage, const json::object& hashes,
                            const json::object& proposal) {
    Staleness drift;
    drift.lineage_changed = lineage != inv.lineage;
    for (const auto& entry : hashes) {
        string path(entry.key());
        auto file = inv.files.find(path);
        // An existing guard ledger is re-read by contrast. A missing ledger is still drift.
        if (proposal.contains("guard") && path == field(proposal.at("guard").as_object(), "ledger") &&
            file != inv.files.end())
            continue;
        if (file == inv.files.end() || digest(file->second) != string(entry.value().as_string()))
            drift.anchors_changed = true;
    }
    return drift;
}

namespace {
using json::object;
using json::array;

object fingerprints(const object& proposal, const Inventory& inv) {
    object hashes;
    for (const auto& anchor : proposal.at("anchors").as_array()) {
        if (!anchor.is_string()) throw Error("invalid_arguments");
        string path(anchor.as_string());
        check_path(path);
        auto it = inv.files.find(path);
        if (it == inv.files.end()) throw Error("blocked_path");
        hashes[path] = digest(it->second);
    }
    return hashes;
}

void transition(Database& db, const string& id, const string& status, const Inventory& inv) {
    Statement update(db, "UPDATE decisions SET status=? WHERE id=?");
    update.bind(1, status);
    update.bind(2, id);
    update.write();
    Statement event(db, "INSERT INTO events(id,status,snapshot) VALUES(?,?,?)");
    event.bind(1, id);
    event.bind(2, status);
    event.bind(3, inv.snapshot);
    event.write();
}

object decision(Database& db, const string& id) {
    Statement query(db, "SELECT status,snapshot,proposal,lineage,fingerprints FROM decisions WHERE id=?");
    query.bind(1, id);
    if (!query.row()) throw Error("unknown_revision");
    return {{"id", id}, {"status", query.text(0)}, {"snapshot", query.text(1)},
            {"proposal", object_from(query.text(2))}, {"lineage",query.text(3)},
            {"fingerprints", object_from(query.text(4))}};
}

object propose(Database& db, const Inventory& inv, const object& args) {
    auto* anchors = args.if_contains("anchors");
    if (!anchors || !anchors->is_array() || anchors->as_array().empty() || anchors->as_array().size() > 16 ||
        args.size() != 7u + args.contains("guard") + args.contains("supersedes"))
        throw Error("invalid_arguments");
    for (auto key : {"lesson","rationale","scope","rejected_alternative"}) field(args,key);
    if (args.contains("guard")) validate_guard(args, inv);
    else {
        field(args,"example");
        field(args,"counterexample");
    }
    if (args.contains("supersedes")) field(args, "supersedes", 32);
    auto hashes = fingerprints(args, inv);
    string id = scalar(db, "SELECT lower(hex(randomblob(16)))");
    Statement insert(db, "INSERT INTO decisions(id,proposal,lineage,snapshot,fingerprints) VALUES(?,?,?,?,?)");
    insert.bind(1, id);
    insert.bind(2, json::serialize(args));
    insert.bind(3, inv.lineage);
    insert.bind(4, inv.snapshot);
    insert.bind(5, json::serialize(hashes));
    insert.write();
    transition(db, id, "pending", inv);
    return {{"schema_version",1}, {"id",id}, {"status","pending"}};
}
}

json::object operate(Database& db, const Inventory& inv, string_view op, const object& args) {
    if (op == "propose") return propose(db, inv, args);
    if (op == "import") return import_report(db, inv, args);
    if (op == "purge" && args.empty()) {
        confirm({{"action","purge"}, {"project",scalar(db,"SELECT project FROM meta")},
                 {"warning","Permanently remove this project's decisions, reports and search state."}});
        db.exec("DELETE FROM decisions; DELETE FROM events; DELETE FROM reports; DELETE FROM facts;"
                "DELETE FROM receipts; DELETE FROM spans; DELETE FROM docs; DELETE FROM bindings;"
                "DELETE FROM syntax_outputs; DELETE FROM guard_results; INSERT INTO docs(docs) VALUES('optimize');"
                "UPDATE meta SET project=lower(hex(randomblob(16))),snapshot='',model='',generation='',changed=0");
        clear_call_graph(db);
        db.forget_passed();
        db.request_erase();
        return {{"purged",true}};
    }
    auto reconcile = [&](const string& id, const string& status, const string& lineage,
                         const object& hashes, const object& proposal) {
        auto drift = decision_staleness(inv, lineage, hashes, proposal);
        // Lineage drift is snapshot-relative: returning to the original branch
        // restores an otherwise unchanged approval. Anchor drift still persists.
        if (drift.stale() && status == "approved") {
            if (drift.anchors_changed) transition(db, id, "needs_review", inv);
            return string("needs_review");
        }
        return status;
    };
    if (op == "inspect" && args.empty()) {
        Statement rows(db, "SELECT id,status,created FROM decisions ORDER BY rowid DESC");
        array entries;
        while (rows.row()) {
            auto item = decision(db, rows.text(0));
            const auto& proposal = item.at("proposal").as_object();
            auto stored = rows.text(1);
            auto status = reconcile(rows.text(0), stored, field(item, "lineage"),
                                    item.at("fingerprints").as_object(), proposal);
            auto drift = decision_staleness(inv, field(item, "lineage"), item.at("fingerprints").as_object(), proposal);
            object entry{{"id",rows.text(0)}, {"status",status}, {"stored_status",stored},
                         {"created",rows.number(2)}, {"lesson",proposal.at("lesson")},
                         {"scope",proposal.at("scope")}, {"anchors",proposal.at("anchors")},
                         {"rationale",proposal.at("rationale")}};
            if (drift.stale() && stored == "approved") entry["withheld_reason"] = drift.reason();
            entries.emplace_back(std::move(entry));
        }
        return {{"decisions", entries}};
    }
    if ((op != "inspect" && op != "review" && op != "revoke") ||
        args.size() != (op == "review" ? 2u : 1u)) throw Error("invalid_arguments");
    auto id = field(args,"id",32);
    auto item = decision(db,id);
    if (op == "inspect") {
        auto stored = field(item, "status");
        item["stored_status"] = stored;
        item["status"] = reconcile(id, stored, field(item, "lineage"),
                                   item.at("fingerprints").as_object(), item.at("proposal").as_object());
        auto drift = decision_staleness(inv, field(item, "lineage"), item.at("fingerprints").as_object(),
                                        item.at("proposal").as_object());
        if (drift.stale() && stored == "approved") item["withheld_reason"] = drift.reason();
        Statement events(db,"SELECT status,snapshot,at FROM events WHERE id=? ORDER BY rowid");
        events.bind(1,id);
        array audit;
        while (events.row()) audit.emplace_back(object{{"status",events.text(0)},{"snapshot",events.text(1)},
                                                        {"at",events.number(2)}});
        item["events"] = audit;
        return item;
    }
    auto action = op == "revoke" ? string("revoke") : field(args,"action");
    auto status = field(item,"status");
    string next, previous;
    if (op == "revoke" && (status == "approved" || status == "needs_review")) next = "revoked";
    else if (action == "reject" && status == "pending") next = "rejected";
    else if (action == "approve" && status == "pending") {
        const auto& proposal = item.at("proposal").as_object();
        if (field(item,"lineage") != inv.lineage || inv.partial ||
            fingerprints(proposal,inv) != item.at("fingerprints").as_object()) throw Error("proposal_changed");
        if (proposal.contains("guard")) validate_guard(proposal,inv);
        if (proposal.contains("supersedes")) {
            previous = field(proposal,"supersedes");
            auto target = decision(db,previous);
            auto state = field(target,"status");
            if (field(target,"lineage") != inv.lineage || (state != "approved" && state != "needs_review"))
                throw Error("invalid_transition");
            item["previous"] = target;
        }
        next = "approved";
    } else throw Error("invalid_transition");
    item["action"] = action;
    item["project"] = scalar(db,"SELECT project FROM meta");
    confirm(item);
    if (!previous.empty()) transition(db, previous, "superseded", inv);
    transition(db, id, next, inv);
    return {{"id",id},{"status",next}};
}

void lessons(Database& db, const Inventory& inv, const Project& project, const string& task,
             const object& args, std::vector<const Span*>& spans, const Index& index, object& packet) {
    if (!project.memory) return;
    std::set<string> related;
    for (auto* span : spans) {
        if (span->vector.empty() || std::ranges::find(index.lexical,span->path) != index.lexical.end())
            related.emplace(span->path);
    }
    if (args.contains("anchors"))
        for (const auto& path : args.at("anchors").as_array()) related.emplace(path.as_string());
    Statement rows(db, "SELECT id,proposal,fingerprints,status,lineage FROM decisions "
                       "WHERE status IN ('approved','needs_review') ORDER BY rowid DESC");
    std::vector<string> drifted;
    while (rows.row()) {
        auto id = rows.text(0);
        auto proposal = object_from(rows.text(1));
        auto hashes = object_from(rows.text(2));
        auto drift = decision_staleness(inv, rows.text(4), hashes, proposal);
        bool lineage_changed = drift.lineage_changed;
        bool relevant = lower(task).find(lower(field(proposal,"scope"))) != string::npos;
        if (proposal.contains("guard")) {
            auto dir = field(proposal.at("guard").as_object(),"directory");
            if (args.contains("proposed_changes")) {
                auto& change = args.at("proposed_changes").as_object();
                relevant |= fs::path(field(change,"from")).parent_path() == dir ||
                            fs::path(field(change,"to")).parent_path() == dir;
            }
            for (const auto& path : related) relevant |= fs::path(path).parent_path() == dir;
        }
        bool changed = drift.anchors_changed;
        for (const auto& entry : hashes) relevant |= related.contains(string(entry.key()));
        if (changed || lineage_changed || rows.text(3) == "needs_review") {
            if (changed && rows.text(3) == "approved") drifted.push_back(id);
            if (relevant)
                packet.at("unknowns").as_array().push_back(
                    lineage_changed ? "Decision withheld: branch or HEAD commit changed."
                                    : "Decision withheld: rule or source anchor changed.");
            continue;
        }
        if (!relevant) continue;
        if (inv.partial) {
            packet.at("unknowns").as_array().push_back("Decision withheld: incomplete inventory.");
            continue;
        }
        object result{{"id",id}, {"kind","approved"}, {"scope",proposal.at("scope")},
                      {"lesson",proposal.at("lesson")}, {"rationale",proposal.at("rationale")},
                      {"anchors",proposal.at("anchors")}};
        if (project.contrast && proposal.contains("guard")) {
            if (!contrast(db,proposal,inv,args,result,packet)) continue;
            const auto& guard = proposal.at("guard").as_object();
            const auto& diff = result.at("difference").as_object();
            std::vector<const Span*> supporting;
            auto checker = field(guard,"checker"), ledger = field(guard,"ledger");
            auto dir = field(guard,"directory"), extension = field(guard,"extension");
            const auto& missing = diff.at("missing").as_array();
            std::set<string> examples;
            for (const auto& span : index.spans) {
                auto source = fs::path(span.path);
                bool member = source.parent_path() == dir && source.extension() == extension &&
                    std::ranges::find(missing,json::value(source.stem().string())) != missing.end() &&
                    examples.emplace(span.path).second;
                if (span.path == checker || span.path == ledger || member) supporting.push_back(&span);
                if (supporting.size() == 32) break;
            }
            std::erase_if(spans,[&](auto* s) { return std::ranges::find(supporting,s) != supporting.end(); });
            spans.insert(spans.begin(),supporting.begin(),supporting.end());
        }
        packet.at("decisions").as_array().emplace_back(result);
    }
    if (project.contrast) {
        auto& approved = packet.at("decisions").as_array();
        std::map<string,string> actions;
        std::set<string> disputed;
        for (const auto& item : approved) {
            const auto& lesson = item.as_object();
            if (!lesson.contains("predicate")) continue;
            auto scope = field(lesson,"scope");
            auto [it, first] = actions.emplace(scope,field(lesson,"lesson"));
            if (!first && it->second != field(lesson,"lesson")) disputed.insert(scope);
        }
        for (auto it = approved.begin(); it != approved.end();) {
            if (it->as_object().contains("predicate") && disputed.contains(field(it->as_object(),"scope")))
                it = approved.erase(it);
            else ++it;
        }
        if (!disputed.empty())
            packet.at("unknowns").as_array().push_back("Competing approved actions: a distinguishing case is required.");
    }
    for (const auto& id : drifted) transition(db,id,"needs_review",inv);
}
}
