#include "core/select.hpp"
#include "core/parallel.hpp"
#include "core/task_context.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <numeric>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace lore {
namespace {
bool ident_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

struct Piece {
    uint16_t begin = 0;
    uint16_t end = 0;
};

void token_spans(string_view text, std::vector<Piece>& tokens) {
    tokens.clear();
    for (size_t i = 0; i < text.size();) {
        while (i < text.size() && !ident_char(text[i])) ++i;
        size_t j = i;
        while (j < text.size() && ident_char(text[j])) ++j;
        if (j > i) tokens.push_back({static_cast<uint16_t>(i), static_cast<uint16_t>(j)});
        i = j;
    }
}

string_view piece_of(string_view text, Piece piece) {
    return text.substr(piece.begin, piece.end - piece.begin);
}

char fold(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool stopword(const string& term) {
    static const std::unordered_set<string> words{
        "a", "an", "the", "and", "or", "of", "to", "in", "on", "for", "from", "with", "without",
        "is", "are", "was", "were", "be", "been", "being", "it", "its", "this", "that", "these",
        "those", "which", "what", "where", "when", "why", "how", "who", "whom", "does", "do",
        "did", "done", "has", "have", "had", "can", "could", "should", "would", "will", "shall",
        "may", "might", "must", "not", "no", "nor", "if", "then", "than", "so", "such", "as",
        "at", "by", "into", "onto", "about", "over", "under", "between", "during", "before",
        "after", "again", "further", "once", "here", "there", "all", "any", "both", "each",
        "few", "more", "most", "other", "some", "only", "own", "same", "too", "very", "just",
        "also", "used", "use", "using", "via", "per", "into"
    };
    return words.contains(term);
}

bool generic_affix(string_view term) {
    return term == "file" || term == "files" || term == "line" || term == "lines" ||
           term == "name" || term == "names" || term == "path" || term == "paths" ||
           term == "text" || term == "data" || term == "code" || term == "type";
}

std::vector<string> distinctive_terms(const std::vector<string>& terms) {
    std::vector<string> out;
    for (const auto& term : terms) {
        if (term.size() < 3 || stopword(term) || generic_affix(term)) continue;
        if (std::ranges::find(out, term) == out.end()) out.push_back(term);
    }
    return out.empty() ? terms : out;
}

bool affix_hit_view(string_view token, string_view term) {
    if (token == term) return true;
    if (term.size() < 4 || token.size() <= term.size()) return false;
    return token.starts_with(term) || token.ends_with(term);
}

bool term_on_line(string_view line, const std::vector<Piece>& tokens, string_view term) {
    const bool affix = !generic_affix(term);
    for (auto span : tokens) {
        if (static_cast<size_t>(span.end - span.begin) < term.size()) continue;
        auto word = piece_of(line, span);
        if (word == term || (affix && affix_hit_view(word, term))) return true;
        size_t start = 0;
        while (start <= word.size()) {
            auto sep = word.find('_', start);
            auto part = word.substr(start, sep == string::npos ? word.size() - start : sep - start);
            if (part == term || (affix && affix_hit_view(part, term))) return true;
            if (sep == string::npos) break;
            start = sep + 1;
        }
    }
    return false;
}

int indent_of(string_view text) {
    int indent = 0;
    for (char c : text) {
        if (c == ' ') ++indent;
        else if (c == '\t') indent += 4;
        else break;
    }
    return indent;
}

string_view trimmed_view(string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    return text;
}

bool declaration_line(string_view trimmed) {
    auto colon = trimmed.find(':');
    if (colon == string_view::npos || colon == 0) return false;
    if (trimmed.find('(') != string_view::npos || trimmed.find("::") != string_view::npos) return false;
    auto left = trimmed.substr(0, colon);
    while (!left.empty() && (left.back() == ' ' || left.back() == '\t')) left.remove_suffix(1);
    if (left.empty()) return false;
    for (char c : left) if (!ident_char(c)) return false;
    auto right = trimmed_view(trimmed.substr(colon + 1));
    return !right.empty() && (std::isalpha(static_cast<unsigned char>(right.front())) || right.front() == '_');
}

bool name_prefixes_term(string_view name, string_view term) {
    return name.size() >= 4 && term.size() > name.size() && term.starts_with(name);
}

bool prose_line(string_view trimmed) {
    if (trimmed.empty()) return false;
    switch (trimmed.front()) {
    case '#': case '*': return true;
    case '/': return trimmed.starts_with("//") || trimmed.starts_with("/*");
    case '"': return trimmed.starts_with("\"\"\"");
    case '\'': return trimmed.starts_with("'''");
    case '@': return trimmed.starts_with("@param");
    case ':': return trimmed.starts_with(":param") || trimmed.starts_with(":returns") ||
                     trimmed.starts_with(":rtype");
    default: return false;
    }
}

bool keyword_definition(string_view trimmed) {
    return trimmed.starts_with("def ") || trimmed.starts_with("class ") ||
           trimmed.starts_with("function ") || trimmed.starts_with("fn ");
}

string_view defined_name(string_view trimmed) {
    Piece first{};
    Piece second{};
    Piece before_paren{};
    size_t count = 0;
    auto open = trimmed.find('(');
    for (size_t i = 0; i < trimmed.size();) {
        while (i < trimmed.size() && !ident_char(trimmed[i])) ++i;
        size_t j = i;
        while (j < trimmed.size() && ident_char(trimmed[j])) ++j;
        if (j == i) break;
        Piece piece{static_cast<uint16_t>(i), static_cast<uint16_t>(j)};
        if (count == 0) first = piece;
        else if (count == 1) second = piece;
        if (open != string_view::npos && piece.begin < open) before_paren = piece;
        ++count;
        i = j;
        if (count > 1 && (open == string_view::npos || i >= open)) break;
    }
    if (!count) return {};
    auto head = piece_of(trimmed, first);
    if ((head == "def" || head == "class" || head == "function" || head == "fn") && count > 1)
        return piece_of(trimmed, second);
    if (open == string_view::npos) return {};
    return before_paren.begin == before_paren.end ? string_view{} : piece_of(trimmed, before_paren);
}

bool control_line(string_view text) {
    return text.starts_with("if ") || text.starts_with("if(") || text.starts_with("for ") ||
           text.starts_with("for(") || text.starts_with("while ") || text.starts_with("while(") ||
           text.starts_with("switch ") || text.starts_with("switch(");
}

bool looks_like_definition(string_view trimmed) {
    if (keyword_definition(trimmed)) return true;
    auto open = trimmed.find('(');
    if (open == string_view::npos) return false;
    if (trimmed.find('{') == string_view::npos && !trimmed.ends_with(':') && !trimmed.ends_with(',') &&
        !trimmed.ends_with(')'))
        return false;
    if (control_line(trimmed) || trimmed.starts_with("return ") || trimmed.starts_with("throw ") ||
        trimmed.starts_with("} "))
        return false;
    if (trimmed.substr(0, open).find('=') != string_view::npos) return false;
    if (defined_name(trimmed).empty()) return false;
    return trimmed.find("::") >= open || trimmed.find('{') != string_view::npos;
}

bool import_line(string_view trimmed) {
    return trimmed.starts_with("import ") || trimmed.starts_with("from ") || trimmed.starts_with("#include");
}

// Finds which of a fixed set of byte strings occur in a line, reading each byte once.
class Matcher {
    static constexpr unsigned bits = 12;
    std::array<uint8_t, 1u << bits> head{}; // 1 + the first pattern whose leading bytes hash here
    std::vector<uint8_t> next, brief;       // brief: patterns too short to hash
    const std::vector<string_view> patterns;
    static size_t slot(uint32_t bytes) { return bytes * 0x9e3779b1u >> (32 - bits); }
    static uint32_t byte(char c) { return static_cast<unsigned char>(c); }

public:
    explicit Matcher(std::vector<string_view> values) : next(values.size()), patterns(std::move(values)) {
        if (patterns.size() > 254) throw Error("too_many_terms");
        for (size_t i = 0; i < patterns.size(); ++i) {
            auto p = patterns[i];
            if (p.size() < 3) {
                brief.push_back(static_cast<uint8_t>(i));
                continue;
            }
            auto& first = head[slot(byte(p[0]) | byte(p[1]) << 8 | byte(p[2]) << 16)];
            next[i] = first;
            first = static_cast<uint8_t>(i + 1);
        }
    }
    // May report a pattern more than once.
    template<class Visit>
    void find(string_view line, Visit visit) const {
        for (auto i : brief) if (line.find(patterns[i]) != string_view::npos) visit(i);
        if (line.size() < 3) return;
        uint32_t window = byte(line[0]) << 8 | byte(line[1]) << 16;
        for (size_t end = 2; end < line.size(); ++end) {
            window = window >> 8 | byte(line[end]) << 16;
            for (unsigned at = head[slot(window)]; at; at = next[at - 1]) {
                auto p = patterns[at - 1];
                if (line.substr(end - 2, p.size()) == p) visit(at - 1);
            }
        }
    }
};

struct Terms {
    std::array<uint64_t, 2> words{};
    void set(size_t i) { words[i / 64] |= uint64_t{1} << i % 64; }
    bool any() const { return words[0] || words[1]; }
    template<class Visit>
    void each(Visit visit) const {
        for (size_t w = 0; w < 2; ++w)
            for (auto left = words[w]; left; left &= left - 1)
                visit(w * 64 + static_cast<size_t>(std::countr_zero(left)));
    }
};

struct Line {
    uint32_t begin = 0, size = 0; // in File::text and File::folded
    int number = 0;
    int enclosing = -1;           // index of the definition this line sits in
    int score = 0;
    bool prose = false, placed = false;
    bool definition = false;
};

struct Hit {
    int line;
    Terms terms;
};

// A definition with the lines directly inside it, scored as a document of its own.
struct Passage {
    int definition = 0, lines = 0;
    std::vector<uint16_t> counts; // lines matching each term
    double score = 0;
};

struct File {
    string_view path;
    string_view text;
    const string* source = nullptr;
    std::vector<Passage> passages; // the definitions that match, in line order
    double score = 0, cosine = -2;
    int dense = -1;               // the line closest to the query vector
    bool named = false, identifier = false;
    size_t first_span = 0, span_count = 0;
    string owned, folded;
    std::vector<Line> lines;
    std::vector<Hit> hits;
    int top = 0, best = -1, caller = -1;
    std::vector<int> matches;     // best first
    std::vector<int> extras;      // hybrid only: owner, caller and remaining matches, best first

    string_view raw(int i) const { return text.substr(lines[i].begin, lines[i].size); }
    string_view low(int i) const { return string_view(folded).substr(lines[i].begin, lines[i].size); }
};

class Ranker {
    const string& exact;
    const std::vector<string>& terms;
    bool hybrid, dense_only;
    Matcher matcher;
    std::vector<int> weights;

    static std::vector<string_view> patterns(const string& exact, const std::vector<string>& terms) {
        std::vector<string_view> out{"\"\"\"", "'''", exact};
        out.insert(out.end(), terms.begin(), terms.end());
        return out;
    }

    // Everything about a line's score except the term weights, which need the whole corpus.
    int score_line(string_view line, string_view trimmed, bool has_exact, const Terms& found,
                   Terms& matched_terms, std::vector<Piece>& tokens) const {
        token_spans(line, tokens);
        auto name = defined_name(trimmed);
        const bool definition = looks_like_definition(trimmed);
        found.each([&](size_t t) {
            if (term_on_line(line, tokens, terms[t])) matched_terms.set(t);
        });
        bool name_matches = false;
        if (!name.empty())
            for (size_t t = 0; t < terms.size(); ++t) {
                if (name == terms[t]) name_matches = true;
                else if (name_prefixes_term(name, terms[t])) {
                    name_matches = true;
                    if (definition) matched_terms.set(t);
                }
            }
        int score = has_exact ? 80 : 0, matched = 0;
        bool exact_token = false, identifier_hit = false, only_quoted = true;
        const bool quotes = line.find('"') != string_view::npos || line.find('\'') != string_view::npos;
        auto outside = [&](Piece word) {
            if (!quotes) return true;
            auto quote = line.rfind('"', word.begin), other = line.rfind('\'', word.begin);
            if (quote == string_view::npos && other == string_view::npos) return true;
            auto open = std::max(quote == string_view::npos ? 0 : quote, other == string_view::npos ? 0 : other);
            auto close = line.find(line[open], open + 1);
            return close != string_view::npos && close <= word.begin;
        };
        matched_terms.each([&](size_t t) {
            ++matched;
            string_view term = terms[t];
            std::optional<Piece> last;
            for (auto span : tokens) {
                auto word = piece_of(line, span);
                if (word == term) exact_token = true;
                else if (word.size() > term.size() && (word.starts_with(term) || word.ends_with(term)))
                    identifier_hit = true;
                else continue;
                last = span;
            }
            if (only_quoted && last && outside(*last)) only_quoted = false;
        });
        score += matched * matched * 12;
        if (exact_token) score += 16;
        if (identifier_hit) score += 24;
        if (matched && only_quoted) score -= 24;
        if (declaration_line(trimmed)) score -= 36;
        if (definition && name_matches && matched) score += 48;
        if (prose_line(trimmed)) score -= 36;
        if (import_line(trimmed)) score -= 12;
        return score;
    }

    auto rank_of(const File& file, int i) const {
        const auto& line = file.lines[i];
        auto text = trimmed_view(file.raw(i));
        return std::tuple(line.score > 0 && !line.prose && !import_line(text), line.score,
                          looks_like_definition(text), control_line(text), -static_cast<int64_t>(line.size),
                          -line.number);
    }

public:
    Ranker(const string& exact, const std::vector<string>& terms, const string& retrieval)
        : exact(exact), terms(terms), hybrid(retrieval == "hybrid"), dense_only(retrieval == "dense"),
          matcher(patterns(exact, terms)) {}

    void read(File& file, const Index& index, std::vector<int>& df) const {
        if (file.source) {
            file.text = *file.source;
            each_line(file.text, [&](int number, string_view line) {
                file.lines.push_back({static_cast<uint32_t>(line.data() - file.text.data()),
                                      static_cast<uint32_t>(line.size()), number});
            });
        } else {
            for (size_t i = 0; i < file.span_count; ++i) {
                const auto& span = index.spans[file.first_span + i];
                file.lines.push_back({static_cast<uint32_t>(file.owned.size()),
                                      static_cast<uint32_t>(span.text.size()), span.line});
                file.owned += span.text;
                file.owned += '\n';
            }
            file.text = file.owned;
        }
        file.folded.resize(file.text.size());
        std::ranges::transform(file.text, file.folded.begin(), fold);
        std::vector<int> open;
        std::vector<Piece> tokens;
        char delimiter = 0; // of the docstring being read
        for (int i = 0; i < static_cast<int>(file.lines.size()); ++i) {
            auto& line = file.lines[i];
            auto text = file.low(i), trimmed = trimmed_view(text);
            line.prose = delimiter || prose_line(trimmed);
            if (!open.empty()) {
                int indent = indent_of(text);
                // The bracket that ends a signature written over several lines does not end the definition.
                const bool closes = !trimmed.empty() && trimmed.front() == ')';
                while (!open.empty() && indent + closes <= indent_of(file.low(open.back()))) open.pop_back();
                if (!open.empty()) line.enclosing = open.back();
            }
            if (!line.prose && looks_like_definition(trimmed)) {
                line.definition = true;
                open.push_back(i);
            }
            Terms found;
            bool has_exact = false, doc = false;
            matcher.find(text, [&](size_t at) {
                if (at < 2) doc = true;
                else if (at == 2) has_exact = !exact.empty();
                else found.set(at - 3);
            });
            if (doc)
                for (string_view mark : {string_view("\"\"\""), string_view("'''")}) {
                    int count = 0;
                    for (size_t pos = 0; (pos = trimmed.find(mark, pos)) != string_view::npos; pos += mark.size())
                        ++count;
                    if (count % 2 == 0) continue;
                    if (!delimiter) delimiter = mark[0];
                    else if (delimiter == mark[0]) delimiter = 0;
                }
            if (!found.any() && !has_exact) {
                if (!keyword_definition(trimmed)) continue;
                auto name = defined_name(trimmed);
                if (std::ranges::none_of(terms, [&](const string& t) { return name_prefixes_term(name, t); }))
                    continue;
            }
            Hit hit{i, {}};
            line.score = score_line(text, trimmed, has_exact, found, hit.terms, tokens);
            hit.terms.each([&](size_t t) { ++df[t]; });
            found.each([&](size_t t) {
                if (terms[t].find('_') != string::npos || terms[t].size() >= 12) file.identifier = true;
            });
            file.hits.push_back(hit);
        }
    }

    static int passage_of(const File& file, int line) {
        return file.lines[line].definition ? line : file.lines[line].enclosing;
    }

    void group(File& file) const {
        std::unordered_map<int, size_t> known;
        for (const auto& hit : file.hits) {
            int owner = passage_of(file, hit.line);
            if (owner < 0 || !hit.terms.any()) continue;
            auto [at, added] = known.try_emplace(owner, file.passages.size());
            if (added) file.passages.push_back({owner, 0, std::vector<uint16_t>(terms.size())});
            hit.terms.each([&](size_t t) { ++file.passages[at->second].counts[t]; });
        }
        if (known.empty()) return;
        for (int i = 0; i < static_cast<int>(file.lines.size()); ++i)
            if (auto at = known.find(passage_of(file, i)); at != known.end()) ++file.passages[at->second].lines;
    }

    void weigh(const std::vector<int>& df, int corpus_lines) {
        for (int freq : df)
            weights.push_back(std::max(1, static_cast<int>(
                10.0 * std::log(2.0 + static_cast<double>(std::max(corpus_lines, 1)) / std::max(1, freq)))));
    }

    // Orders the file's lines. Without a file score only `top` matters.
    void rank(File& file) const {
        for (const auto& hit : file.hits) {
            auto& score = file.lines[hit.line].score;
            hit.terms.each([&](size_t t) { score += weights[t]; });
            file.top = std::max(file.top, score);
        }
        if (!file.score || file.lines.empty()) return;
        if (dense_only && file.dense >= 0) {
            file.matches = {file.dense};
            return;
        }
        for (const auto& hit : file.hits)
            if (hit.line == file.dense || file.lines[hit.line].score > 0) file.matches.push_back(hit.line);
        if (file.dense >= 0 && std::ranges::find(file.matches, file.dense) == file.matches.end())
            file.matches.push_back(file.dense);
        if (file.matches.empty()) file.matches.push_back(0);
        auto sort = [&](std::vector<int>& lines) {
            using Key = decltype(std::tuple_cat(rank_of(file, 0), std::tuple(0)));
            std::vector<Key> keys;
            keys.reserve(lines.size());
            for (int i : lines) keys.push_back(std::tuple_cat(rank_of(file, i), std::tuple(i)));
            std::ranges::sort(keys, std::greater{});
            for (size_t i = 0; i < lines.size(); ++i) lines[i] = std::get<6>(keys[i]);
        };
        sort(file.matches);
        if (!hybrid) return;
        file.best = file.dense >= 0 ? file.dense : file.matches.front();
        int owner = looks_like_definition(trimmed_view(file.raw(file.best))) ? file.best
                                                                             : file.lines[file.best].enclosing;
        if (owner >= 0) find_caller(file, owner);
        file.extras = file.matches;
        for (int line : {owner, file.caller})
            if (line >= 0 && std::ranges::find(file.extras, line) == file.extras.end()) file.extras.push_back(line);
        if (file.extras.size() != file.matches.size()) sort(file.extras);
    }

    // The strongest line that names the owner from inside another definition leads to its caller.
    static void find_caller(File& file, int owner) {
        auto name = defined_name(trimmed_view(file.low(owner)));
        if (name.size() < 4) return;
        int found = -1, score = 0;
        string_view folded = file.folded;
        auto line = file.lines.begin();
        for (size_t pos = 0; (pos = folded.find(name, pos)) != string_view::npos;) {
            line = std::find_if(line, file.lines.end(), [&](const Line& l) { return l.begin + l.size > pos; });
            if (line == file.lines.end()) break;
            if (line->begin > pos) {
                pos = line->begin;
                continue;
            }
            pos = line->begin + line->size;
            if (line->enclosing < 0 || line->enclosing == owner) continue;
            if (found < 0 || line->score > score || (line->score == score && line->enclosing < found)) {
                found = line->enclosing;
                score = line->score;
            }
        }
        if (found >= 0 && found != file.best) file.caller = found;
    }
};

// The definitions that match best as a whole, by BM25. A question about what some code does shares words
// with its name, comments and body, but often no single line has many of them.
std::vector<std::pair<File*, const Passage*>> passages(std::deque<File>& files, size_t terms) {
    constexpr double k1 = 1.2, b = 0.75;
    // Fewer than a third of the terms is the kind of overlap any long function has.
    const size_t enough = std::max<size_t>(3, (terms + 2) / 3);
    std::vector<int> df(terms);
    double total = 0, count = 0;
    for (auto& file : files)
        for (auto& p : file.passages) {
            total += p.lines;
            ++count;
            for (size_t t = 0; t < terms; ++t) df[t] += p.counts[t] > 0;
        }
    std::vector<std::pair<File*, const Passage*>> out;
    for (auto& file : files)
        for (auto& p : file.passages) {
            size_t distinct = 0;
            for (size_t t = 0; t < terms; ++t) {
                if (!p.counts[t]) continue;
                ++distinct;
                double tf = p.counts[t];
                p.score += std::log(1 + (count - df[t] + 0.5) / (df[t] + 0.5)) * tf * (k1 + 1) /
                           (tf + k1 * (1 - b + b * p.lines * count / total));
            }
            if (distinct >= enough && file.score) out.emplace_back(&file, &p);
        }
    std::ranges::sort(out, [](const auto& x, const auto& y) {
        return x.second->score != y.second->score ? x.second->score > y.second->score
             : x.first->path != y.first->path ? x.first->path < y.first->path
                                              : x.second->definition < y.second->definition;
    });
    if (out.size() > 4) out.resize(4);
    return out;
}

bool ident_task_name(string_view task) {
    if (task.empty() || task.size() > 192 || (task.front() >= '0' && task.front() <= '9')) return false;
    for (char c : task)
        if (!ident_char(c) && c != ':' && c != '.') return false;
    return true;
}

bool index_file_name(string_view path) {
    const auto slash = path.rfind('/');
    const auto name = slash == string_view::npos ? path : path.substr(slash + 1);
    return name == "index.ts" || name == "index.js" || name == "index.tsx" || name == "__init__.py";
}

string_view path_stem(string_view path) {
    const auto slash = path.rfind('/');
    auto name = slash == string_view::npos ? path : path.substr(slash + 1);
    const auto dot = name.rfind('.');
    return dot == string_view::npos ? name : name.substr(0, dot);
}

// A symbol query can miss the package index when that file re-exports the module
// and never names the symbol. Add those re-export lines so page 1 can cite them.
void add_reexport_rows(Index& index, const Inventory& inv, const Request& req, bool loaded,
                       std::vector<const Span*>& selected, const Branch* branch) {
    if (!req.search_page || !ident_task_name(req.task)) return;
    auto allowed = [&](string_view path) {
        return path.starts_with(req.prefix) &&
               (!req.only_changed || !branch || branch->files.contains(path));
    };
    std::set<string> defining;
    auto consider = [&](string_view path, string_view text) {
        if (!allowed(path)) return;
        const auto trimmed = trimmed_view(text);
        if (looks_like_definition(trimmed) && defined_name(trimmed) == req.task) defining.insert(string(path));
    };
    for (auto* span : selected) consider(span->path, span->text);
    if (defining.empty()) {
        for (const auto& [path, text] : inv.files) {
            if (!allowed(path)) continue;
            each_line(text, [&](int, string_view line) { consider(path, line); });
            if (defining.size() >= 4) break;
        }
    }
    if (defining.empty()) return;
    std::set<string> stems;
    for (const auto& def : defining) {
        const auto stem = path_stem(def);
        if (!stem.empty()) stems.insert(string(stem));
    }
    if (stems.empty()) return;
    std::unordered_map<string, const Span*> stored;
    bool stored_ready = false;
    auto ensure_stored = [&]() {
        if (!loaded || stored_ready) return;
        stored.reserve(index.spans.size());
        for (const auto& span : index.spans) {
            string key(span.path);
            key.push_back('\0');
            key += std::to_string(span.line);
            stored.emplace(std::move(key), &span);
        }
        stored_ready = true;
    };
    std::set<std::pair<string, int>> have;
    for (auto* span : selected) have.insert({string(span->path), span->line});
    for (const auto& [path, text] : inv.files) {
        if (!index_file_name(path) || !allowed(path)) continue;
        bool reexports = false;
        for (const auto& stem : stems) {
            if (text.find(stem) != string::npos &&
                (text.find("export") != string::npos || text.find("from ") != string::npos ||
                 text.find("import") != string::npos))
                reexports = true;
        }
        if (!reexports) continue;
        ensure_stored();
        int added = 0;
        each_line(text, [&](int number, string_view line) {
            if (added >= 8) return;
            bool stem_hit = false;
            for (const auto& stem : stems) {
                if (line.find(stem) != string_view::npos) stem_hit = true;
            }
            if (!stem_hit) return;
            if (!have.insert({path, number}).second) return;
            if (loaded) {
                string key(path);
                key.push_back('\0');
                key += std::to_string(number);
                auto it = stored.find(key);
                if (it == stored.end()) return;
                selected.push_back(it->second);
            } else {
                selected.push_back(&index.spans.emplace_back(
                    Span{path, line, {}, number, {}, &text}));
            }
            ++added;
        });
    }
}
}

std::vector<const Span*> select(Index& index, const Request& req, const Inventory& inv,
                                const std::vector<float>& query, json::array& errors, const string& retrieval, Room room,
                                const Branch* branch, size_t* capped) {
    std::vector<const Span*> selected;
    if (capped) *capped = 0;
    if (!req.handles.empty()) {
        for (const auto& handle : req.handles) {
            auto it = std::ranges::find(index.spans, handle, &Span::handle);
            if (it == index.spans.end())
                errors.emplace_back(json::object{{"handle", handle}, {"error", "stale_handle"}});
            else
                selected.push_back(&*it);
        }
        return selected;
    }
    constexpr double k = 60;
    if (retrieval == "graph" || retrieval == "graph_spans") return selected;
    const bool loaded = !index.spans.empty();
    const bool hybrid = retrieval == "hybrid";
    const string exact = lower(req.task);
    const auto terms = distinctive_terms(req.terms);

    auto named = [&](string_view path) {
        if (path.size() < exact.size() || fold(path.back()) != exact.back()) return false;
        auto tail = path.substr(path.size() - exact.size());
        return (tail.size() == path.size() || path[path.size() - tail.size() - 1] == '/') &&
               (tail.size() == path.size() || exact.find('/') == string::npos) &&
               std::ranges::equal(tail, exact, {}, fold);
    };
    // The files that may be cited.
    auto allowed = [&](string_view path) { return !req.only_changed || !branch || branch->files.contains(path); };
    // Moves what changed forward in a ranking.
    auto prefer = [&](auto& ranked, auto path_of) {
        if (!branch) return;
        std::vector<std::pair<double, size_t>> places;
        for (size_t i = 0; i < ranked.size(); ++i) places.emplace_back(branch->weigh(path_of(ranked[i]), i), i);
        std::ranges::sort(places);
        auto old = ranked;
        for (size_t i = 0; i < places.size(); ++i) ranked[i] = old[places[i].second];
    };
    auto path_of_file = [](const File* file) { return file->path; };
    auto file_name = [](string_view path) {
        const auto slash = path.rfind('/');
        return slash == string_view::npos ? path : path.substr(slash + 1);
    };
    auto entry_file = [&](string_view path) {
        const auto name = file_name(path);
        return name == "CMakeLists.txt" || name == "package.json" || name == "pyproject.toml" ||
               name == "Cargo.toml" || name == "rust-toolchain.toml" || name == "mcp.json" ||
               name == "go.mod" || name == "Makefile" || name.ends_with(".conf") ||
               name == "main.rs" || name == "main.cpp" || name == "main.c" || name == "main.py" ||
               name == "index.ts" || name == "index.js" || name == "__init__.py" || name == "lib.rs" ||
               name == "run.sh" || name == "main.ts";
    };
    std::deque<File> files;
    std::unordered_map<string_view, File*> by_path;
    auto file_at = [&](string_view path) -> File& {
        auto& file = by_path[path];
        if (!file) {
            file = &files.emplace_back();
            file->path = path;
            file->named = named(path);
        }
        return *file;
    };
    if (retrieval != "dense" || query.empty())
        for (size_t i = 0; i < index.lexical.size(); ++i)
            if (allowed(index.lexical[i])) file_at(index.lexical[i]).score += 1 / (k + i + 1);
    File* current = nullptr;
    for (size_t i = 0; i < index.spans.size(); ++i) {
        const auto& span = index.spans[i];
        if (!allowed(span.path)) continue;
        if (!current || current->path != span.path) {
            current = &file_at(span.path);
            current->first_span = i;
            current->source = span.source;
        }
        if (!query.empty()) {
            if (span.vector.size() != query.size()) throw Error("incompatible_vectors");
            double similarity = std::inner_product(query.begin(), query.end(), span.vector.begin(), 0.0);
            if (!std::isfinite(similarity)) throw Error("invalid_vectors");
            if (similarity > current->cosine) {
                current->cosine = similarity;
                current->dense = static_cast<int>(current->span_count);
            }
        }
        ++current->span_count;
    }
    if (!loaded) {
        for (auto it = inv.files.lower_bound(req.prefix);
             it != inv.files.end() && it->first.starts_with(req.prefix); ++it)
            if (named(it->first) && allowed(it->first)) file_at(it->first);
        for (auto& file : files)
            if (auto it = inv.files.find(string(file.path)); it != inv.files.end()) file.source = &it->second;
    }

    Ranker ranker(exact, terms, retrieval);
    size_t bytes = 0;
    for (const auto& file : files) bytes += file.source ? file.source->size() : 0;
    unsigned workers = files.size() < 8 || (!loaded && bytes < 65536) ? 1 : worker_limit();
    std::vector<std::vector<int>> partial(workers, std::vector<int>(terms.size()));
    parallel(files.size(), workers, [&](unsigned slot, size_t i) {
        ranker.read(files[i], index, partial[slot]);
        if (hybrid) ranker.group(files[i]);
    });
    for (size_t slot = 1; slot < workers; ++slot)
        std::ranges::transform(partial[0], partial[slot], partial[0].begin(), std::plus{});
    int corpus_lines = 0;
    for (const auto& file : files) corpus_lines += static_cast<int>(file.lines.size());
    ranker.weigh(partial[0], corpus_lines);

    constexpr double min_dense = 0.42;      // The least cosine of a file that only its meaning finds.
    std::vector<File*> order;
    for (auto& file : files) if (!file.lines.empty()) order.push_back(&file);
    if (!query.empty()) {
        std::ranges::sort(order, [](const File* a, const File* b) {
            return a->cosine == b->cosine ? a->path < b->path : a->cosine > b->cosine;
        });
        // Unanswerable queries otherwise keep every file: cosine RRF scores every
        // spanned path. Drop dense-only files below a calibrated floor so empty
        // queries can refuse, while lexical hits and strong paraphrases remain.
        double peak = order.empty() ? -2 : order.front()->cosine;
        bool any_lexical = std::ranges::any_of(order, [](const File* file) { return file->score > 0; });
        size_t rank = 0;
        for (auto* file : order) {
            if (file->cosine < min_dense && file->score == 0) continue;
            file->score += 1 / (k + rank + 1);
            ++rank;
        }
        std::erase_if(order, [](const File* file) { return file->score == 0; });
        if (peak < min_dense && !any_lexical && order.empty()) return selected;
    }
    if (hybrid) for (auto& file : files) if (file.named) file.score += 1;
    std::vector<std::pair<File*, const Passage*>> best;
    if (hybrid && terms.size() >= 3) best = passages(files, terms.size());
    parallel(files.size(), workers, [&](unsigned, size_t i) { ranker.rank(files[i]); });
    if (mixed_query(req.task) || entrypoint_query(req.task)) {
        for (auto& file : files) {
            const auto path = file.path;
            const auto slash = path.rfind('/');
            const auto name = slash == string_view::npos ? path : path.substr(slash + 1);
            const auto folded_name = lower(string(name));
            const bool low = name == "CHANGELOG.md" || name == "package-lock.json" || name == "yarn.lock" ||
                             name == "pnpm-lock.yaml" || name == "Cargo.lock" || path.starts_with("test/") ||
                             path.starts_with("tests/") || path.find("/fixture/") != string_view::npos ||
                             path.find("/fixtures/") != string_view::npos;
            const bool named_file = query_names_file(req.task, path);
            if (low && !(req.compact && entry_word_query(req.task) && named_file)) {
                file.score *= 0.2;
                file.top = std::max(1, file.top / 5);
            }
            if (req.compact && entry_word_query(req.task) && !named_file) {
                const bool noise = folded_name == "package-lock.json" || folded_name == "yarn.lock" ||
                                   folded_name == "pnpm-lock.yaml" || folded_name == "cargo.lock" ||
                                   folded_name == "poetry.lock" || folded_name == "pipfile.lock" ||
                                   folded_name == "composer.lock" || folded_name.ends_with(".lock") ||
                                   folded_name.starts_with("changelog") || folded_name.starts_with("changes") ||
                                   folded_name.starts_with("history") || path.starts_with("test/") ||
                                   path.starts_with("tests/") || path.find("/test/") != string_view::npos ||
                                   path.find("/tests/") != string_view::npos || folded_name.starts_with("test_");
                if (noise) {
                    file.score *= 0.2;
                    file.top = std::max(1, file.top / 5);
                }
            }
            if (entrypoint_query(req.task)) {
                if (entry_file(path)) file.score += 2;
                if ((name.ends_with(".md") || name.ends_with(".markdown")) &&
                    !(req.compact && entry_word_query(req.task) && named_file)) {
                    file.score *= 0.2;
                    file.top = std::max(1, file.top / 5);
                }
            }
        }
    }
    if (req.compact && entry_word_query(req.task)) {
        for (auto& file : files) {
            const auto path = file.path;
            const auto slash = path.rfind('/');
            const auto name = slash == string_view::npos ? path : path.substr(slash + 1);
            const auto folded_name = lower(string(name));
            const bool named_file = query_names_file(req.task, path);
            if (named_file) {
                file.score += 100;
                file.top += 100;
                continue;
            }
            const bool noise = folded_name == "package-lock.json" || folded_name == "yarn.lock" ||
                               folded_name == "pnpm-lock.yaml" || folded_name == "cargo.lock" ||
                               folded_name == "poetry.lock" || folded_name == "pipfile.lock" ||
                               folded_name == "composer.lock" || folded_name.ends_with(".lock") ||
                               folded_name.starts_with("changelog") || folded_name.starts_with("changes") ||
                               folded_name.starts_with("history") || path.starts_with("test/") ||
                               path.starts_with("tests/") || path.find("/test/") != string_view::npos ||
                               path.find("/tests/") != string_view::npos || folded_name.starts_with("test_");
            if (noise) {
                file.score *= 0.2;
                file.top = std::max(1, file.top / 5);
            }
        }
    }

    auto file_list_doc = [&](const File* file, int line) {
        const auto path = file->path;
        if (!(path.ends_with(".md") || path.ends_with(".markdown"))) return false;
        const auto text = file->raw(line);
        int paths = 0, words = 0;
        string token;
        auto flush = [&] {
            if (token.empty()) return;
            const bool named = token.find('.') != string::npos || token.find('/') != string::npos;
            if (named) ++paths;
            else ++words;
            token.clear();
        };
        for (unsigned char c : text) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                c == '.' || c == '/')
                token.push_back(static_cast<char>(c));
            else flush();
        }
        flush();
        if (paths < 2 || words > 6) return false;
        if (query_names_file(req.task, path)) return false;
        const auto folded_line = lower(string(text));
        for (const auto& term : terms) {
            if (term.empty()) continue;
            if (folded_line.find(lower(term)) != string::npos) return false;
        }
        return true;
    };
    std::vector<std::pair<File*, int>> picked;
    auto pick = [&](File* file, int line) {
        if (file_list_doc(file, line)) {
            file->lines[line].placed = true;
            return false;
        }
        if (std::exchange(file->lines[line].placed, true)) return false;
        picked.emplace_back(file, line);
        return true;
    };
    if (!hybrid) {
        std::ranges::sort(order, [](const File* a, const File* b) {
            return a->score == b->score ? a->path < b->path : a->score > b->score;
        });
        prefer(order, path_of_file);
        for (auto* file : order) for (int line : file->matches) pick(file, line);
    } else {
        // Breadth first for the leading files, then deeper citations on the
        // highest-ranked files, then the remaining file citations.
        constexpr size_t depth_files = 3;
        std::ranges::sort(order, [](const File* a, const File* b) {
            if (a->named != b->named) return a->named;
            if (a->identifier != b->identifier) return a->identifier;
            if (a->top != b->top) return a->top > b->top;
            return a->score == b->score ? a->path < b->path : a->score > b->score;
        });
        if (!query.empty()) {
            // Words and meaning count the same. Their scales differ, so each is measured against the best file.
            double words = 1, meaning = min_dense + 0.01;
            for (const auto* file : order) {
                words = std::max(words, static_cast<double>(file->top));
                meaning = std::max(meaning, file->cosine);
            }
            auto both = [&](const File* file) {
                return file->top / words + std::max(0.0, file->cosine - min_dense) / (meaning - min_dense);
            };
            std::ranges::stable_sort(order, [&](const File* a, const File* b) {
                return a->named != b->named ? a->named : both(a) > both(b);
            });
        }
        prefer(order, path_of_file);
        prefer(best, [](const auto& item) { return item.first->path; });
        auto second_line = [](const File* file) {
            if (file->caller >= 0 && !file->lines[file->caller].placed) return file->caller;
            for (int line : file->extras) if (!file->lines[line].placed) return line;
            return -1;
        };
        auto inside = [](const File& file, const Passage& passage) {
            std::vector<int> lines;
            for (int line : file.matches)
                if (!file.lines[line].prose && line != passage.definition &&
                    Ranker::passage_of(file, line) == passage.definition) lines.push_back(line);
            return lines;
        };
        // Definitions only get the space left over by the best lines of the leading files, so a small packet
        // still cites as many files.
        constexpr size_t leading_files = 8, inner_lines = 2;
        auto cost = [&](const File* file, int line) {
            return room.row + file->path.size() + file->lines[line].size;
        };
        size_t spent = 0, fitting = 0;
        for (size_t i = 0; i < std::min(order.size(), leading_files); ++i)
            if (order[i]->best >= 0) spent += cost(order[i], order[i]->best);
        for (auto [file, passage] : best) {
            spent += cost(file, passage->definition);
            auto lines = inside(*file, *passage);
            for (size_t i = 0; i < std::min(lines.size(), inner_lines); ++i) spent += cost(file, lines[i]);
            if (spent > room.bytes) break;
            ++fitting;
        }
        best.resize(fitting);
        // One strong line per file first, so a long matching document cannot fill the byte
        // budget before later files are cited. The best definitions take turns with the best files.
        for (size_t i = 0; i < std::max(order.size(), best.size()); ++i) {
            if (i < best.size()) {
                auto [file, passage] = best[i];
                pick(file, passage->definition);
                size_t left = inner_lines;
                for (int line : inside(*file, *passage)) if (left && pick(file, line)) --left;
            }
            if (i >= order.size() || order[i]->best < 0) continue;
            auto* file = order[i];
            pick(file, file->best);
            int next = second_line(file);
            if (next >= 0 && looks_like_definition(trimmed_view(file->raw(next)))) pick(file, next);
        }
        for (auto* file : order)
            if (int next = second_line(file); next >= 0) pick(file, next);
        for (size_t i = 0; i < depth_files && i < order.size(); ++i) {
            size_t added = 0;
            for (int line : order[i]->extras)
                if (pick(order[i], line) && ++added == 6) break;
        }
        for (auto* file : order) for (int line : file->extras) pick(file, line);
    }
    selected.reserve(picked.size());
    for (auto [file, line] : picked) {
        if (loaded) selected.push_back(&index.spans[file->first_span + line]);
        else selected.push_back(&index.spans.emplace_back(
            Span{file->path, file->raw(line), {}, file->lines[line].number, {}, file->source}));
    }
    if (!hybrid || entrypoint_query(req.task)) {
        if (req.compact && entry_word_query(req.task) && req.focus.empty()) {
            constexpr size_t entry_file_cap = 6;
            std::vector<string> kept;
            std::vector<const Span*> capped_spans;
            size_t dropped = 0, unnamed = 0;
            for (auto* span : selected) {
                const bool named_file_hit = query_names_file(req.task, span->path);
                const bool already = std::ranges::find(kept, span->path) != kept.end();
                if (!already && !named_file_hit && unnamed >= entry_file_cap) {
                    ++dropped;
                    continue;
                }
                if (!already) {
                    kept.emplace_back(span->path);
                    if (!named_file_hit) ++unnamed;
                }
                capped_spans.push_back(span);
            }
            if (req.search_page) {
                std::unordered_set<const Span*> kept_set(capped_spans.begin(), capped_spans.end());
                std::vector<const Span*> deferred;
                for (auto* span : selected) {
                    if (!kept_set.contains(span))
                        deferred.push_back(span);
                }
                capped_spans.insert(capped_spans.end(), deferred.begin(), deferred.end());
            }
            selected.swap(capped_spans);
            if (capped) *capped = dropped;
        }
        add_reexport_rows(index, inv, req, loaded, selected, branch);
        return selected;
    }

    // Follow only literal, project-relative filename mentions, one hop.
    constexpr int linked_lines = 8;
    std::set<string_view> linked;
    auto space = [](char c) { return c == ' ' || (c >= '\t' && c <= '\r'); };
    for (auto [file, line] : picked) {
        auto text = file->raw(line);
        for (size_t pos = 0; linked.size() < 8 && pos < text.size();) {
            while (pos < text.size() && space(text[pos])) ++pos;
            auto start = pos;
            bool dotted = false;
            for (; pos < text.size() && !space(text[pos]); ++pos) dotted |= text[pos] == '.';
            if (!dotted) continue;
            auto name = text.substr(start, pos - start);
            while (!name.empty() && string_view(".,;:)`'\"").find(name.back()) != string_view::npos)
                name.remove_suffix(1);
            if (name.find('.') == string_view::npos || name == file->path || !name.starts_with(req.prefix) || !allowed(name))
                continue;
            if (auto known = by_path.find(name); known != by_path.end()) {
                linked.insert(known->first);
                continue;
            }
            if (loaded) continue;
            auto other = inv.files.find(string(name));
            if (other == inv.files.end()) continue;
            auto& target = file_at(other->first);
            target.source = &other->second;
            target.text = other->second;
            each_line(target.text, [&](int number, string_view found) {
                target.lines.push_back({static_cast<uint32_t>(found.data() - target.text.data()),
                                        static_cast<uint32_t>(found.size()), number});
            });
            if (target.lines.empty()) by_path.erase(other->first);
            else linked.insert(other->first);
        }
        if (linked.size() == 8) break;
    }
    for (auto path : linked) {
        auto& file = *by_path.at(path);
        for (size_t i = 0; i < file.lines.size() && file.lines[i].number <= linked_lines; ++i) {
            if (std::exchange(file.lines[i].placed, true)) continue;
            if (loaded) selected.push_back(&index.spans[file.first_span + i]);
            else selected.push_back(&index.spans.emplace_back(
                Span{file.path, file.raw(static_cast<int>(i)), {}, file.lines[i].number, {}, file.source}));
        }
    }
    if (req.compact && entry_word_query(req.task) && req.focus.empty()) {
        constexpr size_t entry_file_cap = 6;
        std::vector<string> kept;
        std::vector<const Span*> capped_spans;
        size_t dropped = 0, unnamed = 0;
        for (auto* span : selected) {
            const bool named_file_hit = query_names_file(req.task, span->path);
            const bool already = std::ranges::find(kept, span->path) != kept.end();
            if (!already && !named_file_hit && unnamed >= entry_file_cap) {
                ++dropped;
                continue;
            }
            if (!already) {
                kept.emplace_back(span->path);
                if (!named_file_hit) ++unnamed;
            }
            capped_spans.push_back(span);
        }
        if (req.search_page) {
            std::unordered_set<const Span*> kept_set(capped_spans.begin(), capped_spans.end());
            std::vector<const Span*> deferred;
            for (auto* span : selected) {
                if (!kept_set.contains(span))
                    deferred.push_back(span);
            }
            capped_spans.insert(capped_spans.end(), deferred.begin(), deferred.end());
        }
        selected.swap(capped_spans);
        if (capped) *capped = dropped;
    }
    add_reexport_rows(index, inv, req, loaded, selected, branch);
    return selected;
}
}
