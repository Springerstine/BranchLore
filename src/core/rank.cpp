#include "core/task_context.hpp"
#include "core/fuzzy.hpp"

#include <algorithm>

namespace lore {
namespace {
string folded(string_view text) { return lower(string(text)); }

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

bool code_matched(string_view query, string_view name, string_view path, string_view body,
                  const std::vector<string>& words) {
    if (query == name || folded(query) == folded(name)) return true;
    if (fuzzy_symbol_rank(query, name) != FuzzyRank::none) return true;
    return term_hits(name, words) || term_hits(path, words) || term_hits(body, words);
}

bool section_matched(string_view query, string_view heading, string_view path, string_view body,
                     const std::vector<string>& words) {
    if (folded(query) == folded(heading)) return true;
    if (fuzzy_rank(query, heading) != FuzzyRank::none) return true;
    return term_hits(heading, words) || term_hits(path, words) || term_hits(body, words);
}
}

std::vector<string> query_terms(string_view query) {
    std::vector<string> words;
    string current;
    auto flush = [&] {
        if (current.empty()) return;
        auto word = folded(current);
        current.clear();
        if (std::ranges::find(words, word) == words.end() && words.size() < 128) words.push_back(std::move(word));
    };
    for (char c : query) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') current.push_back(c);
        else flush();
    }
    flush();
    return words;
}

bool planning_query(string_view query) {
    for (const auto& word : query_terms(query))
        if (planning_word(word)) return true;
    return false;
}

bool mixed_query(string_view query) {
    return !query.empty() && !ident_query(query) && !planning_query(query);
}

bool entry_word_query(string_view query) {
    for (const auto& word : query_terms(query)) {
        if (word == "main" || word == "entry" || word == "start" || word == "run" || word == "cli" ||
            word == "bin" || word == "binary" || word == "executable" || word == "launch")
            return true;
    }
    return false;
}

bool query_names_file(string_view query, string_view path) {
    const auto folded_query = folded(query);
    const auto folded_path = folded(path);
    auto path_char = [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '/' || c == '-';
    };
    auto bounded = [&](string_view needle) {
        if (needle.empty()) return false;
        for (size_t at = 0; (at = folded_query.find(needle, at)) != string::npos; ++at) {
            const bool left = at == 0 || !path_char(static_cast<unsigned char>(folded_query[at - 1]));
            const auto end = at + needle.size();
            const bool right = end == folded_query.size() || !path_char(static_cast<unsigned char>(folded_query[end]));
            if (left && right) return true;
        }
        return false;
    };
    if (bounded(folded_path)) return true;
    const auto slash = folded_path.rfind('/');
    const auto basename = slash == string::npos ? string_view(folded_path) : string_view(folded_path).substr(slash + 1);
    if (bounded(basename)) return true;
    // A directory counts as named only when the query writes it as a path.
    if (folded_query.find('/') == string::npos) return false;
    auto directory_named = [&](string_view token) {
        if (token.size() < 2 || token.find('/') == string_view::npos) return false;
        string_view dir = token;
        if (dir.ends_with('/')) dir.remove_suffix(1);
        if (dir.empty() || (dir.find('/') == string_view::npos && token.back() != '/')) return false;
        if (folded_path == dir) return true;
        const auto prefix = string(dir) + "/";
        if (string_view(folded_path).starts_with(prefix)) return true;
        const auto nested = "/" + prefix;
        if (folded_path.find(nested) != string::npos) return true;
        return string_view(folded_path).ends_with("/" + string(dir));
    };
    string token;
    auto flush = [&] {
        const bool named = directory_named(token);
        token.clear();
        return named;
    };
    for (unsigned char c : folded_query) {
        if (path_char(c)) token.push_back(static_cast<char>(c));
        else if (flush()) return true;
    }
    return flush();
}

bool entrypoint_query(string_view query) {
    if (planning_query(query)) return false;
    const auto folded_query = folded(query);
    for (const auto& word : query_terms(query)) {
        if (word == "entry" || word == "entrypoint" || word == "cmakelists" || word == "package" ||
            word == "pyproject" || word == "toolchain")
            return true;
    }
    return folded_query.find("cargo.toml") != string::npos || folded_query.find("package.json") != string::npos ||
           folded_query.find("pyproject.toml") != string::npos || folded_query.find("cmakelists") != string::npos ||
           folded_query.find("mcp.json") != string::npos || folded_query.find("rust-toolchain") != string::npos;
}

int score_code(string_view query, string_view name, string_view path, string_view body, bool planning) {
    return score_code(query, name, path, body, planning, query_terms(query));
}

int score_section(string_view query, string_view heading, string_view path, string_view body, bool planning) {
    return score_section(query, heading, path, body, planning, query_terms(query));
}

int score_code(string_view query, string_view name, string_view path, string_view body, bool planning,
               const std::vector<string>& words) {
    if (!code_matched(query, name, path, body, words)) return 0;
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

int score_section(string_view query, string_view heading, string_view path, string_view body, bool planning,
                  const std::vector<string>& words) {
    if (!section_matched(query, heading, path, body, words)) return 0;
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
