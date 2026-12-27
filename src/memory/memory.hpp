#pragma once

#include "adapters/sqlite.hpp"

namespace lore {
string field(const json::object&, const char* key, size_t limit = 1024, const char* error = "invalid_arguments");
void check_path(const string& path, const char* error = "blocked_path");
void confirm(const json::object&);
json::object operate(Database&, const Inventory&, string_view op, const json::object&);
json::object import_report(Database&, const Inventory&, const json::object&);
void checks(Database&, const Inventory&, json::object&, bool traces, std::vector<const Span*>&, const Index&);
void lessons(Database&, const Inventory&, const Project&, const string& task,
             const json::object& args, std::vector<const Span*>&, const Index&, json::object&);
// Design documents that name what was found, in at most `limit` bytes, or an empty object.
json::object records(const Inventory&, const string& task, const std::vector<const Span*>&, size_t limit);
json::object change_report(Database&, const Inventory&, const Project&, const Index&);
json::array snapshot_changes(Database&, const Inventory&);
json::object explore_plan(const string& task);
json::object explore_plan(const string& task, const json::array& evidence, json::object explanation);
string render_report(const json::object& packet, const string& kind);
struct Staleness {
    bool lineage_changed = false;
    bool anchors_changed = false;
    bool stale() const { return lineage_changed || anchors_changed; }
    const char* reason() const {
        if (lineage_changed) return "branch or HEAD commit changed";
        if (anchors_changed) return "rule or source anchor changed";
        return "";
    }
};
Staleness decision_staleness(const Inventory&, const string& lineage, const json::object& hashes,
                             const json::object& proposal);
void validate_guard(const json::object&, const Inventory&);
bool contrast(Database&, const json::object&, const Inventory&, const json::object&, json::object&, json::object&);
json::object continuation(Database&, const Project&, const json::object& args, json::object packet);
}
