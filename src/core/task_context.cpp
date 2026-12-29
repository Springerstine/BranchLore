#include "core/task_context.hpp"
#include "core/call_graph.hpp"
#include "core/code_map.hpp"
#include "core/markdown.hpp"
#include "core/related.hpp"
#include "adapters/outline.hpp"
#include "adapters/sqlite.hpp"

#include <algorithm>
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
}

object task_context(Database& db, const Inventory& inv, const object& args) {
    const string query(args.at("query").as_string());
    const int64_t budget = args.at("budget").as_object().at("bytes").as_int64();
    const bool planning = planning_query(query);
    const auto terms = query_terms(query);
    std::vector<RankedHit> code, docs;
    size_t definition_total = 0, section_total = 0, scanned = 0;
    bool skipped_for_cap = false;
    for (const auto& [path, text] : inv.files) {
        if (text.size() > most_source - scanned) {
            skipped_for_cap = true;
            continue;
        }
        scanned += text.size();
        const auto starts = line_starts(text);
        if (markdown_path(path)) {
            const auto sections = markdown_sections(text);
            for (const auto& section : sections) {
                const auto body = line_of(text, starts, section.start_line, section.end_line);
                const int score = score_section(query, section.heading, path, body, planning, terms);
                if (score < 20) continue;
                ++section_total;
                string why = planning ? "planning_section" : "heading_match";
                if (folded(section.heading).find(folded(query)) != string::npos) why = "heading_match";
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
        if (source_language(path).empty()) continue;
        const auto outline = lore::outline(path, text);
        for (const auto& item : outline.definitions) {
            const auto body = line_of(text, starts, item.first, item.last);
            const int score = score_code(query, item.name, path, body, planning, terms);
            if (score < 20) continue;
            ++definition_total;
            string why = query == item.name ? "exact_name" : "name_match";
            if (why == "name_match" && folded(item.name).find(folded(query)) == string::npos &&
                term_hits(body, terms))
                why = "body_match";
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

    auto packet = begin_packet(inv, budget);
    packet["query_kind"] = planning ? "planning" : ident_query(query) ? "code" : "mixed";
    if (skipped_for_cap) {
        packet["gaps"] = array{"extraction_limit"};
        auto& coverage = packet.at("coverage").as_object();
        coverage["complete"] = false;
        coverage["note"] = "task_context stopped at the 64 MiB source cap and skipped later files.";
    }
    if (!fits(packet, budget)) throw Error("budget_too_small");

    array definitions, sections, callers, tests;
    for (const auto& hit : code) definitions.push_back(hit_row(db, hit));
    for (const auto& hit : docs) sections.push_back(hit_row(db, hit));

    size_t caller_total = 0, test_total = 0;
    if (!code.empty()) {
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

    reserve(packet, "definitions", definition_total);
    reserve(packet, "sections", section_total);
    reserve(packet, "callers", caller_total);
    reserve(packet, "tests", test_total);
    if (!fits(packet, budget)) throw Error("budget_too_small");

    auto take = [&](string_view key, array items, size_t total, int64_t limit) {
        fill(packet, key, std::move(items), total, limit);
    };
    // Definitions take the remaining packet first, so a first hit larger than a
    // quarter of free bytes still lands when the whole budget can hold it.
    take("definitions", definitions, definition_total, budget);
    take("sections", sections, section_total, budget);
    take("callers", callers, caller_total, budget);
    take("tests", tests, test_total, budget);

    array next;
    auto omitted_handles = [&](string_view key, const std::vector<RankedHit>& hits) {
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
    const bool any = !packet.at("definitions").as_array().empty() || !packet.at("sections").as_array().empty();
    if (!any && (definition_total || section_total)) throw Error("budget_too_small");
    if (!code.empty()) attach_graph_context(packet, db, inv, code[0].name, code[0].path, budget);
    else if (packet.contains("callers") && packet.at("callers").as_array().empty()) packet.erase("callers");
    if (!fits(packet, budget)) throw Error("budget_too_small");
    return packet;
}
}
