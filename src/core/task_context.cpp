#include "core/task_context.hpp"
#include "core/code_map.hpp"
#include "core/markdown.hpp"
#include "core/related.hpp"
#include "adapters/outline.hpp"
#include "adapters/sqlite.hpp"

#include <algorithm>
#include <set>
#include <tuple>

namespace lore {
using json::array;
using json::object;

namespace {
constexpr size_t most_hits = 32;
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

int term_hits(string_view hay, string_view query) {
    const auto text = folded(hay);
    int hits = 0;
    string current;
    auto flush = [&] {
        if (!current.empty()) {
            if (text.find(lower(current)) != string::npos) ++hits;
            current.clear();
        }
    };
    for (char c : query) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') current.push_back(c);
        else flush();
    }
    flush();
    return hits;
}

string_view line_of(string_view text, int first, int last) {
    const auto starts = line_starts(text);
    if (first < 1 || starts.empty()) return {};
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

void sort_hits(std::vector<RankedHit>& hits) {
    std::ranges::sort(hits, [](const RankedHit& a, const RankedHit& b) {
        return std::tuple(-a.score, a.path, a.start_line, a.name) < std::tuple(-b.score, b.path, b.start_line, b.name);
    });
}

object hit_row(Database& db, const RankedHit& hit) {
    object row{{"path", hit.path}, {"start_line", hit.start_line}, {"end_line", hit.end_line},
               {"kind", hit.kind}, {"why", hit.why}, {"text", hit.text}};
    if (hit.markdown) row["heading"] = hit.name;
    else row["name"] = hit.name;
    if (auto handle = handle_of(db, hit.path, hit.start_line); !handle.empty()) row["handle"] = handle;
    return row;
}
}

object task_context(Database& db, const Inventory& inv, const object& args) {
    const string query(args.at("query").as_string());
    const int64_t budget = args.at("budget").as_object().at("bytes").as_int64();
    const bool planning = planning_query(query);
    std::vector<RankedHit> code, docs;
    for (const auto& [path, text] : inv.files) {
        if (markdown_path(path)) {
            const auto sections = markdown_sections(text);
            for (const auto& section : sections) {
                const auto body = line_of(text, section.start_line, section.end_line);
                const int score = score_section(query, section.heading, path, body, planning);
                if (score < 20) continue;
                string why = planning ? "planning_section" : "heading_match";
                if (folded(section.heading).find(folded(query)) != string::npos) why = "heading_match";
                docs.push_back({path, section.heading, "document", why, string(body),
                                section.start_line, section.end_line, score, true});
            }
            continue;
        }
        if (source_language(path).empty()) continue;
        const auto outline = parsed_outline(path, text);
        for (const auto& item : outline.definitions) {
            const auto body = line_of(text, item.first, item.last);
            const int score = score_code(query, item.name, path, body, planning);
            if (score < 20) continue;
            string why = query == item.name ? "exact_name" : "name_match";
            if (why == "name_match" && folded(item.name).find(folded(query)) == string::npos &&
                term_hits(body, query))
                why = "body_match";
            code.push_back({path, string(item.name), string(item.kind), why, string(body),
                            item.first, item.last, score, false});
        }
    }
    sort_hits(code);
    sort_hits(docs);
    if (code.size() > most_hits) code.resize(most_hits);
    if (docs.size() > most_hits) docs.resize(most_hits);

    auto packet = begin_packet(inv, budget);
    packet["query_kind"] = planning ? "planning" : ident_query(query) ? "code" : "mixed";

    array definitions, sections, callers, tests;
    std::vector<string> leftover;
    for (const auto& hit : code) definitions.push_back(hit_row(db, hit));
    for (const auto& hit : docs) sections.push_back(hit_row(db, hit));

    if (!code.empty()) {
        CodeMap map(inv, db, load_bindings(db, inv, scalar(db, "SELECT project FROM meta")));
        const auto places = map.find(code[0].name, code[0].path);
        if (!places.empty()) {
            size_t total = 0;
            std::set<std::pair<string_view, Place>> seen;
            for (const auto& reference : map.callers(places[0])) {
                const bool unclear = reference.targets.size() > 1;
                const auto place = reference.from;
                if (!seen.insert({string_view{}, place}).second || ++total > 64) continue;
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
        size_t test_total = 0;
        tests = related_tests(inv, code[0].path, code[0].name, test_total);
        for (auto& item : tests) item.as_object()["certainty"] = "inferred";
    }

    const size_t definition_total = definitions.size();
    const size_t section_total = sections.size();
    const size_t caller_total = callers.size();
    const size_t test_total = tests.size();
    reserve(packet, "definitions", definition_total);
    reserve(packet, "sections", section_total);
    reserve(packet, "callers", caller_total);
    reserve(packet, "tests", test_total);
    if (!fits(packet, budget)) throw Error("budget_too_small");

    auto take = [&](string_view key, array items, size_t total, int64_t limit) {
        fill(packet, key, std::move(items), total, limit);
    };
    const auto left = budget - static_cast<int64_t>(json_size(packet)) - 1;
    take("definitions", definitions, definition_total, budget - left * 3 / 4);
    take("sections", sections, section_total, budget - left / 2);
    take("callers", callers, caller_total, budget - left / 4);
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
    if (!fits(packet, budget)) throw Error("budget_too_small");
    return packet;
}
}
