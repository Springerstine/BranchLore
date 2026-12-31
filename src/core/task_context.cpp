#include "core/task_context.hpp"
#include "core/call_graph.hpp"
#include "core/code_map.hpp"
#include "core/markdown.hpp"
#include "core/related.hpp"
#include "adapters/outline.hpp"
#include "adapters/sqlite.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <tuple>
#include <unordered_set>

namespace lore {
using json::array;
using json::object;

namespace {
constexpr size_t most_hits = 32;
constexpr size_t most_related = 64;
constexpr size_t most_source = task_context_source_cap;
constexpr int slice_lines = 12;

string folded(string_view text) { return lower(string(text)); }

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

bool ident_byte(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

bool whole_word(string_view text, string_view name) {
    if (name.empty()) return false;
    for (size_t at = 0; (at = text.find(name, at)) != string_view::npos; at += name.size()) {
        const bool left = at == 0 || !ident_byte(text[at - 1]);
        const bool right = at + name.size() == text.size() || !ident_byte(text[at + name.size()]);
        if (left && right) return true;
    }
    return false;
}

int term_hits(string_view hay, const std::vector<string>& words) {
    const auto text = folded(hay);
    int hits = 0;
    for (const auto& word : words)
        if (text.find(word) != string::npos) ++hits;
    return hits;
}

array line_ranges(const std::vector<int>& lines) {
    array ranges;
    if (lines.empty()) return ranges;
    int start = lines.front(), end = lines.front();
    for (size_t i = 1; i < lines.size(); ++i) {
        if (lines[i] == end + 1) {
            end = lines[i];
            continue;
        }
        ranges.push_back(array{start, end});
        start = end = lines[i];
    }
    ranges.push_back(array{start, end});
    return ranges;
}

void set_row_ranges(object& row, const std::vector<int>& lines) {
    const auto ranges = line_ranges(lines);
    if (ranges.empty()) return;
    row["start_line"] = ranges.front().as_array()[0];
    row["end_line"] = ranges.front().as_array()[1];
    if (ranges.size() > 1) row["ranges"] = ranges;
}

string_view line_of(string_view text, const std::vector<size_t>& starts, int first, int last) {
    if (first < 1 || last < first || static_cast<size_t>(first) > starts.size()) return {};
    const auto begin = starts[static_cast<size_t>(first) - 1];
    const int stop = std::min(last, first + slice_lines - 1);
    auto end = static_cast<size_t>(stop) < starts.size() ? starts[static_cast<size_t>(stop)] : text.size();
    auto part = text.substr(begin, end - begin);
    if (part.ends_with('\n')) part.remove_suffix(1);
    if (part.ends_with('\r')) part.remove_suffix(1);
    return part;
}

string handle_of(Database& db, string_view path, int line) {
    Statement row(db, "SELECT body,handle FROM spans WHERE path=? AND line=?");
    row.bind(1, path);
    row.bind(2, line);
    if (!row.row()) return {};
    auto handle = row.text(1);
    return handle.size() == 32 ? handle : string{};
}

bool worse(const RankedHit& a, const RankedHit& b) {
    return std::tuple(-a.score, a.path, a.start_line, a.name) < std::tuple(-b.score, b.path, b.start_line, b.name);
}

constexpr size_t most_kept = 256;

void keep_hit(std::vector<RankedHit>& hits, RankedHit hit) {
    hits.push_back(std::move(hit));
    if (hits.size() <= most_kept) return;
    auto worst = hits.begin();
    for (auto it = hits.begin(); it != hits.end(); ++it)
        if (worse(*worst, *it)) worst = it;
    hits.erase(worst);
}

void sort_hits(std::vector<RankedHit>& hits) {
    std::ranges::sort(hits, worse);
}

object hit_row(Database& db, const RankedHit& hit) {
    object row{{"path", hit.path}, {"start_line", hit.start_line}, {"end_line", hit.end_line},
               {"kind", hit.kind}, {"why", hit.why}, {"text", hit.text}};
    if (hit.markdown) row["heading"] = hit.name;
    else row["name"] = hit.name;
    if (auto handle = handle_of(db, hit.path, hit.start_line); !handle.empty()) row["handle"] = handle;
    return row;
}

void refresh_parsed(const Inventory& inv, std::vector<RankedHit>& hits) {
    std::map<string, std::pair<Outline, std::vector<size_t>>> parsed;
    for (auto& hit : hits) {
        if (hit.markdown) continue;
        auto found = inv.files.find(hit.path);
        if (found == inv.files.end()) continue;
        auto [entry, added] = parsed.try_emplace(hit.path);
        if (added) {
            entry->second.first = parsed_outline(hit.path, found->second);
            entry->second.second = line_starts(found->second);
        }
        for (const auto& item : entry->second.first.definitions) {
            if (item.name != hit.name) continue;
            hit.kind = string(item.kind);
            hit.start_line = item.first;
            hit.end_line = item.last;
            hit.text = string(line_of(found->second, entry->second.second, item.first, item.last));
            break;
        }
    }
}

string_view file_name(string_view path) {
    const auto slash = path.rfind('/');
    return slash == string_view::npos ? path : path.substr(slash + 1);
}

bool config_path(string_view path) {
    const auto name = file_name(path);
    return name == "CMakeLists.txt" || name == "package.json" || name == "pyproject.toml" || name == "Cargo.toml" ||
           name == "rust-toolchain.toml" || name == "mcp.json" || name == "go.mod" || name == "Makefile" ||
           name.ends_with(".conf");
}

bool install_script(string_view name) {
    if (name == "setup.sh" || name == "bootstrap.sh" || name == "setup.py") return true;
    return name.starts_with("install") && name.ends_with(".sh");
}

bool entry_path(string_view path) {
    const auto name = file_name(path);
    return name == "main.rs" || name == "main.cpp" || name == "main.c" || name == "main.py" || name == "index.ts" ||
           name == "index.js" || name == "__init__.py" || name == "lib.rs" || name == "run.sh" || name == "main.ts" ||
           install_script(name);
}

bool readme_path(string_view path) {
    const auto name = folded(file_name(path));
    return name == "readme.md" || name == "readme.markdown" || name == "readme";
}

struct Page {
    bool more = false;
    size_t files = 0, definitions = 0, sections = 0;
};

string query_tag(string_view query, bool full) {
    uint32_t hash = 2166136261u;
    for (unsigned char c : folded(query)) {
        hash ^= c;
        hash *= 16777619u;
    }
    hash ^= static_cast<unsigned char>(full ? 1 : 0);
    hash *= 16777619u;
    static constexpr char hex[] = "0123456789abcdef";
    string out(8, '0');
    for (int i = 7; i >= 0; --i) {
        out[static_cast<size_t>(i)] = hex[hash & 15];
        hash >>= 4;
    }
    return out;
}

size_t parse_offset(string_view text) {
    if (text.empty()) throw Error("invalid_arguments");
    size_t offset = 0;
    for (char c : text) {
        if (c < '0' || c > '9') throw Error("invalid_arguments");
        offset = offset * 10 + static_cast<size_t>(c - '0');
        if (offset > 100000) throw Error("invalid_arguments");
    }
    return offset;
}

bool hex8(string_view text) {
    if (text.size() != 8) return false;
    for (char c : text)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

Page parse_more(const object& args, string_view snapshot, string_view query, bool full) {
    Page page;
    auto* more = args.if_contains("more");
    if (!more) return page;
    if (!more->is_string()) throw Error("invalid_arguments");
    const auto text = string(more->as_string());
    const auto first = text.find(':');
    const auto second = first == string::npos ? string::npos : text.find(':', first + 1);
    if (snapshot.empty() || first != snapshot.size() || second != first + 9 || second + 1 >= text.size())
        throw Error("invalid_arguments");
    const auto prefix = string_view(text).substr(0, first);
    const auto tag = string_view(text).substr(first + 1, 8);
    if (!hex8(tag)) throw Error("invalid_arguments");
    for (char c : prefix)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) throw Error("invalid_arguments");
    if (prefix != snapshot) throw Error("stale_handle");
    if (tag != query_tag(query, full)) throw Error("invalid_arguments");
    const auto rest = string_view(text).substr(second + 1);
    const auto dot1 = rest.find('.');
    const auto dot2 = dot1 == string_view::npos ? string_view::npos : rest.find('.', dot1 + 1);
    if (dot1 == string_view::npos || dot2 == string_view::npos || rest.find('.', dot2 + 1) != string_view::npos)
        throw Error("invalid_arguments");
    page.more = true;
    page.files = parse_offset(rest.substr(0, dot1));
    page.definitions = parse_offset(rest.substr(dot1 + 1, dot2 - dot1 - 1));
    page.sections = parse_offset(rest.substr(dot2 + 1));
    return page;
}

string more_handle(string_view snapshot, string_view query, bool full, size_t files, size_t definitions, size_t sections) {
    return string(snapshot) + ":" + query_tag(query, full) + ":" + std::to_string(files) + "." +
           std::to_string(definitions) + "." + std::to_string(sections);
}

void add_unique(array& items, string_view value) {
    if (value.empty()) return;
    for (const auto& item : items)
        if (item.is_string() && item.as_string() == value) return;
    items.emplace_back(string(value));
}

bool crate_name(string_view text) {
    if (text.size() < 3 || text.size() > 64 || text.find('-') == string::npos || text[0] == '-' ||
        text.find('/') != string::npos || text.find('.') != string::npos)
        return false;
    for (unsigned char c : text)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    return true;
}

constexpr size_t most_omitted_names = 64;
constexpr size_t most_omitted_hashes = 64;

struct OmittedNames {
    std::set<string> stored;
    std::unordered_set<uint64_t> extra;
    std::unordered_set<uint64_t> overflow_hashes;
    bool approximate_ = false;
    void add(string_view name) {
        if (name.empty()) return;
        string key(name);
        if (stored.contains(key)) return;
        const auto hashed = std::hash<string>{}(key);
        if (extra.contains(hashed) || overflow_hashes.contains(hashed)) return;
        if (stored.size() < most_omitted_names) stored.emplace(std::move(key));
        else if (extra.size() < most_omitted_hashes) extra.insert(hashed);
        else {
            approximate_ = true;
            if (overflow_hashes.size() < most_omitted_hashes) overflow_hashes.insert(hashed);
        }
    }
    size_t size() const { return stored.size() + extra.size() + overflow_hashes.size(); }
    bool empty() const { return stored.empty() && extra.empty() && overflow_hashes.empty() && !approximate_; }
    bool approximate() const { return approximate_; }
};

constexpr size_t most_caller_keys = 64;

using CallerKey = std::tuple<string, int, string>;

uint64_t caller_key_hash(const CallerKey& key) {
    const auto& [path, line, symbol] = key;
    uint64_t hashed = std::hash<string>{}(path);
    hashed ^= std::hash<int>{}(line) + 0x9e3779b97f4a7c15ULL + (hashed << 6) + (hashed >> 2);
    hashed ^= std::hash<string>{}(symbol) + 0x9e3779b97f4a7c15ULL + (hashed << 6) + (hashed >> 2);
    return hashed;
}

struct CappedCallerKeys {
    std::set<CallerKey> stored;
    std::unordered_set<uint64_t> extra;
    std::unordered_set<uint64_t> overflow_hashes;
    std::set<CallerKey> extra_keys;
    std::set<CallerKey> overflow_keys;
    size_t distinct_ = 0;
    bool approximate_ = false;
    void add(const CallerKey& key) {
        if (stored.contains(key) || extra_keys.contains(key) || overflow_keys.contains(key)) return;
        const auto hashed = caller_key_hash(key);
        // A different caller can share a stored hash. Dropping it without a mark
        // would under-count, so the omitted total stays a lower bound.
        if (extra.contains(hashed) || overflow_hashes.contains(hashed)) {
            approximate_ = true;
            return;
        }
        if (stored.size() < most_caller_keys) {
            stored.emplace(key);
            ++distinct_;
        } else if (extra.size() < most_caller_keys) {
            extra.insert(hashed);
            extra_keys.insert(key);
            ++distinct_;
        } else {
            approximate_ = true;
            if (overflow_hashes.size() < most_caller_keys) {
                overflow_hashes.insert(hashed);
                overflow_keys.insert(key);
                ++distinct_;
            }
        }
    }
    bool contains_stored(const CallerKey& key) const { return stored.contains(key); }
    bool contains_hashed(const CallerKey& key) const {
        const auto hashed = caller_key_hash(key);
        return extra.contains(hashed) || overflow_hashes.contains(hashed);
    }
    size_t size() const { return distinct_; }
    bool empty() const { return distinct_ == 0 && !approximate_; }
    bool approximate() const { return approximate_; }
};

void note_module(array& modules, OmittedNames& omitted, string_view name) {
    for (const auto& item : modules)
        if (item.is_string() && item.as_string() == name) return;
    if (modules.size() >= 24) omitted.add(name);
    else add_unique(modules, name);
}

bool noise_module(string_view name) {
    return name.starts_with('/') || name.find("//") != string_view::npos;
}

void collect_modules(string_view text, array& modules, OmittedNames& omitted, const std::set<string>& dirs,
                     const std::set<string>& names) {
    string current;
    auto flush = [&] {
        while (current.size() > 1 && current.back() == '.' && current[current.size() - 2] == '/')
            current.pop_back();
        if (noise_module(current)) {
            current.clear();
            return;
        }
        const bool dir = current.ends_with('/') && current.find('.') == string::npos && current.size() >= 3;
        if (dir && dirs.contains(current)) note_module(modules, omitted, current);
        if (current.find('/') == string::npos) {
            current.clear();
            return;
        }
        string_view piece = current;
        while (!piece.empty()) {
            const auto slash = piece.find('/');
            const auto part = slash == string::npos ? piece : piece.substr(0, slash);
            if (crate_name(part) && (names.contains(string(part)) || dirs.contains(string(part) + "/")))
                note_module(modules, omitted, part);
            if (slash == string::npos) break;
            piece = piece.substr(slash + 1);
        }
        current.clear();
    };
    for (char c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
            c == '.' || c == '/')
            current.push_back(c);
        else flush();
    }
    flush();
}

bool skip_auto_path(string_view path) {
    return path.starts_with("tests/") || path.starts_with("test/") || path.starts_with("eval/") ||
           path.starts_with("benchmark/") || path.starts_with("fuzzer/") || path.starts_with("profiler/");
}

bool named_source(string_view path, const std::vector<string>& terms) {
    if (!path.starts_with("src/") && !path.starts_with("app/") && !path.starts_with("kernel/")) return false;
    const auto name = folded(file_name(path));
    for (const auto& term : terms) {
        if (term.size() < 6) continue;
        if (term == "source" || term == "architecture" || term == "package" || term == "install") continue;
        if (name.find(term) != string::npos) return true;
    }
    return false;
}

int line_need(string_view line, const std::vector<string>& terms, const std::vector<string>& named = {}) {
    const auto text = folded(line);
    int score = 0;
    for (const auto& word : terms) {
        if (text.find(word) == string::npos) continue;
        score += static_cast<int>(word.size());
        if (std::ranges::find(named, word) != named.end()) score += 40;
    }
    return score;
}

string excerpt(string_view text, size_t limit, const std::vector<string>& terms = {}) {
    if (text.size() <= limit) return string(text);
    string out;
    auto append = [&](string_view part) {
        if (part.empty() || out.size() >= limit) return;
        if (!out.empty()) out.push_back('\n');
        if (out.size() + part.size() > limit) part = part.substr(0, limit - out.size());
        out.append(part);
    };
    auto start = text.substr(0, std::min(limit / 2, text.size()));
    if (auto nl = start.rfind('\n'); nl != string_view::npos && nl > limit / 4) start = start.substr(0, nl);
    append(start);
    if (!terms.empty()) {
        size_t pos = 0;
        int added = 0;
        while (pos < text.size() && out.size() < limit && added < 4) {
            auto end = text.find('\n', pos);
            auto line = text.substr(pos, end == string_view::npos ? text.size() - pos : end - pos);
            if (term_hits(line, terms) && out.find(line) == string::npos) {
                append(line);
                ++added;
                size_t follow = end == string_view::npos ? text.size() : end + 1;
                for (int n = 0; n < 8 && follow < text.size() && out.size() < limit; ++n) {
                    auto next = text.find('\n', follow);
                    auto extra = text.substr(follow, next == string_view::npos ? text.size() - follow : next - follow);
                    append(extra);
                    if (next == string_view::npos) break;
                    follow = next + 1;
                }
            }
            if (end == string_view::npos) break;
            pos = end + 1;
        }
    }
    return out;
}

string_view span_of(string_view text, const std::vector<size_t>& starts, int first, int last) {
    if (first < 1 || last < first || static_cast<size_t>(first) > starts.size()) return {};
    const auto begin = starts[static_cast<size_t>(first) - 1];
    auto end = static_cast<size_t>(last) < starts.size() ? starts[static_cast<size_t>(last)] : text.size();
    auto part = text.substr(begin, end - begin);
    if (part.ends_with('\n')) part.remove_suffix(1);
    if (part.ends_with('\r')) part.remove_suffix(1);
    return part;
}

std::vector<string> named_stems(string_view query) {
    std::vector<string> stems;
    string current;
    auto flush = [&] {
        if (current.empty()) return;
        const auto dot = current.rfind('.');
        if (dot != string::npos && dot > 0 && dot + 1 < current.size()) {
            auto stem = folded(string_view(current).substr(0, dot));
            if (std::ranges::find(stems, stem) == stems.end()) stems.push_back(std::move(stem));
        }
        current.clear();
    };
    for (char c : query) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.')
            current.push_back(c);
        else flush();
    }
    flush();
    return stems;
}

object file_row(string_view path, string_view text, string_view kind, const std::vector<string>& terms,
                const std::vector<string>& named, bool full) {
    const auto starts = line_starts(text);
    int first = 1;
    int last = std::min(slice_lines, static_cast<int>(starts.size()));
    if (full && kind == "config" && text.size() <= 2048) {
        last = static_cast<int>(starts.size());
        object row{{"path", string(path)}, {"kind", string(kind)}, {"start_line", first}, {"end_line", last},
                   {"why", string(kind)}, {"text", string(span_of(text, starts, first, last))}};
        return row;
    }
    if (kind == "config") {
        string picked;
        int number = 0, kept = 0, first_kept = 0, last_kept = 0;
        std::vector<int> kept_lines;
        bool follow = false;
        string_view rest = text;
        auto distinctive = [&](string_view line) {
            const auto folded_line = folded(line);
            int hits = 0;
            for (const auto& word : terms)
                if (word.size() >= 4 && std::ranges::find(named, word) == named.end() &&
                    folded_line.find(word) != string::npos)
                    ++hits;
            return hits;
        };
        auto dispatch = [&](string_view line) {
            const auto folded_line = folded(line);
            return folded_line.find("main") != string::npos || folded_line.find("bin") != string::npos ||
                   folded_line.find("handler") != string::npos || folded_line.find("cli") != string::npos ||
                   folded_line.find("script") != string::npos ||
                   folded_line.find("exports") != string::npos || folded_line.find("\"import\"") != string::npos ||
                   folded_line.find("\"require\"") != string::npos || folded_line.find("\"types\"") != string::npos;
        };
        auto requirement = [&](string_view line) {
            const auto folded_line = folded(line);
            return folded_line.find("requires-python") != string::npos ||
                   folded_line.find("python_requires") != string::npos ||
                   folded_line.find("rust-version") != string::npos ||
                   folded_line.find("engines") != string::npos;
        };
        while (!rest.empty() && kept < slice_lines) {
            ++number;
            auto end = rest.find('\n');
            auto line = rest.substr(0, end);
            const auto folded_line = folded(line);
            const bool useful = distinctive(line) || requirement(line) || folded_line.find("name") != string::npos ||
                                folded_line.find("members") != string::npos ||
                                folded_line.find("add_executable") != string::npos ||
                                folded_line.find("add_library") != string::npos ||
                                folded_line.find("build-backend") != string::npos ||
                                folded_line.find("scripts") != string::npos ||
                                folded_line.find("\"bin\"") != string::npos ||
                                folded_line.find("\"main\"") != string::npos ||
                                folded_line.find("exports") != string::npos ||
                                folded_line.find("\"import\"") != string::npos ||
                                folded_line.find("\"require\"") != string::npos ||
                                folded_line.find("\"types\"") != string::npos ||
                                (follow && dispatch(line));
            if (folded_line.find("add_executable") != string::npos || folded_line.find("add_library") != string::npos ||
                folded_line.find("scripts") != string::npos || folded_line.find("\"bin\"") != string::npos ||
                folded_line.find("\"main\"") != string::npos || folded_line.find("exports") != string::npos)
                follow = true;
            if (follow && (line.find(')') != string_view::npos || line.find(']') != string_view::npos ||
                           line.find('}') != string_view::npos))
                follow = false;
            if (useful) {
                if (!picked.empty()) picked.push_back('\n');
                picked.append(line);
                if (!first_kept) first_kept = number;
                last_kept = number;
                kept_lines.push_back(number);
                ++kept;
            }
            if (end == string_view::npos) break;
            rest.remove_prefix(end + 1);
        }
        if (kept >= slice_lines) {
            string_view again = text;
            int scan = 0;
            while (!again.empty()) {
                ++scan;
                auto stop = again.find('\n');
                auto line = again.substr(0, stop);
                if (requirement(line) && picked.find(line) == string::npos) {
                    const auto cut = picked.rfind('\n');
                    if (cut != string::npos) picked.resize(cut);
                    if (!picked.empty()) picked.push_back('\n');
                    picked.append(line);
                    last_kept = scan;
                    if (!kept_lines.empty()) kept_lines.back() = scan;
                    break;
                }
                if (stop == string_view::npos) break;
                again.remove_prefix(stop + 1);
            }
        }
        if (!picked.empty()) {
            object row{{"path", string(path)}, {"kind", string(kind)}, {"start_line", first_kept}, {"end_line", last_kept},
                       {"why", string(kind)}, {"text", picked}};
            set_row_ranges(row, kept_lines);
            return row;
        }
    }
    if (kind != "config") {
        int number = 0, best = 0, best_line = 0, fallback = 0;
        string_view rest = text;
        while (!rest.empty()) {
            ++number;
            auto end = rest.find('\n');
            auto line = rest.substr(0, end);
            const auto folded_line = folded(line);
            int need = line_need(line, terms, named);
            const bool handler = folded_line.find("fn main") != string::npos || folded_line.find("int main") != string::npos ||
                                 folded_line.find("fn _start") != string::npos || folded_line.find("__all__") != string::npos ||
                                 folded_line.find("handler(") != string::npos;
            const bool dispatch = kind == "entry" && (folded_line.find("strcmp") != string::npos ||
                                                      folded_line.find("strncmp") != string::npos ||
                                                      folded_line.find("op->name") != string::npos ||
                                                      (folded_line.find("==") != string::npos &&
                                                       (folded_line.find('"') != string::npos ||
                                                        folded_line.find('\'') != string::npos) &&
                                                       (folded_line.find("argv") != string::npos ||
                                                        folded_line.find("name") != string::npos ||
                                                        folded_line.find("command") != string::npos)));
            if (kind == "entry" && handler) need += 100;
            if (kind == "entry" && dispatch) need += 80;
            if (need > best) {
                best = need;
                best_line = number;
            }
            if (!fallback && handler) fallback = number;
            if (dispatch && !best_line) best_line = number;
            if (end == string_view::npos) break;
            rest.remove_prefix(end + 1);
        }
        int dispatch_line = 0;
        if (kind == "entry") {
            int scan = 0;
            string_view again = text;
            while (!again.empty()) {
                ++scan;
                auto stop = again.find('\n');
                auto line = again.substr(0, stop);
                const auto folded_line = folded(line);
                const bool command = folded_line.find("strcmp") != string::npos ||
                                     folded_line.find("strncmp") != string::npos ||
                                     folded_line.find("op->name") != string::npos ||
                                     (folded_line.find("==") != string::npos &&
                                      (folded_line.find('"') != string::npos || folded_line.find('\'') != string::npos) &&
                                      (folded_line.find("argv") != string::npos || folded_line.find("name") != string::npos ||
                                       folded_line.find("command") != string::npos));
                if (command) {
                    dispatch_line = scan;
                    break;
                }
                if (stop == string_view::npos) break;
                again.remove_prefix(stop + 1);
            }
        }
        const int focus = best_line ? best_line : fallback;
        if (focus) {
            first = std::max(1, focus - 1);
            last = std::min(first + slice_lines - 1, static_cast<int>(starts.size()));
        }
        if (dispatch_line && (dispatch_line < first || dispatch_line > last)) {
            const int d_first = std::max(1, dispatch_line - 1);
            const int d_last = std::min(d_first + slice_lines - 1, static_cast<int>(starts.size()));
            string body = string(line_of(text, starts, d_first, d_last));
            if (focus) {
                body.push_back('\n');
                body += string(line_of(text, starts, first, last));
            }
            object row{{"path", string(path)}, {"kind", string(kind)}, {"start_line", d_first},
                       {"end_line", d_last}, {"why", string(kind)}, {"text", std::move(body)}};
            std::vector<int> lines;
            auto add_window = [&](int from, int to) {
                for (int line = from; line <= to; ++line) lines.push_back(line);
            };
            add_window(d_first, d_last);
            if (focus) add_window(first, last);
            set_row_ranges(row, lines);
            return row;
        }
    }
    object row{{"path", string(path)}, {"kind", string(kind)}, {"start_line", first}, {"end_line", last},
               {"why", string(kind)}, {"text", string(line_of(text, starts, first, last))}};
    return row;
}

size_t overview_items(const object& packet) {
    size_t count = 0;
    if (packet.contains("architecture") && packet.at("architecture").is_object()) {
        const auto& architecture = packet.at("architecture").as_object();
        if (architecture.contains("subsystems") && architecture.at("subsystems").is_array())
            count += architecture.at("subsystems").as_array().size();
        if (architecture.contains("files") && architecture.at("files").is_array())
            count += architecture.at("files").as_array().size();
    }
    if (packet.contains("modules") && packet.at("modules").is_array())
        count += packet.at("modules").as_array().size();
    if (packet.contains("readme")) ++count;
    if (packet.contains("manifest")) ++count;
    return count;
}

void drop_tail(object& packet, string_view key, int64_t budget) {
    if (!packet.contains(key) || !packet.at(key).is_array()) return;
    auto& rows = packet.at(key).as_array();
    size_t dropped = 0;
    while (!rows.empty() && !fits(packet, budget)) {
        rows.pop_back();
        ++dropped;
    }
    if (!dropped) return;
    const auto note = string(key) + "_omitted";
    int64_t prior = 0;
    if (packet.contains(note)) {
        const auto& value = packet.at(note);
        prior = value.is_int64() ? value.as_int64() : static_cast<int64_t>(value.to_number<uint64_t>());
    }
    packet[note] = prior + static_cast<int64_t>(dropped);
    packet["complete"] = false;
}
}

object task_context(Database& db, const Inventory& inv, const object& args) {
    const string query(args.at("query").as_string());
    const int64_t budget = args.at("budget").as_object().at("bytes").as_int64();
    const bool full = args.contains("full") && args.at("full").is_bool() && args.at("full").as_bool();
    const bool planning = planning_query(query);
    const bool mixed = mixed_query(query);
    const bool entry = entrypoint_query(query);
    const auto terms = query_terms(query);
    const auto named = named_stems(query);
    std::map<string, string> safe_files;
    string continuation = inv.snapshot;
    if (entry && !inv.root.empty()) {
        safe_files = load_safe_config(inv.root);
        string bound = inv.snapshot;
        for (const auto& [path, text] : safe_files) {
            bound.push_back('\n');
            bound += path;
            bound.push_back('\0');
            bound += text;
        }
        continuation = digest(bound);
    }
    const auto page = parse_more(args, continuation, query, full);
    std::vector<RankedHit> code, docs;
    array files, modules, subsystems, arch_files;
    std::vector<string> arch_candidates;
    string readme_text, readme_file;
    size_t definition_total = 0, section_total = 0, file_total = 0, scanned = 0;
    OmittedNames modules_left, subsystems_left;
    bool skipped_for_cap = false;
    std::set<string> real_dirs, real_names;
    for (const auto& [path, _] : inv.files) {
        real_names.insert(string(file_name(path)));
        for (size_t slash = path.find('/'); slash != string_view::npos; slash = path.find('/', slash + 1)) {
            real_dirs.insert(string(path.substr(0, slash + 1)));
            real_names.insert(string(path.substr(0, slash)));
            const auto start = path.rfind('/', slash ? slash - 1 : 0);
            const auto begin = start == string_view::npos ? 0 : start + 1;
            if (slash > begin) real_names.insert(string(path.substr(begin, slash - begin)));
        }
    }
    for (const auto& [path, text] : inv.files) {
        if (text.size() > most_source - scanned) {
            skipped_for_cap = true;
            continue;
        }
        scanned += text.size();
        if (mixed || entry) {
            const auto slash = path.find('/');
            auto add_subsystem = [&](string_view name) {
                for (const auto& item : subsystems)
                    if (item.is_string() && item.as_string() == name) return;
                if (subsystems.size() >= 32) {
                    subsystems_left.add(name);
                    return;
                }
                subsystems.emplace_back(string(name));
            };
            add_subsystem(slash == string::npos ? string_view(".") : string_view(path).substr(0, slash));
            if (path.starts_with("src/")) {
                const auto second = path.find('/', 4);
                if (second != string::npos) add_subsystem(string_view(path).substr(0, second));
            }
            string_view piece = path;
            while (!piece.empty()) {
                const auto slash = piece.find('/');
                const auto part = slash == string_view::npos ? piece : piece.substr(0, slash);
                if (crate_name(part)) note_module(modules, modules_left, part);
                if (slash == string_view::npos) break;
                piece = piece.substr(slash + 1);
            }
            if (!skip_auto_path(path) &&
                (config_path(path) || entry_path(path) || (mixed && named_source(path, terms))))
                arch_candidates.push_back(path);
        }
        if (readme_path(path) && (readme_text.empty() || (path.find('/') == string::npos && readme_file.find('/') != string::npos))) {
            readme_file = path;
            readme_text = excerpt(text, mixed || entry ? 900 : 0, terms);
            collect_modules(text, modules, modules_left, real_dirs, real_names);
        }
        if ((config_path(path) || entry_path(path)) && (entry || mixed || term_hits(path, terms))) {
            collect_modules(text, modules, modules_left, real_dirs, real_names);
        }
        const auto starts = line_starts(text);
        if (markdown_path(path)) {
            const auto sections = markdown_sections(text);
            for (const auto& section : sections) {
                auto body = line_of(text, starts, section.start_line, section.end_line);
                if (mixed && readme_path(path) && section.start_line >= 1 &&
                    static_cast<size_t>(section.start_line) <= starts.size() && section.end_line > section.start_line) {
                    const int last = std::min(section.end_line, section.start_line + 31);
                    const auto begin = starts[static_cast<size_t>(section.start_line) - 1];
                    auto end = static_cast<size_t>(last) < starts.size() ? starts[static_cast<size_t>(last)] : text.size();
                    body = string_view(text).substr(begin, end - begin);
                }
                int score = score_section(query, section.heading, path, body, planning, terms);
                if (mixed && readme_path(path)) score += 80;
                if (score < 20) continue;
                ++section_total;
                if (entry) continue;
                string why = planning ? "planning_section" : "heading_match";
                if (folded(section.heading).find(folded(query)) != string::npos) why = "heading_match";
                if (mixed && readme_path(path)) why = "readme";
                RankedHit hit{path, section.heading, "document", why, {},
                              section.start_line, section.end_line, score, true};
                hit.text = string(body);
                keep_hit(docs, std::move(hit));
            }
            continue;
        }
        if (entry && !skip_auto_path(path) && (config_path(path) || entry_path(path))) {
            ++file_total;
            files.push_back(file_row(path, text, config_path(path) ? "config" : "entry", terms, named,
                                    full || safe_files.contains(path)));
        }
        if (source_language(path).empty()) continue;
        if ((mixed || entry) && skip_auto_path(path)) continue;
        const auto outline = lore::outline(path, text);
        for (const auto& item : outline.definitions) {
            const auto body = line_of(text, starts, item.first, item.last);
            int score = score_code(query, item.name, path, body, planning, terms);
            if (!score) continue;
            if (entry && (entry_path(path) || config_path(path))) score += 90;
            if (mixed && (readme_path(path) || term_hits(path, terms))) score += 20;
            if (mixed && !term_hits(item.name, terms) && !term_hits(path, terms)) score = std::max(20, score - 30);
            if (score < 20) continue;
            ++definition_total;
            if (entry) continue;
            string why = query == item.name ? "exact_name" : "name_match";
            if (why == "name_match" && folded(item.name).find(folded(query)) == string::npos &&
                term_hits(body, terms))
                why = "body_match";
            if (entry && entry_path(path)) why = "entry";
            RankedHit hit{path, string(item.name), string(item.kind), why, {},
                          item.first, item.last, score, false};
            hit.text = string(body);
            keep_hit(code, std::move(hit));
        }
    }
    if (entry && !inv.root.empty()) {
        for (const auto& [path, text] : safe_files) {
            if (inv.files.contains(path)) continue;
            bool seen = false;
            for (const auto& item : files)
                if (item.as_object().at("path").as_string() == path) seen = true;
            if (seen) continue;
            ++file_total;
            files.push_back(file_row(path, text, "config", terms, named, true));
        }
    }
    sort_hits(code);
    sort_hits(docs);
    if (page.definitions < code.size()) {
        std::vector<RankedHit> window(code.begin() + static_cast<std::ptrdiff_t>(page.definitions),
                                      code.begin() + static_cast<std::ptrdiff_t>(std::min(code.size(), page.definitions + 64)));
        refresh_parsed(inv, window);
        for (size_t i = 0; i < window.size(); ++i) code[page.definitions + i] = std::move(window[i]);
    }
    std::vector<string> entry_paths;
    for (const auto& item : files) {
        const auto path = string(item.as_object().at("path").as_string());
        if (entry_path(path)) entry_paths.push_back(path);
    }
    std::ranges::sort(files, [&](const json::value& a, const json::value& b) {
        const auto& left = a.as_object();
        const auto& right = b.as_object();
        const auto left_path = string(left.at("path").as_string());
        const auto right_path = string(right.at("path").as_string());
        auto file_score = [&](string_view path) {
            int score = term_hits(file_name(path), terms) * 30 + term_hits(path, terms) * 10 + (entry_path(path) ? 8 : 0);
            if (file_name(path) == "Cargo.toml" || file_name(path) == "CMakeLists.txt" || file_name(path) == "package.json" ||
                file_name(path) == "pyproject.toml")
                score += 80;
            if (entry) {
                for (const auto& other : entry_paths) {
                    const auto slash = other.rfind('/');
                    if (slash == string::npos) continue;
                    string_view dir = string_view(other).substr(0, slash);
                    while (!dir.empty()) {
                        if (path == string(dir) + "/Cargo.toml" || path == string(dir) + "/package.json" ||
                            path == string(dir) + "/pyproject.toml" || path == string(dir) + "/CMakeLists.txt")
                            score += 40;
                        const auto cut = dir.rfind('/');
                        if (cut == string_view::npos) break;
                        dir = dir.substr(0, cut);
                    }
                }
            }
            if (path.starts_with("spikes/")) score -= 40;
            static constexpr string_view generic[] = {"main", "entry", "point", "rust", "toolchain", "package",
                                                      "install", "json", "mcp", "cmakelists", "index"};
            int distinctive = 0;
            for (const auto& term : terms) {
                bool skip = false;
                for (auto word : generic)
                    if (term == word) skip = true;
                if (!skip && folded(path).find(term) != string::npos) ++distinctive;
            }
            score += distinctive * 40;
            return score;
        };
        const int left_score = file_score(left_path);
        const int right_score = file_score(right_path);
        if (left_score != right_score) return left_score > right_score;
        const bool left_config = left.at("kind").as_string() == "config";
        const bool right_config = right.at("kind").as_string() == "config";
        if (left_config != right_config) return left_config;
        return left_path < right_path;
    });
    if (entry) {
        constexpr size_t most_config = 4;
        const auto folded_query = folded(query);
        string top_entry;
        for (const auto& item : files) {
            if (!item.is_object()) continue;
            const auto path = string(item.as_object().at("path").as_string());
            if (entry_path(path)) {
                top_entry = path;
                break;
            }
        }
        auto required_config = [&](string_view path) {
            const auto name = folded(file_name(path));
            auto stem = name;
            if (const auto dot = stem.rfind('.'); dot != string::npos && dot > 0) stem.resize(dot);
            if (stem.size() >= 4 && folded_query.find(stem) != string::npos) return true;
            string word;
            auto hyphen_name = [&](string_view piece) {
                return piece.size() >= 4 && piece.find('-') != string_view::npos &&
                       folded(path).find(piece) != string::npos;
            };
            for (char c : folded_query) {
                if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') word.push_back(c);
                else {
                    if (hyphen_name(word)) return true;
                    word.clear();
                }
            }
            if (hyphen_name(word)) return true;
            if (top_entry.empty()) return false;
            const auto slash = path.rfind('/');
            const string_view dir = slash == string::npos ? string_view{} : string_view(path).substr(0, slash);
            if (dir.empty()) return false;
            return top_entry == dir || top_entry.starts_with(string(dir) + "/");
        };
        std::unordered_set<string> keep_config;
        size_t configs = 0;
        for (const auto& item : files) {
            if (!item.is_object()) continue;
            const auto& row = item.as_object();
            if (!row.contains("kind") || row.at("kind").as_string() != "config") continue;
            const auto path = string(row.at("path").as_string());
            if (!required_config(path)) continue;
            keep_config.insert(path);
            ++configs;
        }
        for (const auto& item : files) {
            if (!item.is_object()) continue;
            const auto& row = item.as_object();
            if (!row.contains("kind") || row.at("kind").as_string() != "config") continue;
            const auto path = string(row.at("path").as_string());
            if (keep_config.contains(path)) continue;
            if (configs >= most_config) continue;
            keep_config.insert(path);
            ++configs;
        }
        array kept;
        array deferred;
        for (auto& item : files) {
            if (item.is_object()) {
                const auto& row = item.as_object();
                if (row.contains("kind") && row.at("kind").as_string() == "config") {
                    const auto path = string(row.at("path").as_string());
                    if (!keep_config.contains(path)) {
                        deferred.push_back(std::move(item));
                        continue;
                    }
                }
            }
            kept.push_back(std::move(item));
        }
        for (auto& item : deferred) kept.push_back(std::move(item));
        files = std::move(kept);
    }
    std::ranges::sort(arch_candidates, [&](const string& left, const string& right) {
        auto arch_score = [&](string_view path) {
            int score = term_hits(file_name(path), terms) * 20 + term_hits(path, terms) * 8;
            if (config_path(path)) score += 30;
            if (entry_path(path)) score += 16;
            if (path.find('/') == string_view::npos) score += 8;
            return score;
        };
        const int left_score = arch_score(left);
        const int right_score = arch_score(right);
        if (left_score != right_score) return left_score > right_score;
        return left < right;
    });
    const size_t arch_total = arch_candidates.size();
    for (size_t i = 0; i < arch_candidates.size() && arch_files.size() < 8; ++i)
        arch_files.emplace_back(arch_candidates[i]);

    auto packet = begin_packet(inv, budget);
    const auto folded_query = folded(query);
    const bool orientation = mixed && !entry && (folded_query.find("architecture") != string::npos ||
                                                 folded_query.find("subsystem") != string::npos ||
                                                 folded_query.find("crates") != string::npos);
    packet["query_kind"] = planning ? "planning" : entry ? "entrypoint" : ident_query(query) ? "code" : orientation ? "orientation" : mixed ? "mixed" : "code";
    if (skipped_for_cap) {
        packet["gaps"] = array{"extraction_limit"};
        auto& coverage = packet.at("coverage").as_object();
        coverage["complete"] = false;
        coverage["note"] = "task_context stopped at the 64 MiB source cap and skipped later files.";
    }
    if (!fits(packet, budget)) throw Error("budget_too_small");

    size_t overview_cut = 0;
    auto attach_manifest = [&] {
        if (packet.contains("manifest") || page.more) return;
        for (string_view manifest : {"package.json", "pyproject.toml", "Cargo.toml"}) {
            auto found = inv.files.find(string(manifest));
            if (found == inv.files.end()) continue;
            string_view text = found->second;
            string_view rest = text;
            while (!rest.empty()) {
                auto end = rest.find('\n');
                auto line = rest.substr(0, end);
                const auto folded_line = folded(line);
                if (folded_line.find("\"name\"") != string::npos || folded_line.find("name") != string::npos) {
                    constexpr size_t most_manifest = 240;
                    object manifest_row{{"path", string(manifest)}, {"text", string(line.substr(0, most_manifest))}};
                    if (line.size() > most_manifest) manifest_row["truncated"] = true;
                    packet["manifest"] = std::move(manifest_row);
                    break;
                }
                if (end == string_view::npos) break;
                rest.remove_prefix(end + 1);
            }
            if (packet.contains("manifest")) break;
        }
    };
    auto drop_manifest = [&] {
        if (!packet.contains("manifest")) return;
        packet.erase("manifest");
        int64_t prior = 0;
        if (packet.contains("overview_omitted")) {
            const auto& value = packet.at("overview_omitted");
            prior = value.is_int64() ? value.as_int64() : static_cast<int64_t>(value.to_number<uint64_t>());
        }
        packet["overview_omitted"] = prior + 1;
        packet["complete"] = false;
    };
    auto attach_overview = [&] {
        if (!(mixed && !entry && !page.more)) return;
        object architecture{{"subsystems", subsystems}, {"files", arch_files}};
        packet["architecture"] = std::move(architecture);
        if (!modules.empty()) packet["modules"] = modules;
        if (!readme_text.empty()) {
            packet["readme"] = object{{"path", readme_file}, {"text", readme_text}};
        }
        attach_manifest();
        if (arch_total > arch_files.size()) {
            packet["architecture_files_omitted"] = static_cast<int64_t>(arch_total - arch_files.size());
            packet["complete"] = false;
        }
        if (!modules_left.empty()) {
            packet["modules_omitted"] = static_cast<int64_t>(modules_left.size());
            if (modules_left.approximate()) packet["modules_omitted_at_least"] = true;
            packet["complete"] = false;
        }
        if (!subsystems_left.empty()) {
            packet["subsystems_omitted"] = static_cast<int64_t>(subsystems_left.size());
            if (subsystems_left.approximate()) packet["subsystems_omitted_at_least"] = true;
            packet["complete"] = false;
        }
        while (!fits(packet, budget) && packet.contains("architecture")) {
            auto& files_kept = packet.at("architecture").as_object().at("files").as_array();
            if (!files_kept.empty()) {
                files_kept.pop_back();
                ++overview_cut;
            } else if (packet.contains("readme")) {
                packet.erase("readme");
                ++overview_cut;
            } else if (packet.contains("manifest")) {
                packet.erase("manifest");
                ++overview_cut;
            } else if (packet.contains("modules") && packet.at("modules").as_array().size() > 4) {
                packet.at("modules").as_array().pop_back();
                ++overview_cut;
            } else break;
        }
        if (overview_cut) {
            packet["overview_omitted"] = static_cast<int64_t>(overview_cut);
            packet["complete"] = false;
        }
        if (!fits(packet, budget)) {
            const size_t removed = overview_items(packet);
            packet.erase("architecture");
            packet.erase("modules");
            packet.erase("readme");
            packet.erase("manifest");
            packet["overview_omitted"] = static_cast<int64_t>(overview_cut + removed);
            packet["complete"] = false;
        }
    };

    array definitions, sections, callers, tests;
    for (const auto& hit : code) definitions.push_back(hit_row(db, hit));
    for (const auto& hit : docs) sections.push_back(hit_row(db, hit));
    // Rebuild the comment section on every page, including more. The first
    // page counts it in the offset, so a continuation that omits it skips a
    // real section and can drop more too early.
    if (ident_query(query) && !code.empty()) {
        auto found = inv.files.find(code[0].path);
        if (found != inv.files.end()) {
            const auto starts = line_starts(found->second);
            string docs_text;
            int first = 0, last = 0;
            for (int line = 1; line <= static_cast<int>(starts.size()) && line <= 24; ++line) {
                auto text = line_of(found->second, starts, line, line);
                while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
                if (text.empty()) {
                    if (first) break;
                    continue;
                }
                const bool comment = text.starts_with("//") || text.starts_with("/*") || text.starts_with("*") ||
                                     text.starts_with("\"\"\"") ||
                                     (text.starts_with("#") && !text.starts_with("#include"));
                if (!comment) break;
                if (!whole_word(text, code[0].name) && docs_text.empty()) continue;
                if (!first) first = line;
                last = line;
                if (!docs_text.empty()) docs_text.push_back('\n');
                docs_text += string(text);
            }
            if (first && whole_word(docs_text, code[0].name)) {
                object row{{"path", code[0].path}, {"start_line", first}, {"end_line", last},
                           {"kind", "comment"}, {"why", "module_doc"}, {"text", docs_text}};
                sections.insert(sections.begin(), std::move(row));
                ++section_total;
            }
        }
    }
    const size_t section_universe = sections.size();

    auto skip_n = [&](array& items, size_t offset) {
        if (offset > items.size()) throw Error("invalid_arguments");
        items.erase(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(offset));
    };
    skip_n(files, page.files);
    skip_n(definitions, page.definitions);
    skip_n(sections, page.sections);

    auto caller_key = [](const json::value& item) {
        const auto& row = item.as_object();
        const string path = row.contains("path") ? string(row.at("path").as_string()) : string{};
        const int line = row.contains("call_line") ? static_cast<int>(row.at("call_line").as_int64())
                         : row.contains("line") ? static_cast<int>(row.at("line").as_int64()) : 0;
        const string symbol = row.contains("symbol") ? string(row.at("symbol").as_string()) : string{};
        return std::tuple{path, line, symbol};
    };
    CappedCallerKeys caller_universe;
    size_t caller_total = 0, test_total = 0;
    if (!code.empty() && !page.more && !entry) {
        CodeMap map(inv, db, load_bindings(db, inv, scalar(db, "SELECT project FROM meta")));
        const auto places = map.find(code[0].name, code[0].path);
        if (!places.empty()) {
            std::set<std::pair<string_view, Place>> seen;
            for (const auto& reference : map.callers(places[0])) {
                const bool unclear = reference.targets.size() > 1;
                const auto place = reference.from;
                if (!seen.insert({string_view{}, place}).second) continue;
                ++caller_total;
                object item;
                if (auto* definition = place.file < 0 ? nullptr : map.definition(place)) {
                    item = describe(map.file(place), *definition);
                    item.erase("end_line");
                } else item["path"] = string(map.file(place).path);
                item["call_line"] = reference.line;
                item["certainty"] = reference.certain() ? "certain" : "inferred";
                item["why"] = string(reference.reason);
                if (unclear) item["candidates"] = reference.targets.size();
                caller_universe.add(caller_key(item));
                if (callers.size() >= most_related) continue;
                callers.push_back(std::move(item));
            }
        }
        tests = related_tests(inv, code[0].path, code[0].name, test_total);
        for (auto& item : tests) item.as_object()["certainty"] = "inferred";
        std::ranges::stable_sort(callers, [](const json::value& a, const json::value& b) {
            auto rank = [](const json::value& row) {
                const auto& item = row.as_object();
                if (item.contains("certainty") && item.at("certainty").as_string() == "certain") return 0;
                if (item.contains("why") && item.at("why").as_string() == "unknown_receiver") return 2;
                return 1;
            };
            return rank(a) < rank(b);
        });
    }

    const size_t remain_files = files.size();
    const size_t remain_defs = definitions.size();
    const size_t remain_secs = sections.size();
    if (entry) reserve(packet, "files", remain_files);
    reserve(packet, "definitions", remain_defs);
    reserve(packet, "sections", remain_secs);
    reserve(packet, "callers", caller_total);
    reserve(packet, "tests", test_total);
    if (!fits(packet, budget)) throw Error("budget_too_small");

    auto take = [&](string_view key, array items, size_t total, int64_t limit) {
        fill(packet, key, std::move(items), total, limit);
    };
    // Needed facts take the packet first: config and entry files, then README
    // sections, then definitions. Callers and tests stay after those lists.
    if (entry) take("files", files, remain_files, budget);
    attach_overview();
    if (mixed && !entry) take("sections", sections, remain_secs, budget);
    if (!entry) take("definitions", definitions, remain_defs, budget);
    auto slim_definition = [&](object row, bool paths_only) {
        if (paths_only) {
            object slim{{"path", row.at("path")}, {"start_line", row.at("start_line")}};
            if (row.contains("name")) slim["name"] = row.at("name");
            return slim;
        }
        if (row.contains("text") && row.at("text").is_string()) {
            string body = string(row.at("text").as_string());
            const auto cut = body.find('\n');
            if (cut != string::npos) body.resize(cut);
            row["text"] = body;
            row.erase("end_line");
        }
        return row;
    };
    auto shorten_definitions = [&](bool paths_only, bool refill) {
        if (entry || definitions.empty() || !packet.contains("definitions")) return;
        array rows;
        const auto& source = refill ? definitions : packet.at("definitions").as_array();
        for (const auto& item : source) rows.push_back(slim_definition(item.as_object(), paths_only));
        const size_t total = refill ? remain_defs : rows.size() + (packet.contains("definitions_omitted")
            ? static_cast<size_t>(packet.at("definitions_omitted").to_number<int64_t>()) : 0);
        packet["definitions"] = array{};
        packet["definitions_omitted"] = static_cast<int64_t>(total);
        fill(packet, "definitions", std::move(rows), total, budget);
        packet["complete"] = false;
    };
    bool expanded_definitions = false;
    auto fit_definitions = [&](bool restore = false) {
        if (entry || !packet.contains("definitions")) return;
        const bool omitted = packet.contains("definitions_omitted");
        if (fits(packet, budget) && !omitted) return;
        const bool refill = !expanded_definitions && omitted;
        shorten_definitions(false, refill);
        if (!fits(packet, budget) || packet.contains("definitions_omitted"))
            shorten_definitions(true, restore && packet.contains("definitions_omitted"));
        expanded_definitions = true;
    };
    auto shorten_for_more = [&] {
        if (entry || !packet.contains("definitions") || packet.at("definitions").as_array().empty()) return;
        bool bulky = false;
        for (const auto& item : packet.at("definitions").as_array()) {
            if (item.is_object() && item.as_object().contains("text")) bulky = true;
        }
        if (!bulky && !packet.contains("definitions_omitted")) return;
        shorten_definitions(false, false);
        if (!fits(packet, budget) || packet.contains("definitions_omitted")) shorten_definitions(true, false);
        expanded_definitions = true;
    };
    if (!entry && packet.contains("definitions_omitted")) fit_definitions();
    if (!mixed && !entry) take("sections", sections, remain_secs, budget);
    if (!entry) take("callers", callers, caller_total, budget);
    if (!entry) take("tests", tests, test_total, budget);
    array next;
    auto omitted_handles = [&](string_view key, const std::vector<RankedHit>& hits, size_t offset) {
        if (!packet.contains(key)) return;
        const auto kept = packet.at(key).as_array().size();
        for (size_t i = offset + kept; i < hits.size() && next.size() < 8; ++i)
            if (auto handle = handle_of(db, hits[i].path, hits[i].start_line); !handle.empty())
                next.emplace_back(handle);
    };
    omitted_handles("definitions", code, page.definitions);
    if (packet.contains("sections")) {
        const auto kept = packet.at("sections").as_array().size();
        for (size_t i = kept; i < sections.size() && next.size() < 8; ++i) {
            if (!sections[i].is_object()) continue;
            const auto& row = sections[i].as_object();
            if (!row.contains("path") || !row.contains("start_line")) continue;
            const int line = row.at("start_line").is_int64()
                                 ? static_cast<int>(row.at("start_line").as_int64())
                                 : static_cast<int>(row.at("start_line").to_number<uint64_t>());
            if (auto handle = handle_of(db, row.at("path").as_string(), line); !handle.empty())
                next.emplace_back(handle);
        }
    }
    if (!next.empty()) {
        packet["next"] = next;
        if (!fits(packet, budget)) packet.erase("next");
    }

    auto kept_count = [&](string_view key) {
        return packet.contains(key) && packet.at(key).is_array() ? packet.at(key).as_array().size() : 0;
    };
    auto fill_caller_text = [&](bool only_if_fits) {
        if (!packet.contains("callers") || !packet.at("callers").is_array()) return;
        for (auto& item : packet.at("callers").as_array()) {
            if (!item.is_object()) continue;
            auto& row = item.as_object();
            if (row.contains("text") || !row.contains("path")) continue;
            auto found = inv.files.find(string(row.at("path").as_string()));
            if (found == inv.files.end()) continue;
            const int line = row.contains("call_line") ? static_cast<int>(row.at("call_line").as_int64())
                             : row.contains("line") ? static_cast<int>(row.at("line").as_int64()) : 0;
            if (line < 1) continue;
            const auto starts = line_starts(found->second);
            auto call = line_of(found->second, starts, line, line);
            if (call.empty() || !whole_word(call, query)) continue;
            row["text"] = string(call);
            if (only_if_fits && !fits(packet, budget)) row.erase("text");
        }
    };
    auto drop_caller_text = [&] {
        if (fits(packet, budget) || !packet.contains("callers") || !packet.at("callers").is_array()) return;
        auto& rows = packet.at("callers").as_array();
        for (size_t n = rows.size(); n-- > 0 && !fits(packet, budget);) {
            if (!rows[n].is_object()) continue;
            rows[n].as_object().erase("text");
        }
    };
    CappedCallerKeys omitted_callers;
    auto refresh_more = [&] {
        const size_t next_files = page.files + kept_count("files");
        const size_t next_defs = page.definitions + kept_count("definitions");
        const size_t next_secs = page.sections + kept_count("sections");
        const bool remain = next_files < file_total || next_defs < code.size() || next_secs < section_universe;
        packet.erase("more");
        if (!remain) return;
        const bool progressed = kept_count("files") || kept_count("definitions") || kept_count("sections") ||
                                (!page.more && (packet.contains("architecture") || packet.contains("readme") ||
                                                packet.contains("modules")));
        if (!progressed) throw Error("budget_too_small");
        packet["more"] = more_handle(continuation, query, full, next_files, next_defs, next_secs);
        auto note_removed = [&](string_view key) {
            const auto note = string(key) + "_omitted";
            int64_t prior = 0;
            if (packet.contains(note)) {
                const auto& value = packet.at(note);
                prior = value.is_int64() ? value.as_int64() : static_cast<int64_t>(value.to_number<uint64_t>());
            }
            packet[note] = prior + 1;
            packet["complete"] = false;
        };
        auto drop_overview = [&] {
            if (!(packet.contains("architecture") || packet.contains("modules") || packet.contains("readme") ||
                  packet.contains("manifest")))
                return false;
            const size_t removed = overview_items(packet);
            packet.erase("architecture");
            packet.erase("modules");
            packet.erase("readme");
            packet.erase("manifest");
            int64_t prior = 0;
            if (packet.contains("overview_omitted")) {
                const auto& value = packet.at("overview_omitted");
                prior = value.is_int64() ? value.as_int64() : static_cast<int64_t>(value.to_number<uint64_t>());
            }
            packet["overview_omitted"] = prior + static_cast<int64_t>(removed);
            packet["complete"] = false;
            return true;
        };
        while (!fits(packet, budget)) {
            packet.erase("more");
            packet.erase("next");
            drop_caller_text();
            shorten_for_more();
            bool dropped = false;
            if (fits(packet, budget)) {
                const size_t trial_files = page.files + kept_count("files");
                const size_t trial_defs = page.definitions + kept_count("definitions");
                const size_t trial_secs = page.sections + kept_count("sections");
                const bool trial_remain = trial_files < file_total || trial_defs < code.size() || trial_secs < section_universe;
                if (!trial_remain) return;
                packet["more"] = more_handle(continuation, query, full, trial_files, trial_defs, trial_secs);
                if (fits(packet, budget)) return;
                packet.erase("more");
            }
            // Entry packets keep ranked files. Orientation packets keep the overview.
            const char* order[] = {"importers", "tests", "callers", "definitions", "sections", "files"};
            for (string_view key : order) {
                if (entry && key == "files") break;
                if (key == "definitions") fit_definitions();
                if (fits(packet, budget)) {
                    dropped = true;
                    break;
                }
                if (!packet.contains(key) || packet.at(key).as_array().empty()) continue;
                if (key == "callers") {
                    const auto dropped = caller_key(packet.at(key).as_array().back());
                    omitted_callers.add(dropped);
                    caller_universe.add(dropped);
                }
                packet.at(key).as_array().pop_back();
                note_removed(key);
                dropped = true;
                break;
            }
            if (!dropped && entry) dropped = drop_overview();
            if (!dropped && entry && packet.contains("files") && !packet.at("files").as_array().empty()) {
                packet.at("files").as_array().pop_back();
                note_removed("files");
                dropped = true;
            }
            if (!dropped && !fits(packet, budget) && !entry) dropped = drop_overview();
            if (fits(packet, budget)) {
                const size_t trial_files = page.files + kept_count("files");
                const size_t trial_defs = page.definitions + kept_count("definitions");
                const size_t trial_secs = page.sections + kept_count("sections");
                const bool trial_remain = trial_files < file_total || trial_defs < code.size() || trial_secs < section_universe;
                if (!trial_remain) return;
                packet["more"] = more_handle(continuation, query, full, trial_files, trial_defs, trial_secs);
                if (fits(packet, budget)) return;
                packet.erase("more");
                for (string_view key : order) {
                    if (!packet.contains(key) || packet.at(key).as_array().empty()) continue;
                    if (key == "callers") {
                        const auto gone = caller_key(packet.at(key).as_array().back());
                        omitted_callers.add(gone);
                        caller_universe.add(gone);
                    }
                    packet.at(key).as_array().pop_back();
                    note_removed(key);
                    dropped = true;
                    break;
                }
            }
            if (!dropped) {
                throw Error("budget_too_small");
            }
            const size_t again_files = page.files + kept_count("files");
            const size_t again_defs = page.definitions + kept_count("definitions");
            const size_t again_secs = page.sections + kept_count("sections");
            const bool still = again_files < file_total || again_defs < code.size() || again_secs < section_universe;
            if (!still) return;
            const bool again = kept_count("files") || kept_count("definitions") || kept_count("sections") ||
                               (!page.more && (packet.contains("architecture") || packet.contains("readme") ||
                                               packet.contains("modules")));
            if (!again) throw Error("budget_too_small");
            packet["more"] = more_handle(continuation, query, full, again_files, again_defs, again_secs);
        }
    };
    refresh_more();
    const bool any = kept_count("definitions") || kept_count("sections") || kept_count("files") ||
                     packet.contains("architecture") || packet.contains("modules") || packet.contains("readme");
    if (!any && (remain_defs || remain_secs || remain_files)) throw Error("budget_too_small");
    auto caller_keys = [&] {
        std::set<CallerKey> keys;
        if (packet.contains("callers"))
            for (const auto& item : packet.at("callers").as_array()) keys.insert(caller_key(item));
        return keys;
    };
    json::array loaded_graph_callers;
    const bool graph_context = !code.empty() && !page.more && !mixed && !entry;
    auto write_caller_omitted = [&] {
        const auto present = caller_keys();
        for (const auto& key : present) caller_universe.add(key);
        omitted_callers = {};
        size_t omitted = 0;
        size_t present_in_universe = 0;
        for (const auto& key : caller_universe.stored)
            if (!present.contains(key)) omitted_callers.add(key);
            else ++present_in_universe;
        omitted = omitted_callers.size();
        for (const auto& key : present) {
            if (caller_universe.contains_stored(key)) continue;
            if (caller_universe.contains_hashed(key)) ++present_in_universe;
        }
        if (caller_universe.size() > present_in_universe)
            omitted = caller_universe.size() - present_in_universe;
        const bool at_least = caller_universe.approximate() || omitted_callers.approximate();
        if (at_least) {
            size_t floor_universe = caller_total;
            if (graph_context) floor_universe = std::max(floor_universe, loaded_graph_callers.size());
            const size_t kept = kept_count("callers");
            if (floor_universe > kept) omitted = std::max(omitted, floor_universe - kept);
        }
        packet.erase("callers_omitted_at_least");
        if (!omitted && !at_least) packet.erase("callers_omitted");
        else {
            packet["callers_omitted"] = static_cast<int64_t>(omitted);
            if (at_least) packet["callers_omitted_at_least"] = true;
            packet["complete"] = false;
        }
    };
    auto drop_importers = [&] {
        if (!packet.contains("importers")) return;
        const size_t kept = packet.at("importers").as_array().size();
        packet.erase("importers");
        int64_t omitted = static_cast<int64_t>(kept);
        if (packet.contains("importers_omitted")) {
            const auto& value = packet.at("importers_omitted");
            omitted += value.is_int64() ? value.as_int64() : static_cast<int64_t>(value.to_number<uint64_t>());
        }
        if (omitted) {
            packet["importers_omitted"] = omitted;
            packet["complete"] = false;
        }
    };
    if (graph_context) {
        loaded_graph_callers = graph_callers(db, inv, code[0].name, code[0].path, 1);
        for (const auto& item : loaded_graph_callers) caller_universe.add(caller_key(item));
        attach_graph_context(packet, db, inv, code[0].name, code[0].path, budget, &loaded_graph_callers, full);
    }
    if (!packet.contains("callers")) packet["callers"] = json::array{};
    fill_caller_text(false);
    drop_caller_text();
    write_caller_omitted();
    if (!fits(packet, budget)) {
        drop_importers();
        drop_tail(packet, "tests", budget);
        drop_caller_text();
        drop_tail(packet, "callers", budget);
        fit_definitions(true);
        drop_tail(packet, "definitions", budget);
        drop_tail(packet, "sections", budget);
        drop_tail(packet, "files", budget);
    }
    if (!fits(packet, budget)) throw Error("budget_too_small");
    auto recount = [&](string_view key, size_t remain) {
        if (!packet.contains(key)) return;
        const size_t kept = kept_count(key);
        const auto note = string(key) + "_omitted";
        if (kept >= remain) packet.erase(note);
        else packet[note] = static_cast<int64_t>(remain - kept);
    };
    recount("files", remain_files);
    recount("definitions", std::max(remain_defs, definition_total > page.definitions ? definition_total - page.definitions : 0));
    recount("sections", std::max(remain_secs, section_total > page.sections ? section_total - page.sections : 0));
    write_caller_omitted();
    recount("tests", test_total);
    refresh_more();
    recount("files", remain_files);
    recount("definitions", std::max(remain_defs, definition_total > page.definitions ? definition_total - page.definitions : 0));
    recount("sections", std::max(remain_secs, section_total > page.sections ? section_total - page.sections : 0));
    write_caller_omitted();
    recount("tests", test_total);
    bool cut = packet.contains("more");
    std::vector<string> zero_omitted;
    for (const auto& [key, value] : packet) {
        if (!key.ends_with("_omitted")) continue;
        const auto count = value.is_int64() ? value.as_int64() : static_cast<int64_t>(value.to_number<uint64_t>());
        if (count > 0) cut = true;
        else if (key == "callers_omitted" && packet.contains("callers_omitted_at_least")) {
            // A zero exact count is still a lower bound once the caller cap is approximate.
        } else zero_omitted.push_back(key);
    }
    if (packet.contains("callers_omitted_at_least")) cut = true;
    for (const auto& key : zero_omitted) packet.erase(key);
    if (cut) packet["complete"] = false;
    else if (!skipped_for_cap) packet["complete"] = true;
    if (!fits(packet, budget)) {
        packet.erase("more");
        if (entry && (packet.contains("architecture") || packet.contains("modules") || packet.contains("readme") ||
                      packet.contains("manifest"))) {
            const size_t removed = overview_items(packet);
            packet.erase("architecture");
            packet.erase("modules");
            packet.erase("readme");
            packet.erase("manifest");
            int64_t prior = 0;
            if (packet.contains("overview_omitted")) {
                const auto& value = packet.at("overview_omitted");
                prior = value.is_int64() ? value.as_int64() : static_cast<int64_t>(value.to_number<uint64_t>());
            }
            packet["overview_omitted"] = prior + static_cast<int64_t>(removed);
        }
        drop_importers();
        drop_tail(packet, "tests", budget);
        drop_caller_text();
        drop_tail(packet, "callers", budget);
        shorten_for_more();
        fit_definitions(true);
        drop_tail(packet, "definitions", budget);
        drop_tail(packet, "sections", budget);
        drop_tail(packet, "files", budget);
        refresh_more();
        recount("files", remain_files);
        recount("definitions", std::max(remain_defs, definition_total > page.definitions ? definition_total - page.definitions : 0));
        recount("sections", std::max(remain_secs, section_total > page.sections ? section_total - page.sections : 0));
        write_caller_omitted();
        recount("tests", test_total);
        packet["complete"] = false;
        if (!fits(packet, budget)) throw Error("budget_too_small");
    }
    if (ident_query(query) && !code.empty() && !entry) {
        size_t importer_total = 0;
        string defining = code[0].path;
        if (packet.contains("definitions")) {
            for (const auto& item : packet.at("definitions").as_array()) {
                if (!item.is_object()) continue;
                const auto& row = item.as_object();
                if (row.contains("why") && row.at("why").as_string() == "exact_name" && row.contains("path")) {
                    defining = string(row.at("path").as_string());
                    break;
                }
            }
        }
        auto items = related_importers(inv, defining, importer_total);
        auto library_root = [](string_view path) {
            const auto slash = path.rfind('/');
            const auto name = slash == string_view::npos ? path : path.substr(slash + 1);
            return name == "lib.rs" || name == "mod.rs" || name == "__init__.py" || name == "index.ts" ||
                   name == "index.js";
        };
        string_view dir = defining;
        while (true) {
            const auto slash = dir.rfind('/');
            const string prefix = slash == string_view::npos ? string{} : string(dir.substr(0, slash + 1));
            for (const auto& [other, text] : inv.files) {
                if (!library_root(other)) continue;
                const auto other_slash = other.rfind('/');
                const string other_dir = other_slash == string::npos ? string{} : other.substr(0, other_slash + 1);
                if (other_dir != prefix) continue;
                if (text.find(query) == string::npos) continue;
                int line = 1;
                string_view rest = text;
                while (!rest.empty()) {
                    auto end = rest.find('\n');
                    if (rest.substr(0, end).find(query) != string_view::npos) break;
                    if (end == string_view::npos) break;
                    rest.remove_prefix(end + 1);
                    ++line;
                }
                bool seen = false;
                for (const auto& item : items)
                    if (item.as_object().at("path").as_string() == other) seen = true;
                if (!seen) items.push_back(object{{"path", other}, {"line", line}, {"certainty", "inferred"}});
                break;
            }
            if (slash == string_view::npos) break;
            dir = dir.substr(0, slash);
        }
        auto barrel = [](string_view path) {
            const auto slash = path.rfind('/');
            const auto name = slash == string_view::npos ? path : path.substr(slash + 1);
            return name == "index.ts" || name == "index.js" || name == "index.tsx" || name == "__init__.py" ||
                   name == "mod.rs" || name == "lib.rs";
        };
        std::ranges::stable_sort(items, [&](const json::value& a, const json::value& b) {
            const auto& left = a.as_object();
            const auto& right = b.as_object();
            const bool left_barrel = barrel(left.at("path").as_string());
            const bool right_barrel = barrel(right.at("path").as_string());
            if (left_barrel != right_barrel) return left_barrel;
            const bool left_certain = left.contains("certainty") && left.at("certainty").as_string() == "certain";
            const bool right_certain = right.contains("certainty") && right.at("certainty").as_string() == "certain";
            return left_certain && !right_certain;
        });
        array compact;
        constexpr size_t most_importers = 8;
        for (const auto& item : items) {
            if (compact.size() >= most_importers) break;
            const auto& row = item.as_object();
            compact.push_back(object{{"path", row.at("path")}, {"line", row.at("line")}});
        }
        const size_t available = std::max(importer_total, items.size());
        if (!compact.empty()) {
            array retry = compact;
            reserve(packet, "importers", available);
            fill(packet, "importers", std::move(compact), available, budget);
            if (!fits(packet, budget) || !packet.contains("importers") || packet.at("importers").as_array().empty()) {
                packet.erase("importers");
                packet.erase("importers_omitted");
                if (packet.contains("definitions")) {
                    for (auto& item : packet.at("definitions").as_array()) {
                        if (!item.is_object()) continue;
                        auto& row = item.as_object();
                        if (row.contains("why") && row.at("why").as_string() == "exact_name") continue;
                        row = slim_definition(std::move(row), true);
                    }
                }
                fit_definitions(true);
                shorten_for_more();
                reserve(packet, "importers", available);
                fill(packet, "importers", std::move(retry), available, budget);
                if (!fits(packet, budget) || !packet.contains("importers") || packet.at("importers").as_array().empty()) {
                    packet.erase("importers");
                    packet["importers_omitted"] = static_cast<int64_t>(available);
                }
            }
        } else if (available) {
            packet["importers_omitted"] = static_cast<int64_t>(available);
        }
        if (packet.contains("importers_omitted")) packet["complete"] = false;
        if (fits(packet, budget)) {
            attach_manifest();
            if (!fits(packet, budget)) drop_manifest();
        }
        if (!fits(packet, budget)) drop_importers();
        if (!fits(packet, budget)) drop_caller_text();
        if (!fits(packet, budget)) drop_tail(packet, "callers", budget);
        if (!fits(packet, budget)) fit_definitions(true);
        if (!fits(packet, budget)) throw Error("budget_too_small");
    }
    if (!full) {
        if (packet.contains("files")) {
            for (auto& item : packet.at("files").as_array()) {
                if (!item.is_object()) continue;
                auto& row = item.as_object();
                if (row.contains("why") && row.contains("kind") && row.at("why") == row.at("kind"))
                    row.erase("why");
                row.erase("kind");
            }
        }
        if (!fits(packet, budget)) throw Error("budget_too_small");
    }
    // Later fitting can free bytes. Restore caller text only when each row
    // still fits, so a tight budget keeps the caller rows.
    fill_caller_text(true);
    return packet;
}
}
