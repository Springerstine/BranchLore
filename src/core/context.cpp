#include "memory/memory.hpp"
#include "adapters/git.hpp"
#ifdef BRANCHLORE_STRUCTURE
#include "adapters/structure.hpp"
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace lore {
namespace {
struct Request {
    int64_t budget = 0;
    int around = 0;
    string task, match, focus, prefix, to;
    string view = "find_code";
    std::vector<string> terms, handles, anchors;
    bool explore = false;
};

Request validate(string_view op, const json::object& args, const Project& project) {
    Request r;
    if (op == "index" || op == "status" || op == "rebuild") {
        if (!args.empty()) throw Error("invalid_arguments");
        return r;
    }
    if (op != "context" && op != "expand" && op != "explore") throw Error("unsupported_operation");
    if (op == "explore") r.explore = true;
    auto* b = args.if_contains("budget");
    if (!b || !b->is_object() || b->as_object().size() != 1) throw Error("invalid_budget");
    auto* bytes = b->as_object().if_contains("bytes");
    if (!bytes || !bytes->is_int64() || bytes->as_int64() <= 0 || bytes->as_int64() > max_budget)
        throw Error("invalid_budget");
    r.budget = bytes->as_int64();
    if (op == "expand") {
        auto* batch = args.if_contains("handles");
        if (args.size() != 2 || !batch || !batch->is_array() || batch->as_array().empty() ||
            batch->as_array().size() > max_handles) throw Error("invalid_arguments");
        for (const auto& h : batch->as_array()) {
            if (!h.is_string() || h.as_string().empty() || h.as_string().size() > 128)
                throw Error("invalid_handle");
            r.handles.emplace_back(h.as_string());
        }
        return r;
    }
    for (const auto& item : args) {
        auto key = item.key();
        if (project.compact) {
            if (key == "scope") {
                auto scope = field(args, "scope", 2048, "invalid_scope");
                if (scope.ends_with('/')) scope.pop_back();
                check_path(scope, "invalid_scope");
                r.prefix = scope + "/";
                continue;
            }
            if (project.grouped && key == "focus") {
                r.focus = field(args, "focus", 2060, "invalid_focus");
                continue;
            }
            if (key != "task" && key != "budget" && key != "around") throw Error("invalid_arguments");
            continue;
        }
        if (key != "task" && key != "budget" && key != "view" && key != "anchors" && key != "to" &&
            key != "phase" && key != "proposed_changes" && key != "prior_receipt")
            throw Error("invalid_arguments");
    }
    if (auto* radius = args.if_contains("around")) {
        if (!radius->is_int64() || radius->as_int64() < 0 || radius->as_int64() > max_around)
            throw Error("invalid_arguments");
        r.around = static_cast<int>(radius->as_int64());
    }
    if (args.contains("view")) r.view = field(args,"view");
    if (r.view != "find_code" && r.view != "impact_slice" && r.view != "repo_map" &&
        r.view != "symbol_history" && r.view != "path" && r.view != "explain") throw Error("unsupported_view");
    if (r.view == "path") r.to = field(args,"to",192);
    else if (args.contains("to")) throw Error("invalid_arguments");
    if (r.view == "path" || r.view == "explain") {
        if (args.contains("anchors") || args.contains("proposed_changes")) throw Error("invalid_arguments");
        field(args,"task",192,"invalid_task");
    }
    if (auto* a = args.if_contains("anchors")) {
        if (!a->is_array() || a->as_array().empty() || a->as_array().size() > 16) throw Error("invalid_arguments");
        for (const auto& path : a->as_array()) {
            if (!path.is_string()) throw Error("invalid_arguments");
            r.anchors.emplace_back(path.as_string());
            check_path(r.anchors.back());
        }
    }
    if (args.contains("phase")) field(args,"phase",64);
    auto* task = args.if_contains("task");
    if (!task || !task->is_string())
        throw Error("invalid_arguments");
    r.task = string(task->as_string());
    if (r.task.size() > max_line || !utf8(r.task) || r.task.find('\0') != string::npos ||
        r.task.find_first_not_of(" \t\n\r\v\f") == string::npos) throw Error("invalid_task");
    string words = lower(r.task);
    for (char& c : words) {
        if (static_cast<unsigned char>(c) < 128 && !std::isalnum(static_cast<unsigned char>(c)) && c != '_')
            c = ' ';
    }
    std::istringstream input(words);
    string word;
    while (input >> word) {
        if (word.find_first_not_of('_') == string::npos ||
            std::ranges::find(r.terms, word) != r.terms.end()) continue;
        if (r.terms.size() == 128) throw Error("too_many_terms");
        r.terms.push_back(word);
        if (!r.match.empty()) r.match += " OR ";
        r.match += "\"" + word + "\"";
    }
    return r;
}

struct Rank {
    double score = 0;
    double cosine = -2;
    const Span* best = nullptr;
    std::vector<const Span*> lines;
};

bool ident_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

struct Piece {
    uint16_t begin = 0;
    uint16_t end = 0;
};

std::vector<Piece> token_spans(string_view text) {
    std::vector<Piece> tokens;
    for (size_t i = 0; i < text.size();) {
        while (i < text.size() && !ident_char(text[i])) ++i;
        size_t j = i;
        while (j < text.size() && ident_char(text[j])) ++j;
        if (j > i) tokens.push_back({static_cast<uint16_t>(i), static_cast<uint16_t>(j)});
        i = j;
    }
    return tokens;
}

string_view piece_of(string_view text, Piece piece) {
    return text.substr(piece.begin, piece.end - piece.begin);
}

void fold_ascii(string& text) {
    for (char& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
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

bool generic_affix(const string& term) {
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

bool token_hit(string_view token, string_view term) {
    if (affix_hit_view(token, term)) return true;
    size_t start = 0;
    while (start <= token.size()) {
        auto sep = token.find('_', start);
        auto part = token.substr(start, sep == string::npos ? token.size() - start : sep - start);
        if (affix_hit_view(part, term)) return true;
        if (sep == string::npos) break;
        start = sep + 1;
    }
    return false;
}

bool term_on_line(string_view line, const std::vector<Piece>& tokens, const string& term) {
    for (auto span : tokens) {
        auto token = piece_of(line, span);
        if (token == term) return true;
        if (!generic_affix(term) && token_hit(token, term)) return true;
        size_t start = 0;
        while (start <= token.size()) {
            auto sep = token.find('_', start);
            auto part = token.substr(start, sep == string::npos ? token.size() - start : sep - start);
            if (part == term) return true;
            start = sep == string::npos ? token.size() + 1 : sep + 1;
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
    if (trimmed.find('(') != string_view::npos || trimmed.find("::") != string_view::npos) return false;
    auto colon = trimmed.find(':');
    if (colon == string_view::npos || colon == 0) return false;
    auto left = trimmed.substr(0, colon);
    while (!left.empty() && (left.back() == ' ' || left.back() == '\t')) left.remove_suffix(1);
    if (left.empty() || left.find_first_of(" \t") != string_view::npos) return false;
    for (char c : left) if (!ident_char(c)) return false;
    auto right = trimmed.substr(colon + 1);
    while (!right.empty() && (right.front() == ' ' || right.front() == '\t')) right.remove_prefix(1);
    if (right.empty() || !(std::isalpha(static_cast<unsigned char>(right.front())) || right.front() == '_'))
        return false;
    return true;
}

bool name_prefixes_term(string_view name, string_view term) {
    return name.size() >= 4 && term.size() > name.size() && term.starts_with(name);
}

bool prose_line(string_view trimmed) {
    return trimmed.starts_with("//") || trimmed.starts_with("#") || trimmed.starts_with("/*") ||
           trimmed.starts_with("*") || trimmed.starts_with("\"\"\"") || trimmed.starts_with("'''") ||
           trimmed.starts_with(":param") || trimmed.starts_with("@param") ||
           trimmed.starts_with(":returns") || trimmed.starts_with(":rtype");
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
        if (open != string_view::npos && i >= open && count > 1) break;
    }
    if (!count) return {};
    auto head = piece_of(trimmed, first);
    if ((head == "def" || head == "class" || head == "function" || head == "fn") && count > 1)
        return piece_of(trimmed, second);
    if (open == string_view::npos) return {};
    return before_paren.begin == before_paren.end ? string_view{} : piece_of(trimmed, before_paren);
}

bool looks_like_definition(string_view trimmed) {
    if (trimmed.starts_with("if ") || trimmed.starts_with("if(") || trimmed.starts_with("for ") ||
        trimmed.starts_with("for(") || trimmed.starts_with("while ") || trimmed.starts_with("while(") ||
        trimmed.starts_with("switch ") || trimmed.starts_with("switch(") || trimmed.starts_with("return ") ||
        trimmed.starts_with("throw ") || trimmed.starts_with("} "))
        return false;
    if (trimmed.starts_with("def ") || trimmed.starts_with("class ") || trimmed.starts_with("function ") ||
        trimmed.starts_with("fn "))
        return true;
    auto open = trimmed.find('(');
    if (open == string_view::npos) return false;
    if (trimmed.find('=') != string_view::npos && trimmed.find('=') < open) return false;
    if (defined_name(trimmed).empty()) return false;
    if (trimmed.find("::") != string_view::npos && trimmed.find("::") < open &&
        trimmed.find('{') == string_view::npos)
        return false;
    return trimmed.find('{') != string_view::npos || trimmed.ends_with(':') || trimmed.ends_with(',') ||
           trimmed.ends_with(')');
}

bool defines_term(string_view trimmed, const std::vector<Piece>& tokens, const std::vector<string>& terms) {
    if (trimmed.starts_with("if ") || trimmed.starts_with("if(") || trimmed.starts_with("for ") ||
        trimmed.starts_with("for(") || trimmed.starts_with("while ") || trimmed.starts_with("while(") ||
        trimmed.starts_with("switch ") || trimmed.starts_with("switch(") || trimmed.starts_with("return ") ||
        trimmed.starts_with("throw ") || trimmed.starts_with("} "))
        return false;
    if (trimmed.starts_with("def ") || trimmed.starts_with("class ") || trimmed.starts_with("function ") ||
        trimmed.starts_with("fn "))
        return true;
    auto open = trimmed.find('(');
    if (open == string_view::npos) return false;
    // Calls such as fs::create_directories(...) are not definitions.
    if (trimmed.find("::") != string_view::npos && trimmed.find("::") < open &&
        trimmed.find('{') == string_view::npos)
        return false;
    if (trimmed.find('{') == string_view::npos && !trimmed.ends_with(')') && !trimmed.ends_with(','))
        return false;
    for (const auto& term : terms) {
        for (auto span : tokens) {
            auto token = piece_of(trimmed, span);
            if (token != term && !token_hit(token, term)) continue;
            auto pos = trimmed.find(token);
            if (pos == string_view::npos) continue;
            pos += token.size();
            while (pos < trimmed.size() && (trimmed[pos] == ' ' || trimmed[pos] == '\t')) ++pos;
            if (pos < trimmed.size() && trimmed[pos] == '(') return true;
        }
    }
    return false;
}

int line_score_tokens(string_view line, const std::vector<Piece>& tokens, const string& exact,
                      const std::vector<string>& terms, const std::map<string, int>* df = nullptr,
                      int lines = 0) {
    int score = 0, hits = 0;
    if (!exact.empty() && line.find(exact) != string::npos) score += 80;
    for (const auto& term : terms) {
        if (!term_on_line(line, tokens, term)) continue;
        ++hits;
        int weight = 10;
        if (df) {
            auto it = df->find(term);
            int freq = it == df->end() ? 1 : std::max(1, it->second);
            weight = static_cast<int>(10.0 * std::log(2.0 + static_cast<double>(std::max(lines, 1)) / freq));
        }
        score += std::max(weight, 1);
    }
    score += hits * hits * 12;
    string trimmed(line);
    while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) trimmed.erase(trimmed.begin());
    if (defines_term(trimmed, tokens, terms) && hits) score += 48;
    if (trimmed.starts_with("//") || trimmed.starts_with("#") || trimmed.starts_with("/*") ||
        trimmed.starts_with("*") || trimmed.starts_with("\"\"\"") || trimmed.starts_with("'''"))
        score -= 36;
    if (trimmed.starts_with("#include") || trimmed.starts_with("import ") || trimmed.starts_with("from "))
        score -= 12;
    return score;
}

int line_score(const Span& span, const string& exact, const std::vector<string>& terms,
               const std::map<string, int>* df = nullptr, int lines = 0) {
    string line = span.text;
    fold_ascii(line);
    bool maybe = !exact.empty() && line.find(exact) != string::npos;
    if (!maybe)
        maybe = std::ranges::any_of(terms, [&](const string& t) { return line.find(t) != string::npos; });
    if (!maybe) return 0;
    auto tokens = token_spans(line);
    return line_score_tokens(line, tokens, exact, terms, df, lines);
}


std::vector<const Span*> select(Index& index, const Request& req, const Inventory& inv, Database* deferred,
                                const std::vector<float>& query, json::array& errors, const string& retrieval,
                                bool grouped = false) {
    std::vector<const Span*> selected;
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
    std::map<string, Rank> files;
    constexpr double k = 60;
    if (retrieval == "graph" || retrieval == "graph_spans") return selected;
    if (retrieval != "dense" || query.empty())
        for (size_t i = 0; i < index.lexical.size(); ++i)
            files[index.lexical[i]].score += 1 / (k + i + 1);
    for (const auto& span : index.spans) {
        auto& file = files[span.path];
        file.lines.push_back(&span);
        if (!query.empty()) {
            if (span.vector.size() != query.size()) throw Error("incompatible_vectors");
            double similarity = std::inner_product(query.begin(), query.end(), span.vector.begin(), 0.0);
            if (!std::isfinite(similarity)) throw Error("invalid_vectors");
            if (similarity > file.cosine) {
                file.cosine = similarity;
                file.best = &span;
            }
        }
    }
    const string exact = lower(req.task);
    const auto ranked_terms = distinctive_terms(req.terms);
    auto named = [&](const string& path) {
        return lower(path) == exact || lower(fs::path(path).filename().string()) == exact;
    };
    std::optional<Statement> by_path;
    auto load = [&](const string& path, Rank& file, int limit = -1) {
        by_path->bind(1, path);
        by_path->bind(2, limit);
        while (by_path->row()) {
            auto& span = index.spans.emplace_back(Span{path, by_path->text(0), by_path->text(2), by_path->number(1), {}});
            file.lines.push_back(&span);
        }
        by_path->reset();
    };
    if (deferred) {
        by_path.emplace(*deferred, "SELECT body,line,handle FROM spans WHERE path=? ORDER BY line LIMIT ?");
        for (auto it = inv.files.lower_bound(req.prefix);
             it != inv.files.end() && it->first.starts_with(req.prefix); ++it)
            if (named(it->first)) files.try_emplace(it->first);
        for (auto& [path, file] : files) {
            if (!inv.files.contains(path)) continue;
            string_view rest = inv.files.at(path);
            int number = 0;
            while (!rest.empty()) {
                auto end = rest.find('\n');
                auto piece = rest.substr(0, end);
                if (piece.ends_with('\r')) piece.remove_suffix(1);
                ++number;
                if (piece.size() <= max_line && piece.find_first_not_of(" \t") != string_view::npos) {
                    auto& span = index.spans.emplace_back(Span{path, string(piece), "", number, {}});
                    file.lines.push_back(&span);
                }
                if (end == string_view::npos) break;
                rest.remove_prefix(end + 1);
            }
        }
    }
    std::vector<string> order;
    for (const auto& [path, file] : files) if (!file.lines.empty()) order.push_back(path);
    if (!query.empty()) {
        std::stable_sort(order.begin(), order.end(), [&](const auto& a, const auto& b) {
            auto x = files.at(a).cosine, y = files.at(b).cosine;
            return x == y ? a < b : x > y;
        });
        // Unanswerable queries otherwise keep every file: cosine RRF scores every
        // spanned path. Drop dense-only files below a calibrated floor so empty
        // queries can refuse, while lexical hits and strong paraphrases remain.
        constexpr double min_dense = 0.42;
        double peak = order.empty() ? -2 : files.at(order.front()).cosine;
        bool any_lexical = std::ranges::any_of(order, [&](const string& path) {
            return files.at(path).score > 0;
        });
        size_t rank = 0;
        for (const auto& path : order) {
            auto& file = files.at(path);
            if (file.cosine < min_dense && file.score == 0) continue;
            file.score += 1 / (k + rank + 1);
            ++rank;
        }
        std::erase_if(order, [&](const string& path) { return files.at(path).score == 0; });
        if (peak < min_dense && !any_lexical && order.empty()) return selected;
    }
    for (auto& [path, file] : files) {
        if (retrieval == "hybrid" && named(path))
            file.score += 1;
    }
    std::ranges::sort(order, [&](const auto& a, const auto& b) {
        auto x = files.at(a).score, y = files.at(b).score;
        return x == y ? a < b : x > y;
    });
    std::set<string> linked;
    std::vector<const Span*> extra;
    std::map<string, const Span*> callers;
    std::map<string, int> df;
    int corpus_lines = 0;
    struct LineHit {
        string folded;
        std::vector<Piece> tokens;
        std::vector<char> term_hit;
        bool definition = false;
    };
    std::unordered_map<const Span*, LineHit> hits;
    std::vector<const Rank*> ranked_files;
    for (const auto& [path, file] : files) ranked_files.push_back(&file);
    unsigned workers = std::min(4u, std::max(1u, std::thread::hardware_concurrency()));
    if (ranked_files.size() < 8) workers = 1;
    std::vector<std::unordered_map<const Span*, LineHit>> partial_hits(workers);
    std::vector<std::map<string, int>> partial_df(workers);
    std::vector<int> partial_lines(workers);
    std::vector<std::unordered_set<const Span*>> partial_prose(workers);
    std::vector<std::unordered_map<const Span*, const Span*>> partial_enclosing(workers);
    auto scan_files = [&](unsigned slot) {
        string line;
        for (size_t i = slot; i < ranked_files.size(); i += workers) {
            const auto& file = *ranked_files[i];
            partial_lines[slot] += static_cast<int>(file.lines.size());
            bool in_doc = false;
            string delim;
            std::vector<const Span*> open_defs;
            for (const auto* span : file.lines) {
                line.assign(span->text);
                if (line.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") != string::npos) fold_ascii(line);
                auto trimmed = trimmed_view(line);
                if (in_doc || prose_line(trimmed)) partial_prose[slot].insert(span);
                int indent = indent_of(span->text);
                while (!open_defs.empty() && span->text.find_first_not_of(" \t") != string::npos &&
                       indent <= indent_of(open_defs.back()->text))
                    open_defs.pop_back();
                if (!open_defs.empty()) partial_enclosing[slot][span] = open_defs.back();
                bool maybe_def = trimmed.starts_with("def ") || trimmed.starts_with("class ") ||
                                 trimmed.starts_with("function ") || trimmed.starts_with("fn ");
                if (!maybe_def && trimmed.find('(') != string_view::npos) {
                    auto open = trimmed.find('(');
                    maybe_def = (trimmed.find('{') != string_view::npos || trimmed.ends_with(':') ||
                                 trimmed.ends_with(',') || trimmed.ends_with(')')) &&
                                !(trimmed.find('=') != string_view::npos && trimmed.find('=') < open);
                }
                if (!partial_prose[slot].contains(span) && maybe_def && looks_like_definition(trimmed))
                    open_defs.push_back(span);
                for (string_view mark : {string_view("\"\"\""), string_view("'''")}) {
                    if (trimmed.find(mark) == string_view::npos) continue;
                    size_t pos = 0;
                    int count = 0;
                    while ((pos = trimmed.find(mark, pos)) != string_view::npos) {
                        ++count;
                        pos += mark.size();
                    }
                    if (!count) continue;
                    if (!in_doc) {
                        in_doc = count % 2 == 1;
                        delim = string(mark);
                    } else if (delim == mark && count % 2 == 1) {
                        in_doc = false;
                        delim.clear();
                    }
                }
                bool maybe = !exact.empty() && line.find(exact) != string::npos;
                if (!maybe)
                    maybe = std::ranges::any_of(ranked_terms, [&](const string& t) {
                        return line.find(t) != string::npos;
                    });
                if (!maybe && (trimmed.starts_with("def ") || trimmed.starts_with("class ") ||
                               trimmed.starts_with("function ") || trimmed.starts_with("fn "))) {
                    auto name = defined_name(trimmed);
                    maybe = std::ranges::any_of(ranked_terms, [&](const string& term) {
                        return name_prefixes_term(name, term);
                    });
                }
                if (!maybe) continue;
                LineHit hit;
                hit.folded = std::move(line);
                hit.tokens = token_spans(hit.folded);
                hit.term_hit.assign(ranked_terms.size(), 0);
                auto name = defined_name(trimmed_view(hit.folded));
                bool definition_line = looks_like_definition(trimmed_view(hit.folded));
                for (size_t t = 0; t < ranked_terms.size(); ++t) {
                    if (!term_on_line(hit.folded, hit.tokens, ranked_terms[t]) &&
                        !(definition_line && name_prefixes_term(name, ranked_terms[t])))
                        continue;
                    hit.term_hit[t] = 1;
                    ++partial_df[slot][ranked_terms[t]];
                }
                partial_hits[slot].emplace(span, std::move(hit));
            }
        }
    };
    if (workers == 1) scan_files(0);
    else {
        std::vector<std::thread> threads;
        for (unsigned slot = 1; slot < workers; ++slot) threads.emplace_back(scan_files, slot);
        scan_files(0);
        for (auto& thread : threads) thread.join();
    }
    std::unordered_set<const Span*> prose;
    std::unordered_map<const Span*, const Span*> enclosing;
    for (unsigned slot = 0; slot < workers; ++slot) {
        corpus_lines += partial_lines[slot];
        for (auto& [term, count] : partial_df[slot]) df[term] += count;
        for (auto& [span, hit] : partial_hits[slot]) hits.emplace(span, std::move(hit));
        prose.insert(partial_prose[slot].begin(), partial_prose[slot].end());
        enclosing.insert(partial_enclosing[slot].begin(), partial_enclosing[slot].end());
    }
    std::unordered_map<const Span*, int> cached_scores;
    for (auto& [span, hit] : hits) {
        int score = 0, matched = 0;
        if (!exact.empty() && hit.folded.find(exact) != string::npos) score += 80;
        for (size_t i = 0; i < ranked_terms.size(); ++i) {
            if (!hit.term_hit[i]) continue;
            ++matched;
            auto found = df.find(ranked_terms[i]);
            int freq = found == df.end() ? 1 : std::max(1, found->second);
            int weight = static_cast<int>(10.0 * std::log(2.0 + static_cast<double>(std::max(corpus_lines, 1)) / freq));
            score += std::max(weight, 1);
        }
        score += matched * matched * 12;
        bool exact_token = false;
        bool identifier_hit = false;
        bool only_quoted = matched > 0;
        std::vector<char> outside(hit.tokens.size(), 1);
        if (hit.folded.find('"') != string::npos || hit.folded.find('\'') != string::npos) {
            for (size_t t = 0; t < hit.tokens.size(); ++t) {
                auto quote = hit.folded.rfind('"', hit.tokens[t].begin);
                auto quote2 = hit.folded.rfind('\'', hit.tokens[t].begin);
                auto open = std::max(quote == string::npos ? 0 : quote, quote2 == string::npos ? 0 : quote2);
                if (open == 0 && quote == string::npos && quote2 == string::npos) outside[t] = 1;
                else {
                    char q = hit.folded[open];
                    auto close = hit.folded.find(q, open + 1);
                    outside[t] = (close == string::npos || close > hit.tokens[t].begin) ? 0 : 1;
                }
            }
        }
        for (size_t i = 0; i < ranked_terms.size(); ++i) {
            if (!hit.term_hit[i]) continue;
            bool token_exact = false;
            bool outside_quote = false;
            for (size_t t = 0; t < hit.tokens.size(); ++t) {
                auto token = piece_of(hit.folded, hit.tokens[t]);
                if (token != ranked_terms[i] && !(token.size() > ranked_terms[i].size() &&
                    (token.starts_with(ranked_terms[i]) || token.ends_with(ranked_terms[i]))))
                    continue;
                if (token == ranked_terms[i]) token_exact = true;
                else if (token.size() > ranked_terms[i].size()) identifier_hit = true;
                outside_quote = outside[t] != 0;
            }
            if (token_exact) exact_token = true;
            if (outside_quote) only_quoted = false;
        }
        if (exact_token) score += 16;
        if (identifier_hit) score += 24;
        if (only_quoted) score -= 24;
        string_view trimmed = hit.folded;
        while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) trimmed.remove_prefix(1);
        auto name = defined_name(trimmed);
        bool name_matches = false;
        for (const auto& term : ranked_terms) {
            if (name == term || name_prefixes_term(name, term)) name_matches = true;
        }
        if (declaration_line(trimmed)) score -= 36;
        hit.definition = looks_like_definition(trimmed) && name_matches && matched;
        if (hit.definition) score += 48;
        if (prose_line(trimmed))
            score -= 36;
        if (trimmed.starts_with("#include") || trimmed.starts_with("import ") || trimmed.starts_with("from "))
            score -= 12;
        cached_scores.emplace(span, score);
    }
    auto score_of = [&](const Span* span) {
        auto it = cached_scores.find(span);
        return it == cached_scores.end() ? 0 : it->second;
    };
    auto import_line = [](const Span* span) {
        string_view text = span->text;
        while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
        return text.starts_with("import ") || text.starts_with("from ") || text.starts_with("#include");
    };
    std::unordered_map<const Span*, char> weak_line;
    auto weak_of = [&](const Span* span) {
        auto found = weak_line.find(span);
        if (found != weak_line.end() && (found->second & 4)) return (found->second & 1) != 0;
        bool weak = prose.contains(span) || import_line(span);
        char bits = found == weak_line.end() ? 0 : found->second;
        weak_line[span] = static_cast<char>((bits & ~1) | (weak ? 1 : 0) | 4);
        return weak;
    };
    auto better = [&](const Span* a, const Span* b) {
        auto x = score_of(a), y = score_of(b);
        bool prose_a = weak_of(a), prose_b = weak_of(b);
        if (prose_a != prose_b && x > 0 && y > 0) return !prose_a;
        if (x != y) return x > y;
        auto definition = [&](const Span* span) {
            auto found = weak_line.find(span);
            if (found != weak_line.end() && (found->second & 8)) return (found->second & 2) != 0;
            bool def = looks_like_definition(trimmed_view(span->text));
            char bits = found == weak_line.end() ? 0 : found->second;
            weak_line[span] = static_cast<char>((bits & ~2) | (def ? 2 : 0) | 8);
            return def;
        };
        bool def_a = definition(a), def_b = definition(b);
        if (def_a != def_b) return def_a;
        auto control = [](const Span* span) {
            auto text = trimmed_view(span->text);
            return text.starts_with("if ") || text.starts_with("if(") || text.starts_with("for ") ||
                   text.starts_with("for(") || text.starts_with("while ") || text.starts_with("while(") ||
                   text.starts_with("switch ") || text.starts_with("switch(");
        };
        if (control(a) != control(b)) return control(a);
        if (a->text.size() != b->text.size()) return a->text.size() < b->text.size();
        if (a->path != b->path) return a->path < b->path;
        return a->line < b->line;
    };
    auto best_match = [&](const Rank& file, const std::vector<const Span*>& matches) {
        if (file.best && std::ranges::find(matches, file.best) != matches.end()) return file.best;
        return *std::ranges::max_element(matches, [&](const Span* a, const Span* b) {
            return better(b, a);
        });
    };
    for (const auto& path : order) {
        auto& file = files.at(path);
        if (!file.score) break;
        if (retrieval == "dense" && file.best) {
            selected.push_back(file.best);
            continue;
        }
        std::vector<const Span*> matches;
        for (const auto* span : file.lines) {
            if (span == file.best) {
                matches.push_back(span);
                continue;
            }
            if (score_of(span) > 0) matches.push_back(span);
        }
        if (matches.empty()) matches.push_back(file.lines.front());
        if (retrieval != "hybrid") std::ranges::sort(matches, better);
        if (retrieval == "hybrid") {
            // Keep one strong line per file first so a long matching document cannot
            // fill the byte budget before later files are cited. Remaining matches
            // follow, which preserves identifier precision when the budget allows.
            auto* best = best_match(file, matches);
            selected.push_back(best);
            const Span* owner = looks_like_definition(trimmed_view(best->text)) ? best : nullptr;
            if (!owner) {
                auto found = enclosing.find(best);
                if (found != enclosing.end()) owner = found->second;
            }
            if (owner && owner != best) extra.push_back(owner);
            if (owner) {
                string owner_folded = owner->text;
                fold_ascii(owner_folded);
                auto owner_name = string(defined_name(trimmed_view(owner_folded)));
                const Span* caller = nullptr;
                int caller_score = 0;
                if (owner_name.size() >= 4) {
                    for (const auto* body : file.lines) {
                        if (body->text.find(owner_name) == string::npos) {
                            string body_folded = body->text;
                            fold_ascii(body_folded);
                            if (body_folded.find(owner_name) == string::npos) continue;
                        }
                        auto found = enclosing.find(body);
                        if (found == enclosing.end() || found->second == owner) continue;
                        int body_score = score_of(body);
                        if (!caller || body_score > caller_score ||
                            (body_score == caller_score && found->second->line < caller->line)) {
                            caller = found->second;
                            caller_score = body_score;
                        }
                    }
                }
                if (caller && caller != best && caller != owner) {
                    extra.push_back(caller);
                    callers[path] = caller;
                }
            }
            for (auto* span : matches)
                if (span != best && span != owner) extra.push_back(span);
            continue;
        }
        selected.insert(selected.end(), matches.begin(), matches.end());
    }
    if (retrieval == "hybrid") {
        // Breadth first for the leading files, then deeper citations on the
        // highest-ranked files, then the remaining file citations.
        constexpr size_t depth_files = 3;
        std::vector<const Span*> ordered;
        std::set<const Span*> placed;
        auto take_best = [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end && i < order.size(); ++i) {
                int took = 0;
                for (auto* span : selected) {
                    if (span->path != order[i] || !placed.insert(span).second) continue;
                    ordered.push_back(span);
                    if (++took == 1) break;
                }
            }
        };
        std::map<string, std::vector<const Span*>> extra_by_path;
        for (auto* span : extra) extra_by_path[span->path].push_back(span);
        for (auto& [path, spans] : extra_by_path) std::ranges::stable_sort(spans, better);
        auto second_line = [&](const string& path) {
            auto caller = callers.find(path);
            if (caller != callers.end() && !placed.contains(caller->second)) return caller->second;
            auto extras = extra_by_path.find(path);
            if (extras == extra_by_path.end()) return static_cast<const Span*>(nullptr);
            for (auto* span : extras->second)
                if (!placed.contains(span)) return span;
            return static_cast<const Span*>(nullptr);
        };
        std::map<string, int> best_scores;
        for (const auto& path : order) best_scores[path] = 0;
        for (const auto& [span, score] : cached_scores)
            best_scores[span->path] = std::max(best_scores[span->path], score);
        std::set<string> identifier_files;
        bool any_identifier = std::ranges::any_of(ranked_terms, [](const string& term) {
            return term.find('_') != string::npos || term.size() >= 12;
        });
        if (any_identifier) {
            for (const auto& [span, hit] : hits) {
                if (identifier_files.contains(span->path)) continue;
                for (const auto& term : ranked_terms) {
                    if (term.find('_') == string::npos && term.size() < 12) continue;
                    if (hit.folded.find(term) == string::npos) continue;
                    identifier_files.insert(span->path);
                    break;
                }
            }
        }
        auto identifier_file = [&](const string& path) { return identifier_files.contains(path); };
        std::ranges::stable_sort(order, [&](const string& a, const string& b) {
            if (named(a) != named(b)) return named(a);
            if (identifier_file(a) != identifier_file(b)) return identifier_file(a);
            auto x = best_scores[a], y = best_scores[b];
            if (x != y) return x > y;
            auto fx = files.at(a).score, fy = files.at(b).score;
            return fx == fy ? a < b : fx > fy;
        });
        take_best(0, order.size());
        std::vector<const Span*> companions;
        std::set<const Span*> companion_placed;
        for (const auto& path : order) {
            for (auto* span : ordered) {
                if (span->path != path || !companion_placed.insert(span).second) continue;
                companions.push_back(span);
                auto* next = second_line(path);
                if (next && looks_like_definition(trimmed_view(next->text)) &&
                    companion_placed.insert(next).second)
                    companions.push_back(next);
                break;
            }
        }
        ordered.swap(companions);
        placed.swap(companion_placed);
        for (const auto& path : order) {
            auto* next = second_line(path);
            if (next && placed.insert(next).second) ordered.push_back(next);
        }
        for (size_t i = 0; i < depth_files && i < order.size(); ++i) {
            size_t added = 0;
            auto extras = extra_by_path.find(order[i]);
            if (extras == extra_by_path.end()) continue;
            for (auto* span : extras->second) {
                if (!placed.insert(span).second) continue;
                ordered.push_back(span);
                if (++added == 6) break;
            }
        }
        for (const auto& path : order) {
            auto extras = extra_by_path.find(path);
            if (extras == extra_by_path.end()) continue;
            for (auto* span : extras->second)
                if (placed.insert(span).second) ordered.push_back(span);
        }
        selected.swap(ordered);
    } else {
        std::ranges::stable_sort(extra, better);
        selected.insert(selected.end(), extra.begin(), extra.end());
    }
    if (retrieval != "hybrid") return selected;
    // Follow only literal, project-relative filename mentions, one hop.
    constexpr int linked_lines = 8;
    for (auto* span : selected) {
        std::istringstream input(span->text);
        string token;
        while (linked.size() < 8 && input >> token) {
            while (!token.empty() && string_view(".,;:)`'\"").find(token.back()) != string::npos)
                token.pop_back();
            if (token.find('.') == string::npos || token == span->path || !token.starts_with(req.prefix))
                continue;
            if (deferred && !files.contains(token) && inv.files.contains(token)) {
                Rank file;
                load(token, file, linked_lines);
                if (!file.lines.empty()) files.emplace(token, std::move(file));
            }
            if (files.contains(token)) linked.insert(token);
        }
        if (linked.size() == 8) break;
    }
    std::set<const Span*> seen(selected.begin(), selected.end());
    for (const auto& path : linked) {
        for (auto* line : files.at(path).lines)
            if (line->line <= linked_lines && seen.insert(line).second) selected.push_back(line);
    }
    if (deferred && !grouped) {
        Statement row(*deferred, "SELECT body,handle FROM spans WHERE path=? AND line=?");
        for (auto* span : selected) {
            if (!span->handle.empty()) continue;
            row.bind(1, span->path);
            row.bind(2, span->line);
            if (!row.row()) throw Error("storage_corrupt");
            auto* mutable_span = const_cast<Span*>(span);
            mutable_span->text = row.text(0);
            mutable_span->handle = row.text(1);
            row.reset();
        }
    }
    return selected;
}

void pack(json::object& packet, json::array& evidence, json::value& omitted,
          const std::vector<const Span*>& spans, size_t limit, auto make_item, bool grouped = false) {
    // CLI and MCP append a trailing newline, so the serialized packet must leave one byte.
    size_t bytes = json::serialize(packet).size() + 1;
    auto digits = [](size_t n) {
        size_t d = 1;
        while (n >= 10) { n /= 10; ++d; }
        return d;
    };
    size_t fitted = 0, remaining = spans.size(), skipped = 0;
    json::value rejected;
    omitted = remaining;
    for (auto* s : spans) {
        auto item = make_item(*s);
        size_t before = remaining;
        --remaining;
        size_t add = 0;
        if (!item.empty()) {
            add = json::serialize(item).size() + (evidence.empty() ? 0 : 1);
            evidence.emplace_back(std::move(item));
        }
        omitted = remaining;
        if (digits(remaining) < digits(before)) --bytes;
        bool exact = bytes + add + 64 > limit && bytes + add < limit + 64;
        if ((!exact && bytes + add <= limit) || (exact && json::serialize(packet).size() + 1 <= limit)) {
            bytes = exact ? json::serialize(packet).size() + 1 : bytes + add;
            fitted = evidence.size();
            continue;
        }
        if (evidence.size() > fitted) {
            rejected = evidence.back();
            evidence.resize(fitted);
        }
        ++skipped;
        omitted = skipped;
        bytes = exact ? json::serialize(packet).size() + 1 : bytes;
    }
    evidence.resize(fitted);
    omitted = skipped;
    if (grouped && !rejected.is_null()) {
        evidence.push_back(rejected);
        json::object trial = packet;
        trial.erase("omitted");
        if (json::serialize(trial).size() + 1 <= limit && skipped == 1) {
            fitted = evidence.size();
            skipped = 0;
        } else {
            evidence.resize(fitted);
        }
    }
    if (grouped && skipped == 0) packet.erase("omitted");
    if (json::serialize(packet).size() + 1 > limit) {
        auto bump = [&](size_t dropped) {
            if (!packet.contains("omitted")) packet["omitted"] = static_cast<int64_t>(dropped);
            else if (packet.at("omitted").is_object()) packet.at("omitted").as_object()["spans"] = dropped;
            else packet["omitted"] = static_cast<int64_t>(dropped);
        };
        size_t dropped = skipped;
        if (packet.contains("omitted") && packet.at("omitted").is_object())
            dropped = packet.at("omitted").as_object().at("spans").to_number<int64_t>();
        else if (packet.contains("omitted") && packet.at("omitted").is_number())
            dropped = packet.at("omitted").to_number<int64_t>();
        while (json::serialize(packet).size() + 1 > limit && !evidence.empty()) {
            evidence.resize(evidence.size() - 1);
            bump(++dropped);
        }
    }
    if ((!spans.empty() && evidence.empty()) || json::serialize(packet).size() + 1 > limit)
        throw Error("budget_too_small");
}

json::object compact_answer(const Inventory& inv, const Request& req, const Embeddings& model, bool grouped,
                            const std::vector<const Span*>& spans) {
    json::object packet{{"mode", model.reason.empty() ? "hybrid" : "lexical_only"}};
    if (!grouped || inv.excluded) packet["excluded"] = inv.excluded;
    if (!grouped || inv.partial) packet["partial_paths"] = inv.partial;
    packet["omitted"] = spans.size();
    auto key = grouped ? "rows" : "lines";
    packet[key] = json::array{};
    if (!model.reason.empty() && model.reason != "model_not_configured") packet["reason"] = model.reason;
    string_view path, previous;
    std::map<string_view, std::set<int>> sent;
    std::map<string_view, std::vector<string_view>> split;
    std::vector<string_view> lines;
    pack(packet, packet.at(key).as_array(), packet.at("omitted"), spans, req.budget, [&](const Span& s) {
        if (path != s.path) {
            auto file = inv.files.find(s.path);
            if (file == inv.files.end()) throw Error("storage_corrupt");
            path = file->first;
            auto cached = split.find(path);
            if (cached == split.end()) {
                std::vector<string_view> parsed;
                string_view rest = file->second;
                while (!rest.empty()) {
                    auto end = rest.find('\n');
                    auto line = rest.substr(0, end);
                    if (line.ends_with('\r')) line.remove_suffix(1);
                    parsed.push_back(line);
                    if (end == string_view::npos) break;
                    rest.remove_prefix(end + 1);
                }
                cached = split.emplace(path, std::move(parsed)).first;
            }
            lines = cached->second;
        }
        if (s.line < 1 || static_cast<size_t>(s.line) > lines.size() || lines[s.line - 1] != s.text)
            throw Error("storage_corrupt");
        int first = s.line - 1, last = first;
        for (int i = 0; i < req.around && first > 0 && lines[first - 1].size() <= max_line; ++i) --first;
        for (int i = 0; i < req.around && last + 1 < static_cast<int>(lines.size()) &&
                        lines[last + 1].size() <= max_line; ++i) ++last;
        if (grouped && req.around) {
            auto& covered = sent[path];
            while (first <= last && covered.contains(first)) ++first;
            while (last >= first && covered.contains(last)) --last;
            if (first > last) return json::array{};
            for (int i = first; i <= last; ++i) covered.insert(i);
        }
        string text(lines[first]);
        for (int i = first + 1; i <= last; ++i) {
            text += '\n';
            text += lines[i];
        }
        if (grouped && previous == path) return json::array{first + 1, text};
        previous = path;
        return json::array{s.path, first + 1, text};
    }, grouped);
    // Expanded windows can crowd later matches out of a 4 KiB compact budget.
    // If any match was omitted, retry with the matching lines alone so the citation survives.
    if (req.around && packet.contains("omitted") && packet.at("omitted").to_number<int64_t>() > 0) {
        Request bare = req;
        bare.around = 0;
        auto fallback = compact_answer(inv, bare, model, grouped, spans);
        if (fallback.at(grouped ? "rows" : "lines").as_array().size() >
            packet.at(grouped ? "rows" : "lines").as_array().size())
            return fallback;
    }
    return packet;
}

json::object answer(Database& db, const Project& project, const Request& req, const Inventory& inv,
                    Embeddings& model, const json::object& args) {
    auto query = req.task.empty() ? std::vector<float>{} : model.encode(req.task, true);
    // Compact queries already deferred span loads. Keep the same rule so contrast,
    // change reports and other non-compact views still see the full span table.
    const bool defer_spans = project.compact && query.empty() && req.handles.empty();
    auto index = refresh(db, inv, model, req.match, req.prefix, defer_spans);
    json::object packet{
        {"schema_version", 1}, {"snapshot", inv.snapshot},
        {"mode", model.reason.empty() ? "hybrid" : "lexical_only"},
        {"coverage", json::object{{"complete", !inv.partial}, {"partial_paths", inv.partial}}}
    };
    if (!model.reason.empty()) {
        packet["reason"] = model.reason;
        packet["remediation"] = "Use a llama.cpp-enabled build and --model with a local Qwen3 Embedding GGUF.";
    } else {
        packet["vector_key"] = model.key;
    }
    if (!req.budget) {
#ifdef BRANCHLORE_LLAMA
        packet["llama_cpp"] = true;
        packet["requested_gpu_layers"] = BRANCHLORE_GPU_LAYERS;
#else
        packet["llama_cpp"] = false;
#endif
        packet["project"] = index.project;
        packet["generation"] = index.generation;
        packet["source"] = inv.git ? "git" : "files";
        packet["indexed"] = inv.files.size();
        packet["changed_files"] = index.changed;
        packet["excluded"] = inv.excluded;
        packet["spans"] = index.spans.size();
        int withheld = 0;
        {
            Statement rows(db, "SELECT status,lineage,fingerprints,proposal FROM decisions "
                               "WHERE status IN ('approved','needs_review')");
            while (rows.row()) {
                auto hashes = object_from(rows.text(2));
                auto proposal = object_from(rows.text(3));
                if (rows.text(0) == "needs_review" ||
                    decision_staleness(inv, rows.text(1), hashes, proposal).stale())
                    ++withheld;
            }
        }
        packet["withheld_decisions"] = withheld;
        return packet;
    }
    json::array errors;
    auto spans = select(index, req, inv, defer_spans ? &db : nullptr, query, errors, project.retrieval,
                        project.grouped);
    if (project.compact) {
        if (!req.focus.empty()) {
            auto hit = std::ranges::find_if(spans, [&](const Span* s) {
                return s->path + ":" + std::to_string(s->line) == req.focus;
            });
            if (hit == spans.end()) throw Error("invalid_focus");
            spans = {*hit};
        }
        return compact_answer(inv, req, model, project.grouped, spans);
    }
    if (!errors.empty()) packet["errors"] = std::move(errors);
    packet["decisions"] = json::array{};
    packet["checks"] = json::array{};
    packet["unknowns"] = json::array{};
    if (!req.task.empty()) {
        if (args.contains("phase")) packet["phase"] = args.at("phase");
        if (args.contains("proposed_changes")) {
            packet["hypothetical"] = true;
            packet["proposed_changes"] = args.at("proposed_changes");
        }
        for (const auto& path : req.anchors) {
            auto it = std::ranges::find(index.spans,path,&Span::path);
            if (it != index.spans.end() && std::ranges::find(spans,&*it) == spans.end())
                spans.push_back(&*it);
        }
#ifdef BRANCHLORE_STRUCTURE
        if (req.view != "find_code" || project.graph || project.retrieval.starts_with("graph") ||
            project.task_map || project.impact_hops > 1)
            packet["structure"] = structure(inv,index,req.view,req.task,req.anchors,spans,
                                            load_bindings(db,inv,index.project), &db,req.to,
                                            project.impact_hops, project.task_map);
#endif
        if (req.view == "symbol_history") {
            packet["history"] = history(db,inv,spans);
            if (inv.git) packet["git_history"] = git_history(project.root,inv,spans);
            packet.at("unknowns").as_array().push_back("File history does not establish symbol identity across edits.");
        }
        lessons(db,inv,project,req.task,args,spans,index,packet);
        checks(db,inv,packet,project.traces,spans,index);
        if (project.changes) packet["changes"] = change_report(db,inv,project,index);
        if (project.architecture) {
#ifdef BRANCHLORE_STRUCTURE
            packet["architecture"] = architecture_report(inv,index,load_bindings(db,inv,index.project),
                                                         &db, snapshot_changes(db,inv));
            // Leave room for the surrounding packet and at least a little evidence.
            if (req.budget > 1024)
                trim_architecture(packet.at("architecture").as_object(), req.budget > 2048 ? req.budget - 2048 : req.budget / 2);
#else
            packet["architecture"] = json::object{{"gaps", json::array{"structure_unavailable"}}};
#endif
        }
        if (project.retrieval == "graph") spans.clear();
        if (project.delta) packet["receipt"] = string(32,'0');
    }
    if (inv.excluded) {
        packet.at("coverage").as_object()["excluded"] = inv.excluded;
        packet.at("unknowns").as_array().push_back("Coverage does not include excluded files or directories.");
    }
    if (inv.partial) packet["unknowns"].as_array().push_back("Incomplete inventory or line coverage.");
    packet["omitted"] = json::object{{"spans", spans.size()}};
    packet["cost"] = json::object{{"unit", "bytes"}, {"limit", req.budget}};
    packet["evidence"] = json::array{};
    auto& evidence = packet.at("evidence").as_array();
    auto& omitted = packet.at("omitted").as_object().at("spans");
    pack(packet, evidence, omitted, spans, req.budget, [&](const Span& s) {
        return json::object{
            {"id", "e" + std::to_string(evidence.size() + 1)}, {"kind", "source"},
            {"path", s.path}, {"start", s.line}, {"end", s.line},
            {"text", s.text}, {"handle", s.handle}
        };
    });
    std::map<string,std::map<int,string_view>> anchors;
    for (size_t i = 0; i < evidence.size(); ++i) {
        const auto& span = *spans[i];
        if (!inv.files.contains(span.path) || span.line < 1) throw Error("storage_corrupt");
        anchors[span.path][span.line] = span.text;
    }
    for (const auto& [path, expected] : anchors) {
        std::istringstream lines(inv.files.at(path));
        string line;
        int current = 0;
        for (const auto& [position,text] : expected) {
            while (current < position) {
                if (!std::getline(lines,line)) throw Error("storage_corrupt");
                ++current;
            }
            if (line.ends_with('\r')) line.pop_back();
            if (line != text) throw Error("storage_corrupt");
        }
    }
    if (req.explore) {
        packet["explore"] = explore_plan(req.task, packet);
#ifdef BRANCHLORE_STRUCTURE
        std::vector<const Span*> explained;
        packet.at("explore").as_object()["explanation"] = structure(
            inv, index, "explain", req.task, {}, explained, load_bindings(db, inv, index.project), &db);
#endif
    }
    if (project.delta && !req.task.empty()) return continuation(db,project,args,std::move(packet));
    return packet;
}
}

json::object run(const Project& project, string_view op, const json::object& args) {
    using clock = std::chrono::steady_clock;
    const bool profile = std::getenv("BRANCHLORE_PROFILE") != nullptr;
    auto t0 = clock::now();
    Database db(project.database);
    auto t_db = clock::now();
    // Turning the cache off only adds reads, so it needs no protection.
    const char* setting = std::getenv("BRANCHLORE_STAT_CACHE");
    std::optional<StatCache> cache;
    if (!setting || string_view(setting) != "off") {
        // Rebuild must not trust the state it is replacing.
        if (op == "rebuild") cache.emplace().replace = true;
        else cache = load_stat_cache(db);
    }
    auto inv = scan(project.root, cache ? &*cache : nullptr);
    auto t_scan = clock::now();
    auto publish = [&](json::object packet) {
        auto t_answer = clock::now();
        auto verified = verify_snapshot(project.root, inv);
        StatWrites writes;
        if (cache && op != "purge") writes = save_stat_cache(db, inv, *cache);
        db.exec("COMMIT");
        if (profile) {
            auto ms = [](clock::time_point a, clock::time_point b) {
                return std::chrono::duration<double, std::milli>(b - a).count();
            };
            auto t_end = clock::now();
            std::fprintf(stderr,
                         "profile sqlite_ms=%.3f scan_ms=%.3f answer_ms=%.3f verify_ms=%.3f total_ms=%.3f\n",
                         ms(t0, t_db), ms(t_db, t_scan), ms(t_scan, t_answer), ms(t_answer, t_end), ms(t0, t_end));
            std::fprintf(stderr,
                         "profile_cache enabled=%d scan_hits=%zu scan_reads=%zu scan_racy=%zu verify_hits=%zu "
                         "verify_reads=%zu verify_racy=%zu rows_written=%zu rows_dropped=%zu\n",
                         cache ? 1 : 0, inv.counts.hits, inv.counts.reads, inv.counts.racy, verified.hits,
                         verified.reads, verified.racy, writes.stored, writes.dropped);
        }
        return packet;
    };
    if (op == "propose" || op == "review" || op == "inspect" || op == "revoke" ||
        op == "import" || op == "purge") return publish(operate(db,inv,op,args));
    auto req = validate(op, args, project);
    if (!req.prefix.empty()) {
        auto first = inv.files.lower_bound(req.prefix);
        if (first == inv.files.end() || !first->first.starts_with(req.prefix)) throw Error("invalid_scope");
    }
    if (args.contains("prior_receipt") && !project.delta) throw Error("invalid_arguments");
    for (const auto& path : req.anchors)
        if (!inv.files.contains(path)) throw Error("blocked_path");
    if (auto* hypothetical = args.if_contains("proposed_changes")) {
        if (!hypothetical->is_object() || hypothetical->as_object().size() != 2) throw Error("invalid_arguments");
        auto from = field(hypothetical->as_object(),"from"), to = field(hypothetical->as_object(),"to");
        check_path(from);
        check_path(to);
        if (!inv.files.contains(from) || inv.files.contains(to) ||
            std::ranges::find(inv.unavailable,to) != inv.unavailable.end()) throw Error("invalid_arguments");
        req.anchors.push_back(from);
    }
    if (op == "rebuild") {
        confirm({{"action","rebuild"},{"project",scalar(db,"SELECT project FROM meta")}});
        db.exec("UPDATE meta SET snapshot=''; DELETE FROM guard_results");
    }
    db.exec("SAVEPOINT inference");
    try {
        Embeddings& model = Embeddings::shared(
            project.retrieval == "hybrid" || project.retrieval == "dense" ? project.model : fs::path{});
        return publish(answer(db, project, req, inv, model,args));
    } catch (const ModelError& e) {
        db.exec("ROLLBACK TO inference");
        Embeddings fallback({});
        fallback.reason = e.what();
        return publish(answer(db, project, req, inv, fallback,args));
    }
}
}
