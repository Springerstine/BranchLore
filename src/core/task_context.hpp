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
int score_code(string_view query, string_view name, string_view path, string_view body, bool planning);
int score_section(string_view query, string_view heading, string_view path, string_view body, bool planning);
int score_code(string_view query, string_view name, string_view path, string_view body, bool planning,
               const std::vector<string>& words);
int score_section(string_view query, string_view heading, string_view path, string_view body, bool planning,
                  const std::vector<string>& words);
json::object task_context(Database&, const Inventory&, const json::object& args);
}
