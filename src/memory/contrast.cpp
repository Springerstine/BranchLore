#include "memory/memory.hpp"

#include <algorithm>
#include <set>
#include <sstream>

namespace lore {
namespace {
using Names = std::set<string>;
using json::array;
using json::object;

Names labels(const object& example, const char* key) {
    const auto* list = example.if_contains(key);
    if (!list || !list->is_array() || list->as_array().size() > 256) throw Error("invalid_contrast");
    Names result;
    for (const auto& item : list->as_array()) {
        if (!item.is_string() || item.as_string().empty() || item.as_string().size() > 128 ||
            !result.emplace(item.as_string()).second) throw Error("invalid_contrast");
    }
    return result;
}

array difference(const Names& left, const Names& right) {
    array out;
    for (const auto& value : left)
        if (!right.contains(value)) out.emplace_back(value);
    return out;
}
}

void validate_guard(const object& proposal, const Inventory& inv) {
    const auto& guard = proposal.at("guard");
    if (!guard.is_object() || guard.as_object().size() != 4) throw Error("invalid_contrast");
    const auto& rule = guard.as_object();
    auto dir = field(rule,"directory"), ext = field(rule,"extension",24);
    check_path(dir);
    if (ext.size() < 2 || ext.front() != '.' || ext.find_first_of("/\\") != string::npos ||
        field(rule,"ledger") == field(rule,"checker")) throw Error("invalid_contrast");
    const auto& anchors = proposal.at("anchors").as_array();
    for (auto role : {"ledger","checker"}) {
        if (!inv.files.contains(field(rule,role)) || std::ranges::find(anchors,rule.at(role)) == anchors.end())
            throw Error("invalid_contrast");
    }
    for (auto label : {"example","counterexample"}) {
        auto* example = proposal.if_contains(label);
        if (!example || !example->is_object() || example->as_object().size() != 3)
            throw Error("invalid_contrast");
        const auto& data = example->as_object();
        auto origin = field(data,"origin");
        if ((origin != "observed" && origin != "synthetic") ||
            (labels(data,"members") != labels(data,"listed")) != (string_view(label) == "example"))
            throw Error("invalid_contrast");
    }
}

bool contrast(Database& db, const object& proposal, const Inventory& inv, const object& args,
              object& result, object& packet) {
    const auto& rule = proposal.at("guard").as_object();
    auto dir = field(rule,"directory"), ext = field(rule,"extension");
    auto ledger = inv.files.find(field(rule,"ledger"));
    auto unknown = [&] {
        packet.at("unknowns").as_array().push_back("Decision withheld: missing or ambiguous set input.");
        return false;
    };
    if (ledger == inv.files.end()) return unknown();
    Names members, listed;
    auto member = [&](const fs::path& p) { return p.parent_path() == dir && p.extension() == ext; };
    if (std::ranges::any_of(inv.unavailable,member)) return unknown();
    for (const auto& [path, body] : inv.files)
        if (member(path)) members.insert(fs::path(path).stem().string());
    if (members.empty() || members.size() > 256) return unknown();
    if (auto* changes = args.if_contains("proposed_changes")) {
        const auto& change = changes->as_object();
        fs::path from(field(change,"from")), to(field(change,"to"));
        if (from == field(rule,"ledger") || from == field(rule,"checker")) return unknown();
        if (member(from)) members.erase(from.stem().string());
        if (member(to)) members.insert(to.stem().string());
    }
    string id = field(result,"id");
    string inputs = digest(json::serialize(json::value_from(members)) + digest(ledger->second));
    Statement previous(db,"SELECT difference FROM guard_results WHERE id=? AND inputs=?");
    previous.bind(1,id);
    previous.bind(2,inputs);
    if (previous.row()) {
        auto diff = object_from(previous.text(0));
        if (diff.empty()) return false;
        result["difference"] = diff;
        result["predicate"] = rule;
        return true;
    }
    string name;
    std::istringstream stream(ledger->second);
    while (std::getline(stream,name)) {
        if (name.ends_with('\r')) name.pop_back();
        if (name.empty()) continue;
        if (name.size() > 128 || listed.size() >= 256 || !listed.insert(name).second) return unknown();
    }
    object diff;
    if (members != listed)
        diff = object{{"missing",difference(members,listed)},{"stale",difference(listed,members)}};
    if (!args.contains("proposed_changes")) {
        Statement save(db,"INSERT OR REPLACE INTO guard_results VALUES(?,?,?)");
        save.bind(1,id);
        save.bind(2,inputs);
        save.bind(3,json::serialize(diff));
        save.write();
    }
    if (diff.empty()) return false;
    result["difference"] = diff;
    result["predicate"] = rule;
    return true;
}
}
