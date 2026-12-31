#pragma once
#include "core/project.hpp"

// Index-time call graph: definitions, call sites, and resolved edges.
// Stored in the existing state database. Untrusted files fail closed one by one.
namespace lore {
class Database;

inline constexpr size_t call_graph_most_file = 1024 * 1024;
inline constexpr size_t call_graph_parse_file = 256 * 1024;
inline constexpr size_t call_graph_most_nodes = 65536;
inline constexpr int call_graph_parse_cpu_seconds = 1;
inline constexpr int call_graph_most_depth = 256;
inline constexpr size_t call_graph_most_text = 512;
inline constexpr size_t call_graph_most_rows = 512;

// Rebuild the stored graph when the inventory snapshot or extraction rules changed.
void ensure_call_graph(Database&, const Inventory&);
// Drop stored graph rows. purge and exclusion cleanup call this because the tables hold source text.
void clear_call_graph(Database&);
void drop_call_graph_path(Database&, string_view path);
bool call_graph_limited(Database&);

// Callers and callees of `symbol`, ranked exact before name-only.
json::array graph_callers(Database&, const Inventory&, string_view symbol, string_view path, int hops);
json::array graph_callees(Database&, const Inventory&, string_view symbol, string_view path, int hops);
string graph_signature(Database&, const Inventory&, string_view symbol, string_view path);
json::array graph_mentions(Database&, const Inventory&, string_view symbol, string_view path);

// Merge stored edges into an impact, task_context or compact search packet.
void attach_graph_impact(json::object&, Database&, const Inventory&, string_view symbol, string_view path,
                         int hops, int64_t budget);
void attach_graph_context(json::object&, Database&, const Inventory&, string_view symbol, string_view path,
                          int64_t budget, const json::array* loaded_callers = nullptr, bool full = false);
void attach_graph_search(json::object&, Database&, const Inventory&, string_view task, int64_t budget);

// Strip control and bidi characters and cap the length. Source text in packets uses this.
string clean_text(string_view text, size_t cap = call_graph_most_text);
}
