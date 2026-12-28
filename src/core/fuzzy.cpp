#include "core/fuzzy.hpp"
#include "adapters/outline.hpp"

#include <algorithm>

namespace lore {
namespace {
char fold(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }

string folded(string_view text) {
    string out(text);
    for (char& c : out) c = fold(c);
    return out;
}

bool ident(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           static_cast<unsigned char>(c) >= 128;
}

std::vector<string> tokens(string_view name) {
    std::vector<string> out;
    string current;
    auto flush = [&] {
        if (!current.empty()) {
            out.push_back(folded(current));
            current.clear();
        }
    };
    for (size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        if (c == '_' || c == '-' || c == '.' || c == ':' || c == ' ' || c == '\t' || c == '/') {
            flush();
            continue;
        }
        if (!ident(c)) {
            flush();
            continue;
        }
        if (!current.empty()) {
            const char prev = current.back();
            const bool letter_prev = (prev >= 'A' && prev <= 'Z') || (prev >= 'a' && prev <= 'z');
            const bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
            const bool digit_prev = prev >= '0' && prev <= '9', digit = c >= '0' && c <= '9';
            const bool split = (prev >= 'a' && prev <= 'z' && c >= 'A' && c <= 'Z') ||
                               (prev >= 'A' && prev <= 'Z' && c >= 'A' && c <= 'Z' && i + 1 < name.size() &&
                                name[i + 1] >= 'a' && name[i + 1] <= 'z') ||
                               (letter_prev && digit) || (digit_prev && letter);
            if (split) flush();
        }
        current.push_back(c);
    }
    flush();
    return out;
}

bool token_match(string_view query, string_view name) {
    const auto want = tokens(query), have = tokens(name);
    if (want.empty() || have.empty()) return false;
    if (want == have) return true;
    if (want.size() > have.size()) return false;
    for (size_t i = 0; i + want.size() <= have.size(); ++i) {
        if (std::equal(want.begin(), want.end(), have.begin() + static_cast<std::ptrdiff_t>(i))) return true;
    }
    size_t at = 0;
    for (const auto& token : have) {
        if (at < want.size() && token == want[at]) ++at;
    }
    return at == want.size();
}

string_view last_part(string_view query) {
    size_t end = query.size();
    while (end && !name_character(query[end - 1])) --end;
    size_t begin = end;
    while (begin && name_character(query[begin - 1])) --begin;
    return query.substr(begin, end - begin);
}
}

FuzzyRank fuzzy_rank(string_view query, string_view name) {
    if (query.empty() || name.empty() || query == name) return FuzzyRank::none;
    const auto q = folded(query), n = folded(name);
    if (q == n) return FuzzyRank::case_exact;
    if (n.starts_with(q) || q.starts_with(n)) return FuzzyRank::prefix;
    if (token_match(query, name)) return FuzzyRank::token;
    if (n.find(q) != string::npos || q.find(n) != string::npos) return FuzzyRank::substring;
    return FuzzyRank::none;
}

FuzzyRank fuzzy_symbol_rank(string_view query, string_view name) {
    auto rank = fuzzy_rank(query, name);
    const auto last = last_part(query);
    if (last.empty() || last == query) return rank;
    FuzzyRank other = FuzzyRank::none;
    if (last == name) other = FuzzyRank::token;
    else other = fuzzy_rank(last, name);
    return static_cast<int>(other) < static_cast<int>(rank) ? other : rank;
}

void sort_fuzzy(std::vector<FuzzyHit>& hits) {
    std::ranges::sort(hits, [](const FuzzyHit& a, const FuzzyHit& b) {
        return std::tuple(static_cast<int>(a.rank), a.name, a.path, a.line) <
               std::tuple(static_cast<int>(b.rank), b.name, b.path, b.line);
    });
}
}
