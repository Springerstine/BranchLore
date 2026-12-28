#include "core/task_context.hpp"
#include "core/fuzzy.hpp"

namespace lore {
namespace {
string folded(string_view text) { return lower(string(text)); }

std::vector<string> words_of(string_view query) {
    std::vector<string> words;
    string current;
    auto flush = [&] {
        if (!current.empty()) {
            words.push_back(folded(current));
            current.clear();
        }
    };
    for (char c : query) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') current.push_back(c);
        else flush();
    }
    flush();
    return words;
}

bool planning_word(string_view word) {
    return word == "plan" || word == "design" || word == "slice" || word == "pr" || word == "adr" ||
           word == "spec" || word == "planning" || word == "rfc";
}

bool ident_query(string_view query) {
    if (query.empty()) return false;
    bool ident = true, space = false;
    for (char c : query) {
        if (c == ' ' || c == '\t') space = true;
        else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '_' || c == '.' || c == ':'))
            ident = false;
    }
    return ident && !space;
}

int term_hits(string_view hay, const std::vector<string>& words) {
    const auto text = folded(hay);
    int hits = 0;
    for (const auto& word : words)
        if (text.find(word) != string::npos) ++hits;
    return hits;
}
}

bool planning_query(string_view query) {
    for (const auto& word : words_of(query))
        if (planning_word(word)) return true;
    return false;
}

int score_code(string_view query, string_view name, string_view path, string_view body, bool planning) {
    const auto words = words_of(query);
    int score = 0;
    if (query == name) score += 120;
    else if (folded(query) == folded(name)) score += 100;
    else {
        const auto rank = fuzzy_symbol_rank(query, name);
        if (rank == FuzzyRank::prefix) score += 70;
        else if (rank == FuzzyRank::token) score += 50;
        else if (rank == FuzzyRank::substring) score += 30;
        else if (rank == FuzzyRank::case_exact) score += 100;
    }
    score += term_hits(name, words) * 12;
    score += term_hits(path, words) * 4;
    score += term_hits(body, words) * 3;
    if (ident_query(query) && !planning) score += 20;
    if (planning) score -= 8;
    return score;
}

int score_section(string_view query, string_view heading, string_view path, string_view body, bool planning) {
    const auto words = words_of(query);
    int score = 0;
    if (folded(query) == folded(heading)) score += 110;
    else {
        const auto rank = fuzzy_rank(query, heading);
        if (rank == FuzzyRank::prefix) score += 60;
        else if (rank == FuzzyRank::token) score += 40;
        else if (rank == FuzzyRank::substring) score += 25;
        else if (rank == FuzzyRank::case_exact) score += 90;
    }
    score += term_hits(heading, words) * 14;
    score += term_hits(path, words) * 5;
    score += term_hits(body, words) * 3;
    const auto place = folded(path);
    if (place.find("adr") != string::npos || place.find("design") != string::npos ||
        place.find("plan") != string::npos || place.find("rfc") != string::npos ||
        place.find("spec") != string::npos)
        score += planning ? 24 : 4;
    if (planning) score += 40;
    if (ident_query(query) && !planning) score -= 25;
    return score;
}
}
