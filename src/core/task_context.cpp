#include "core/task_context.hpp"
#include "core/call_graph.hpp"
#include "core/code_map.hpp"
#include "core/markdown.hpp"
#include "core/related.hpp"
#include "adapters/outline.hpp"
#include "adapters/sqlite.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <tuple>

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

int term_hits(string_view hay, const std::vector<string>& words) {
    const auto text = folded(hay);
    int hits = 0;
    for (const auto& word : words)
        if (text.find(word) != string::npos) ++hits;
    return hits;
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

void keep_hit(std::vector<RankedHit>& hits, RankedHit hit) {
    if (hits.size() < most_hits) {
        hits.push_back(std::move(hit));
        return;
    }
    auto worst = std::max_element(hits.begin(), hits.end(), worse);
    if (worse(hit, *worst)) *worst = std::move(hit);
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

bool entry_path(string_view path) {
    const auto name = file_name(path);
    return name == "main.rs" || name == "main.cpp" || name == "main.c" || name == "main.py" || name == "index.ts" ||
           name == "index.js" || name == "__init__.py" || name == "lib.rs" || name == "run.sh" || name == "main.ts";
}

bool readme_path(string_view path) {
    const auto name = folded(file_name(path));
    return name == "readme.md" || name == "readme.markdown" || name == "readme";
}

size_t parse_more(const object& args, string_view snapshot) {
    auto* more = args.if_contains("more");
    if (!more) return 0;
    if (!more->is_string()) throw Error("invalid_arguments");
    const auto text = string(more->as_string());
    const auto colon = text.find(':');
    if (colon == string::npos || colon == 0 || colon + 1 >= text.size()) throw Error("invalid_arguments");
    const auto prefix = text.substr(0, colon);
    if (snapshot.size() < prefix.size() || snapshot.substr(0, prefix.size()) != prefix) throw Error("invalid_arguments");
    size_t offset = 0;
    for (size_t i = colon + 1; i < text.size(); ++i) {
        if (text[i] < '0' || text[i] > '9') throw Error("invalid_arguments");
        offset = offset * 10 + static_cast<size_t>(text[i] - '0');
        if (offset > 100000) throw Error("invalid_arguments");
    }
    return offset;
}

string more_handle(string_view snapshot, size_t offset) {
    const auto prefix = snapshot.substr(0, std::min<size_t>(8, snapshot.size()));
    return string(prefix) + ":" + std::to_string(offset);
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

void collect_modules(string_view text, array& modules) {
    string current;
    auto flush = [&] {
        const bool dir = current.ends_with('/') && current.find('.') == string::npos && current.size() >= 3;
        if (dir) add_unique(modules, current);
        if (current.find('/') == string::npos) {
            current.clear();
            return;
        }
        string_view piece = current;
        while (!piece.empty()) {
            const auto slash = piece.find('/');
            const auto part = slash == string_view::npos ? piece : piece.substr(0, slash);
            if (crate_name(part)) add_unique(modules, part);
            if (slash == string_view::npos) break;
            piece = piece.substr(slash + 1);
        }
        current.clear();
    };
    for (char c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
            c == '.' || c == '/')
            current.push_back(c);
        else flush();
        if (modules.size() >= 24) return;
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

int line_need(string_view line, const std::vector<string>& terms) {
    const auto text = folded(line);
    int score = 0;
    for (const auto& word : terms)
        if (text.find(word) != string::npos) score += static_cast<int>(word.size());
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

object file_row(string_view path, string_view text, string_view kind, const std::vector<string>& terms) {
    const auto starts = line_starts(text);
    int first = 1;
    int last = std::min(slice_lines, static_cast<int>(starts.size()));
    if (kind == "config" && (starts.size() <= 48 || text.size() <= 2048)) {
        last = static_cast<int>(starts.size());
        object row{{"path", string(path)}, {"kind", string(kind)}, {"start_line", first}, {"end_line", last},
                   {"why", string(kind)}, {"text", string(span_of(text, starts, first, last))}};
        return row;
    }
    if (kind == "config") {
        string picked;
        int number = 0, kept = 0, first_kept = 0, last_kept = 0;
        string_view rest = text;
        while (!rest.empty() && kept < slice_lines) {
            ++number;
            auto end = rest.find('\n');
            auto line = rest.substr(0, end);
            const auto folded_line = folded(line);
            const bool useful = term_hits(line, terms) || folded_line.find("add_executable") != string::npos ||
                                folded_line.find("name") != string::npos || folded_line.find("channel") != string::npos ||
                                folded_line.find("unbuild") != string::npos || folded_line.find("flit") != string::npos ||
                                folded_line.find("members") != string::npos || folded_line.find("serial") != string::npos;
            if (useful) {
                if (!picked.empty()) picked.push_back('\n');
                picked.append(line);
                if (!first_kept) first_kept = number;
                last_kept = number;
                ++kept;
            }
            if (end == string_view::npos) break;
            rest.remove_prefix(end + 1);
        }
        if (!picked.empty()) {
            object row{{"path", string(path)}, {"kind", string(kind)}, {"start_line", first_kept}, {"end_line", last_kept},
                       {"why", string(kind)}, {"text", picked}};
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
            int need = line_need(line, terms);
            const bool handler = folded_line.find("fn main") != string::npos || folded_line.find("int main") != string::npos ||
                                 folded_line.find("fn _start") != string::npos || folded_line.find("__all__") != string::npos ||
                                 folded_line.find("op->name == \"mcp\"") != string::npos ||
                                 folded_line.find("handler(") != string::npos;
            if (kind == "entry" && handler) need += 100;
            if (need > best) {
                best = need;
                best_line = number;
            }
            if (!fallback && handler) fallback = number;
            if (end == string_view::npos) break;
            rest.remove_prefix(end + 1);
        }
        const int focus = best_line ? best_line : fallback;
        if (focus) {
            first = std::max(1, focus - 1);
            last = std::min(first + slice_lines - 1, static_cast<int>(starts.size()));
        }
    }
    object row{{"path", string(path)}, {"kind", string(kind)}, {"start_line", first}, {"end_line", last},
               {"why", string(kind)}, {"text", string(line_of(text, starts, first, last))}};
    return row;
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
    const bool planning = planning_query(query);
    const bool mixed = mixed_query(query);
    const bool entry = entrypoint_query(query);
    const auto terms = query_terms(query);
    const size_t skip = parse_more(args, inv.snapshot);
    std::vector<RankedHit> code, docs;
    array files, modules, subsystems, arch_files;
    string readme_text, readme_file;
    size_t definition_total = 0, section_total = 0, file_total = 0, scanned = 0;
    bool skipped_for_cap = false;
    for (const auto& [path, text] : inv.files) {
        if (text.size() > most_source - scanned) {
            skipped_for_cap = true;
            continue;
        }
        scanned += text.size();
        if (mixed || entry) {
            const auto slash = path.find('/');
            add_unique(subsystems, slash == string::npos ? string_view(".") : string_view(path).substr(0, slash));
            if (path.starts_with("src/")) {
                const auto second = path.find('/', 4);
                if (second != string::npos) add_unique(subsystems, string_view(path).substr(0, second));
            }
            string_view piece = path;
            while (!piece.empty()) {
                const auto slash = piece.find('/');
                const auto part = slash == string_view::npos ? piece : piece.substr(0, slash);
                if (crate_name(part)) add_unique(modules, part);
                if (slash == string_view::npos) break;
                piece = piece.substr(slash + 1);
            }
            if (arch_files.size() < 8 && !skip_auto_path(path) &&
                (config_path(path) || entry_path(path) || (mixed && named_source(path, terms))))
                add_unique(arch_files, path);
        }
        if (readme_path(path) && readme_text.empty()) {
            readme_file = path;
            readme_text = excerpt(text, mixed || entry ? 900 : 0, terms);
            collect_modules(text, modules);
        }
        if ((config_path(path) || entry_path(path)) && (entry || mixed || term_hits(path, terms))) {
            collect_modules(text, modules);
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
                string why = planning ? "planning_section" : "heading_match";
                if (folded(section.heading).find(folded(query)) != string::npos) why = "heading_match";
                if (mixed && readme_path(path)) why = "readme";
                RankedHit hit{path, section.heading, "document", why, {},
                              section.start_line, section.end_line, score, true};
                if (docs.size() == most_hits) {
                    auto worst = std::max_element(docs.begin(), docs.end(), worse);
                    if (!worse(hit, *worst)) continue;
                }
                hit.text = string(body);
                keep_hit(docs, std::move(hit));
            }
            continue;
        }
        if (entry && !skip_auto_path(path) && (config_path(path) || entry_path(path))) {
            ++file_total;
            files.push_back(file_row(path, text, config_path(path) ? "config" : "entry", terms));
        }
        if (source_language(path).empty()) continue;
        if ((mixed || entry) && skip_auto_path(path)) continue;
        const auto outline = lore::outline(path, text);
        for (const auto& item : outline.definitions) {
            const auto body = line_of(text, starts, item.first, item.last);
            int score = score_code(query, item.name, path, body, planning, terms);
            if (entry && (entry_path(path) || config_path(path))) score += 90;
            if (mixed && (readme_path(path) || term_hits(path, terms))) score += 20;
            if (mixed && score < 40 && !term_hits(item.name, terms) && !term_hits(path, terms)) score -= 30;
            if (mixed && !term_hits(item.name, terms) && !term_hits(path, terms)) continue;
            if (score < 20) continue;
            ++definition_total;
            string why = query == item.name ? "exact_name" : "name_match";
            if (why == "name_match" && folded(item.name).find(folded(query)) == string::npos &&
                term_hits(body, terms))
                why = "body_match";
            if (entry && entry_path(path)) why = "entry";
            RankedHit hit{path, string(item.name), string(item.kind), why, {},
                          item.first, item.last, score, false};
            if (code.size() == most_hits) {
                auto worst = std::max_element(code.begin(), code.end(), worse);
                if (!worse(hit, *worst)) continue;
            }
            hit.text = string(body);
            keep_hit(code, std::move(hit));
        }
    }
    sort_hits(code);
    sort_hits(docs);
    refresh_parsed(inv, code);
    std::ranges::sort(files, [&](const json::value& a, const json::value& b) {
        const auto& left = a.as_object();
        const auto& right = b.as_object();
        const auto left_path = string(left.at("path").as_string());
        const auto right_path = string(right.at("path").as_string());
        auto file_score = [&](string_view path) {
            int score = term_hits(file_name(path), terms) * 30 + term_hits(path, terms) * 10 + (entry_path(path) ? 8 : 0);
            if (path == "Cargo.toml" || path == "app/Cargo.toml" || path == "CMakeLists.txt" || path == "package.json" ||
                path == "pyproject.toml")
                score += 80;
            if (path.starts_with("spikes/")) score -= 40;
            static constexpr string_view generic[] = {"main", "entry", "point", "rust", "toolchain", "package",
                                                      "install", "json", "mcp", "unbuild", "cmakelists", "index"};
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

    auto packet = begin_packet(inv, budget);
    const auto folded_query = folded(query);
    const bool orientation = mixed && !entry && (folded_query.find("architecture") != string::npos ||
                                                 folded_query.find("subsystem") != string::npos ||
                                                 folded_query.find("crates") != string::npos);
    packet["query_kind"] = planning ? "planning" : entry ? "entrypoint" : ident_query(query) ? "symbol" : orientation ? "orientation" : mixed ? "mixed" : "code";
    if (skipped_for_cap) {
        packet["gaps"] = array{"extraction_limit"};
        auto& coverage = packet.at("coverage").as_object();
        coverage["complete"] = false;
        coverage["note"] = "task_context stopped at the 64 MiB source cap and skipped later files.";
    }
    if (!fits(packet, budget)) throw Error("budget_too_small");

    auto attach_overview = [&] {
        if (!((mixed || entry) && skip == 0)) return;
        object architecture{{"subsystems", subsystems}, {"files", arch_files}};
        packet["architecture"] = std::move(architecture);
        if (!modules.empty()) packet["modules"] = modules;
        if (!readme_text.empty()) {
            packet["readme"] = object{{"path", readme_file}, {"text", readme_text}};
        }
        while (!fits(packet, budget) && packet.contains("architecture")) {
            auto& files_kept = packet.at("architecture").as_object().at("files").as_array();
            if (!files_kept.empty()) files_kept.pop_back();
            else if (packet.contains("readme")) packet.erase("readme");
            else if (packet.contains("modules") && packet.at("modules").as_array().size() > 4)
                packet.at("modules").as_array().pop_back();
            else break;
        }
        if (!fits(packet, budget)) {
            packet.erase("architecture");
            packet.erase("modules");
            packet.erase("readme");
        }
    };

    array definitions, sections, callers, tests;
    for (const auto& hit : code) definitions.push_back(hit_row(db, hit));
    for (const auto& hit : docs) sections.push_back(hit_row(db, hit));

    auto skip_front = [&](array& items, size_t& remaining) {
        const auto drop = std::min(remaining, items.size());
        items.erase(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(drop));
        remaining -= drop;
    };
    size_t remaining_skip = skip;
    skip_front(files, remaining_skip);
    skip_front(definitions, remaining_skip);
    skip_front(sections, remaining_skip);

    size_t caller_total = 0, test_total = 0;
    if (!code.empty() && skip == 0 && !mixed && !entry) {
        CodeMap map(inv, db, load_bindings(db, inv, scalar(db, "SELECT project FROM meta")));
        const auto places = map.find(code[0].name, code[0].path);
        if (!places.empty()) {
            std::set<std::pair<string_view, Place>> seen;
            for (const auto& reference : map.callers(places[0])) {
                const bool unclear = reference.targets.size() > 1;
                const auto place = reference.from;
                if (!seen.insert({string_view{}, place}).second) continue;
                ++caller_total;
                if (callers.size() >= most_related) continue;
                object item;
                if (auto* definition = place.file < 0 ? nullptr : map.definition(place)) {
                    item = describe(map.file(place), *definition);
                    item.erase("end_line");
                } else item["path"] = string(map.file(place).path);
                item["call_line"] = reference.line;
                item["certainty"] = reference.certain() ? "certain" : "inferred";
                item["why"] = string(reference.reason);
                if (unclear) item["candidates"] = reference.targets.size();
                callers.push_back(std::move(item));
            }
        }
        tests = related_tests(inv, code[0].path, code[0].name, test_total);
        for (auto& item : tests) item.as_object()["certainty"] = "inferred";
    }

    if (entry) reserve(packet, "files", file_total);
    reserve(packet, "definitions", definition_total);
    reserve(packet, "sections", section_total);
    reserve(packet, "callers", caller_total);
    reserve(packet, "tests", test_total);
    if (!fits(packet, budget)) throw Error("budget_too_small");

    auto take = [&](string_view key, array items, size_t total, int64_t limit) {
        fill(packet, key, std::move(items), total, limit);
    };
    // Needed facts take the packet first: config and entry files, then README
    // sections, then definitions. A first hit larger than a quarter of free
    // bytes still lands when the whole budget can hold it.
    if (entry) take("files", files, file_total, budget);
    attach_overview();
    if (mixed || entry) take("sections", sections, section_total, budget);
    take("definitions", definitions, definition_total, budget);
    if (!mixed && !entry) take("sections", sections, section_total, budget);
    take("callers", callers, caller_total, budget);
    take("tests", tests, test_total, budget);

    array next;
    auto omitted_handles = [&](string_view key, const std::vector<RankedHit>& hits) {
        if (!packet.contains(key)) return;
        const auto kept = packet.at(key).as_array().size();
        for (size_t i = kept; i < hits.size() && next.size() < 8; ++i)
            if (auto handle = handle_of(db, hits[i].path, hits[i].start_line); !handle.empty())
                next.emplace_back(handle);
    };
    omitted_handles("definitions", code);
    omitted_handles("sections", docs);
    if (!next.empty()) {
        packet["next"] = next;
        if (!fits(packet, budget)) packet.erase("next");
    }
    const size_t kept_files = packet.contains("files") ? packet.at("files").as_array().size() : 0;
    const size_t kept_defs = packet.at("definitions").as_array().size();
    const size_t kept_secs = packet.at("sections").as_array().size();
    const size_t shown = skip + kept_files + kept_defs + kept_secs;
    const size_t ranked = file_total + definition_total + section_total;
    if (shown < ranked) {
        packet["more"] = more_handle(inv.snapshot, shown);
        if (!fits(packet, budget)) packet.erase("more");
    }
    const bool any = kept_defs || kept_secs || kept_files || packet.contains("architecture") || packet.contains("modules") ||
                     packet.contains("readme");
    if (!any && (definition_total || section_total || file_total)) throw Error("budget_too_small");
    if (!code.empty() && skip == 0 && !mixed && !entry)
        attach_graph_context(packet, db, inv, code[0].name, code[0].path, budget);
    if (!packet.contains("callers")) packet["callers"] = json::array{};
    if (!fits(packet, budget)) {
        drop_tail(packet, "tests", budget);
        drop_tail(packet, "callers", budget);
        drop_tail(packet, "definitions", budget);
        drop_tail(packet, "sections", budget);
        drop_tail(packet, "files", budget);
        if (packet.contains("next") && !fits(packet, budget)) packet.erase("next");
        if (packet.contains("more") && !fits(packet, budget)) packet.erase("more");
    }
    if (!fits(packet, budget)) throw Error("budget_too_small");
    if (shown < ranked && !packet.contains("more") && fits(packet, budget)) {
        packet["more"] = more_handle(inv.snapshot, shown);
        if (!fits(packet, budget)) packet.erase("more");
    }
    bool cut = shown < ranked;
    for (const auto& [key, value] : packet)
        if (key.ends_with("_omitted")) cut = true;
    if (cut) packet["complete"] = false;
    if (!fits(packet, budget)) {
        packet.erase("more");
        packet.erase("next");
        drop_tail(packet, "tests", budget);
        drop_tail(packet, "callers", budget);
        drop_tail(packet, "definitions", budget);
        drop_tail(packet, "sections", budget);
        drop_tail(packet, "files", budget);
        if (cut) packet["complete"] = false;
        if (!fits(packet, budget)) throw Error("budget_too_small");
    }
    return packet;
}
}
