#pragma once
#include "core/project.hpp"

#include <vector>

namespace lore {
class Database;
struct RankedHit {
    string path, name, kind, why, text;
    int start_line = 0, end_line = 0, score = 0;
    bool markdown = false;
};

std::vector<string> query_terms(string_view query);
bool planning_query(string_view query);
bool mixed_query(string_view query);
bool entrypoint_query(string_view query);
bool entry_word_query(string_view query);
bool query_names_file(string_view query, string_view path);
int score_code(string_view query, string_view name, string_view path, string_view body, bool planning);
int score_section(string_view query, string_view heading, string_view path, string_view body, bool planning);
int score_code(string_view query, string_view name, string_view path, string_view body, bool planning,
               const std::vector<string>& words);
int score_section(string_view query, string_view heading, string_view path, string_view body, bool planning,
                  const std::vector<string>& words);
json::object task_context(Database&, const Inventory&, const json::object& args);

// Source scan cap for one task_context query. Wave 1 reports a skip of later files
// as gaps ["extraction_limit"], coverage.complete false, and a coverage.note that
// names this 64 MiB cap. The current scan already stops at the same byte count.
inline constexpr size_t task_context_source_cap = 64 * 1024 * 1024;
}

