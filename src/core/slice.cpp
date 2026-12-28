#include "core/code_map.hpp"
#include "core/contract.hpp"
#include "core/fuzzy.hpp"
#include "core/markdown.hpp"
#include "core/related.hpp"
#include "adapters/sqlite.hpp"
#include "memory/memory.hpp"

#include <algorithm>
#include <optional>

namespace lore {
using json::array;
using json::object;

namespace {
constexpr size_t most_rows = 4096;      // Definitions listed at most.
constexpr size_t most_related = 64;     // Callers and callees listed at most, each.

// A text as lines of the exact bytes in the file.
struct Lines {
    string_view text;
    std::vector<size_t> starts;
    explicit Lines(string_view text) : text(text), starts(line_starts(text)) {}
    int count() const { return text.empty() ? 0 : static_cast<int>(starts.size()); }
    // Lines `first` to `last`, without the end of the last one.
    string_view get(int first, int last) const {
        const auto begin = starts[static_cast<size_t>(first) - 1];
        auto end = static_cast<size_t>(last) < starts.size() ? starts[static_cast<size_t>(last)] : text.size();
        auto part = text.substr(begin, end - begin);
        if (part.ends_with('\n')) part.remove_suffix(1);
        if (part.ends_with('\r')) part.remove_suffix(1);
        return part;
    }
};

// The comment above a definition, the first lines of what is around it, and the imports of the file.
array header(const CodeFile& file, const Lines& lines, int first, int around) {
    array rows;
    if (file.outline.code.size() != file.text->size()) return rows;     // Not a language whose parts are known.
    int last = 0;
    auto add = [&](int from, int to) {
        for (int line = std::max(from, last + 1); line <= to && line < first; last = line++)
            rows.push_back(array{line, lines.get(line, line)});
    };
    const string_view code = file.outline.code;
    auto text_of = [&](string_view text, int line) {
        const auto begin = lines.starts[static_cast<size_t>(line) - 1];
        return text.substr(begin, lines.get(line, line).size());
    };
    auto blank = [](string_view text) { return text.find_first_not_of(" \t\r") == string_view::npos; };
    std::vector<std::pair<int, int>> parts;
    for (int line = 1; line < first && parts.size() < 32; ++line) {
        auto text = text_of(*file.text, line);
        const bool starts = !blank(text_of(code, line).substr(0, 1));
        for (string_view word : {"import ", "from ", "use ", "using ", "require", "#include", "#import"})
            if (text.starts_with(word) && (starts || word[0] == '#')) {
                parts.push_back({line, line});
                break;
            }
    }
    for (int up = around; up >= 0;) {
        const auto& item = file.outline.definitions[static_cast<size_t>(up)];
        parts.push_back({std::max(item.first, item.line - 4), item.line});
        up = item.parent;
    }
    int comment = first;
    while (comment > 1 && first - comment < 32 && blank(text_of(code, comment - 1)) &&
           !blank(text_of(*file.text, comment - 1))) --comment;
    parts.push_back({comment, first - 1});
    std::ranges::sort(parts);
    for (auto [from, to] : parts) add(from, to);
    return rows;
}

// The functions that call the chosen one, or that it calls. Sets `total` to how many there are.
array related(const CodeMap& map, Place chosen, bool callers, size_t& total) {
    array items;
    total = 0;
    if (chosen.file < 0) return items;
    std::set<std::pair<string_view, Place>> seen;
    for (const auto& reference : callers ? map.callers(chosen) : map.callees(chosen)) {
        const bool unclear = reference.targets.size() > 1;
        const auto place = callers ? reference.from : unclear ? Place{} : reference.targets[0];
        if (!seen.insert({callers ? string_view{} : reference.name, place}).second || ++total > most_related) continue;
        object item;
        if (auto* definition = place.file < 0 ? nullptr : map.definition(place)) {
            item = describe(map.file(place), *definition);
            item.erase("end_line");
        } else if (callers) item["path"] = map.file(place).path;
        else item["symbol"] = reference.name;
        item["call_line"] = reference.line;
        item["certainty"] = reference.certain() ? "certain" : "inferred";
        item["reason"] = reference.reason;
        if (unclear) item["candidates"] = reference.targets.size();
        items.push_back(std::move(item));
    }
    return items;
}

}

bool fits(const object& packet, int64_t budget) { return static_cast<int64_t>(json_size(packet)) + 1 <= budget; }

// Moves items into a list that the packet already has, as many as fit, and counts the others of `total`.
void fill(object& packet, string_view key, array items, size_t total, int64_t budget) {
    const auto note = string(key) + "_omitted";
    auto size = static_cast<int64_t>(json_size(packet)) + 1;
    auto& list = packet.at(key).as_array();
    size_t added = 0;
    for (; added < items.size(); ++added) {
        const auto more = static_cast<int64_t>(json_size(items[added])) + !list.empty();
        // With the last one, the count of the others goes away.
        const auto less = added + 1 == total ? json_size(note) + json_size(packet.at(note)) + 2 : 0;
        if (size + more - static_cast<int64_t>(less) > budget) break;
        size += more;
        list.push_back(std::move(items[added]));
    }
    if (added == total) packet.stable_erase(note);
    else packet[note] = total - added;
}

// A list that has room only for the number of its items until fill() is called.
void reserve(object& packet, string_view key, size_t count) {
    packet[key] = array{};
    if (count) packet[string(key) + "_omitted"] = count;
}

object begin_packet(const Inventory& inv, int64_t budget) {
    object packet{{"schema_version", 1}, {"snapshot", inv.snapshot},
                  {"coverage", object{{"complete", !inv.partial}, {"partial_paths", inv.partial}}},
                  {"cost", object{{"unit", "bytes"}, {"limit", budget}}}};
    if (inv.excluded) packet.at("coverage").as_object()["excluded"] = inv.excluded;
    return packet;
}

string signature(const CodeFile& file, const Definition& item) {
    auto text = string_view(*file.text).substr(item.name_at, 256);
    auto begin = item.name_at - std::min<size_t>(item.name_at, 256);
    auto before = string_view(*file.text).substr(begin, item.name_at - begin);
    if (auto line = before.rfind('\n'); line != string_view::npos) before.remove_prefix(line + 1);
    before.remove_prefix(std::min(before.find_first_not_of(" \t"), before.size()));
    text = text.substr(0, text.find('\n'));
    if (text.ends_with('\r')) text.remove_suffix(1);
    auto all = string(before) + string(text);
    // A cut can fall inside of a character.
    while (!all.empty() && !utf8(all)) {
        if ((all[0] & 0xc0) == 0x80) all.erase(0, 1);
        else all.pop_back();
    }
    return all;
}
object describe(const CodeFile& file, const Definition& item) {
    object out{{"path", file.path}, {"line", item.first}, {"end_line", item.last}, {"symbol", item.name}, {"kind", item.kind}};
    if (item.parent >= 0) out["parent"] = file.outline.definitions[static_cast<size_t>(item.parent)].name;
    else if (!item.owner.empty()) out["parent"] = item.owner;
    return out;
}

std::vector<FuzzyHit> fuzzy_symbols(const CodeMap& map, string_view query, string_view path) {
    std::vector<FuzzyHit> hits;
    for (const auto& file : map.files()) {
        if (!path.empty() && file.path != path) continue;
        for (const auto& item : file.outline.definitions) {
            const auto rank = fuzzy_symbol_rank(query, item.name);
            if (rank == FuzzyRank::none) continue;
            hits.push_back({string(item.name), string(file.path), item.first, item.last, string(item.kind), rank});
        }
    }
    sort_fuzzy(hits);
    return hits;
}

std::vector<FuzzyHit> fuzzy_outline(const CodeFile& file, string_view query) {
    std::vector<FuzzyHit> hits;
    for (const auto& item : file.outline.definitions) {
        const auto rank = fuzzy_symbol_rank(query, item.name);
        if (rank == FuzzyRank::none) continue;
        hits.push_back({string(item.name), string(file.path), item.first, item.last, string(item.kind), rank});
    }
    sort_fuzzy(hits);
    return hits;
}

object heading_row(const MarkdownSection& section) {
    return {{"heading", section.heading}, {"level", section.level}, {"start_line", section.start_line},
            {"end_line", section.end_line}, {"kind", "document"}};
}

std::vector<FuzzyHit> fuzzy_headings(string_view path, const std::vector<MarkdownSection>& sections, string_view query) {
    std::vector<FuzzyHit> hits;
    for (const auto& section : sections) {
        const auto rank = fuzzy_rank(query, section.heading);
        if (rank == FuzzyRank::none) continue;
        hits.push_back({section.heading, string(path), section.start_line, section.end_line, "document", rank});
    }
    sort_fuzzy(hits);
    return hits;
}

object ranked_fuzzy(object packet, string_view symbol, const std::vector<FuzzyHit>& hits, int64_t budget, bool headings) {
    packet["symbol"] = string(symbol);
    packet["match"] = "fuzzy";
    array rows;
    for (size_t i = 0; i < std::min(hits.size(), most_rows); ++i) {
        const auto& hit = hits[i];
        object row{{"path", hit.path}, {"line", hit.line}, {"end_line", hit.end_line},
                   {headings ? "heading" : "symbol", hit.name}, {"kind", hit.kind}, {"match", "fuzzy"}};
        if (headings) row["start_line"] = hit.line;
        rows.push_back(std::move(row));
    }
    const auto key = headings ? "headings" : "definitions";
    reserve(packet, key, hits.size());
    fill(packet, key, std::move(rows), hits.size(), budget);
    if ((hits.size() && packet.at(key).as_array().empty()) || !fits(packet, budget)) throw Error("budget_too_small");
    return packet;
}

object pack_lines(object packet, const Lines& lines, int first, int last, int64_t budget) {
    auto with = [&](int count) {
        auto trial = packet;
        const int rest = last - first + 1 - count;
        trial["complete"] = !rest;
        if (rest) {
            trial["end"] = first + count - 1;
            trial["omitted_lines"] = rest;
            trial["next"] = object{{"line", first + count}, {"end_line", last}};
        }
        trial["text"] = lines.get(first, first + count - 1);
        return trial;
    };
    auto possible = [&](int count) {
        return static_cast<int64_t>(lines.get(first, first + count - 1).size()) < budget && fits(with(count), budget);
    };
    int low = 0, high = last - first + 1;
    if (possible(high)) low = high;
    else
        while (high - low > 1) {
            const int middle = low + (high - low) / 2;
            (possible(middle) ? low : high) = middle;
        }
    if (!low) throw Error("budget_too_small");
    packet = with(low);
    if (!fits(packet, budget)) throw Error("budget_too_small");
    return packet;
}

object slice_markdown(const Inventory& inv, string_view path, string_view text, string_view symbol, int line, int outer,
                      int64_t budget) {
    auto packet = begin_packet(inv, budget);
    const Lines lines(text);
    const auto sections = markdown_sections(text);
    packet["path"] = string(path);
    packet["kind"] = "document";
    packet["basis"] = "textual";
    packet["lines"] = lines.count();
    if (symbol.empty() && !line) {
        array rows;
        for (size_t i = 0; i < std::min(sections.size(), most_rows); ++i) rows.push_back(heading_row(sections[i]));
        reserve(packet, "headings", sections.size());
        fill(packet, "headings", std::move(rows), sections.size(), budget);
        if ((sections.size() && packet.at("headings").as_array().empty()) || !fits(packet, budget))
            throw Error("budget_too_small");
        return packet;
    }
    int chosen = -1;
    if (!symbol.empty()) {
        std::vector<int> exact;
        for (size_t i = 0; i < sections.size(); ++i)
            if (sections[i].heading == symbol) exact.push_back(static_cast<int>(i));
        if (exact.empty()) {
            auto hits = fuzzy_headings(path, sections, symbol);
            if (hits.empty()) throw Error("symbol_not_found");
            return ranked_fuzzy(std::move(packet), symbol, hits, budget, true);
        }
        if (exact.size() > 1) {
            packet["symbol"] = string(symbol);
            packet["ambiguous"] = true;
            array rows;
            for (size_t i = 0; i < std::min(exact.size(), most_rows); ++i)
                rows.push_back(heading_row(sections[static_cast<size_t>(exact[i])]));
            reserve(packet, "headings", exact.size());
            fill(packet, "headings", std::move(rows), exact.size(), budget);
            if ((exact.size() && packet.at("headings").as_array().empty()) || !fits(packet, budget))
                throw Error("budget_too_small");
            return packet;
        }
        chosen = exact[0];
    }
    if (line > lines.count()) {
        UsageError error("invalid_arguments", "The file has fewer lines.");
        error.detail["lines"] = lines.count();
        throw error;
    }
    if (line) {
        for (size_t i = 0; i < sections.size(); ++i)
            if (sections[i].start_line <= line && line <= sections[i].end_line) chosen = static_cast<int>(i);
        if (chosen < 0) throw Error("no_definition");
    }
    for (int up = 0; up < outer && chosen >= 0 && sections[static_cast<size_t>(chosen)].parent >= 0; ++up)
        chosen = sections[static_cast<size_t>(chosen)].parent;
    const auto& section = sections[static_cast<size_t>(chosen)];
    packet["symbol"] = section.heading;
    packet["level"] = section.level;
    packet["start"] = section.start_line;
    packet["end"] = section.end_line;
    return pack_lines(std::move(packet), lines, section.start_line, section.end_line, budget);
}

object slice(Database& db, const Inventory& inv, const object& args) {
    auto text = [&](const char* key) {
        auto* value = args.if_contains(key);
        return value ? string(value->as_string()) : string{};
    };
    auto number = [&](const char* key) {
        auto* value = args.if_contains(key);
        return value ? static_cast<int>(value->as_int64()) : 0;
    };
    const auto path = text("path"), symbol = text("symbol");
    const int line = number("line"), end_line = number("end_line"), outer = number("outer");
    const int64_t budget = args.at("budget").as_object().at("bytes").as_int64();
    if (symbol.empty() && path.empty())
        throw UsageError("invalid_arguments", "Give a symbol, a path, or both.");
    if (line && path.empty()) throw UsageError("invalid_arguments", "A line needs the path of its file.");
    if (line && !symbol.empty()) throw UsageError("invalid_arguments", "Give a symbol or a line, not both.");
    if (end_line && (!line || end_line < line))
        throw UsageError("invalid_arguments", "The end line needs a first line that is not after it.");
    if (outer && ((!line && symbol.empty()) || end_line))
        throw UsageError("invalid_arguments", "Going outward needs a symbol, or a line without an end line.");
    std::set<string> include;
    if (auto* parts = args.if_contains("include"))
        for (const auto& part : parts->as_array()) include.emplace(part.as_string());
    const bool extras = include.contains("tests") || include.contains("importers");
    if (!include.empty() && symbol.empty() && !line && !extras)
        throw UsageError("invalid_arguments", "Context can only be included for a symbol or a line.");
    if ((include.contains("header") || include.contains("callers") || include.contains("callees")) &&
        symbol.empty() && !line)
        throw UsageError("invalid_arguments", "Context can only be included for a symbol or a line.");
    const bool relations = include.contains("callers") || include.contains("callees");
    // The same answer for a path that is missing, excluded or outside of the project.
    auto found = path.empty() ? inv.files.end() : inv.files.find(path);
    if (!path.empty() && found == inv.files.end()) throw Error("blocked_path");

    std::optional<CodeMap> map;
    auto packet = begin_packet(inv, budget);
    CodeFile file;
    int chosen = -1;
    if (!path.empty()) file = {found->first, source_language(path), &found->second, parsed_outline(path, found->second)};
    if (!path.empty() && markdown_path(path) && !end_line) {
        auto outlined = slice_markdown(inv, path, found->second, symbol, line, outer, budget);
        attach_related(outlined, inv, path, symbol, args, budget);
        if (!fits(outlined, budget)) throw Error("budget_too_small");
        return outlined;
    }
    // Lists definitions instead of the text of one.
    auto list = [&](size_t count, auto get) {
        array rows;
        for (size_t i = 0; i < std::min(count, most_rows); ++i) {
            auto [source, item] = get(i);
            auto row = describe(*source, *item);
            if (!path.empty()) row.erase("path");
            row["signature"] = signature(*source, *item);
            rows.push_back(std::move(row));
        }
        reserve(packet, "definitions", count);
        fill(packet, "definitions", std::move(rows), count, budget);
        if ((count && packet.at("definitions").as_array().empty()) || !fits(packet, budget)) throw Error("budget_too_small");
        return std::move(packet);
    };
    using Item = std::pair<const CodeFile*, const Definition*>;
    if (!symbol.empty()) {
        if (path.empty()) {
            // The last name in Type.method.
            auto end = symbol.size();
            while (end && !name_character(symbol[end - 1])) --end;
            auto begin = end;
            while (begin && name_character(symbol[begin - 1])) --begin;
            if (begin == end) throw Error("symbol_not_found");
            map.emplace(inv, db, Bindings{}, string_view(symbol).substr(begin, end - begin));
            auto places = map->find(symbol);
            if (places.empty()) {
                map.emplace(inv, db, Bindings{});
                places = map->find(symbol);
            }
            if (places.empty()) {
                if (map->unread()) throw Error("extraction_limit");
                auto hits = fuzzy_symbols(*map, symbol, {});
                if (hits.empty()) throw Error("symbol_not_found");
                return ranked_fuzzy(std::move(packet), symbol, hits, budget, false);
            }
            // Another definition can be in what was not read.
            if (map->unread()) packet["lookup_gaps"] = array{"extraction_limit"};
            if (places.size() > 1) {
                packet["symbol"] = symbol;
                packet["ambiguous"] = true;
                return list(places.size(), [&](size_t i) { return Item{&map->file(places[i]), map->definition(places[i])}; });
            }
            const auto& source = map->file(places[0]);
            const auto name_at = map->definition(places[0])->name_at;
            file = {source.path, source.language, source.text, parsed_outline(source.path, *source.text)};
            for (size_t i = 0; i < file.outline.definitions.size(); ++i)
                if (file.outline.definitions[i].name_at == name_at) chosen = static_cast<int>(i);
            if (chosen < 0) {
                // The parser does not list it.
                file.outline = source.outline;
                chosen = places[0].item;
            }
        } else {
            const auto items = matching(file.outline, symbol);
            if (items.empty()) {
                if (!file.outline.complete) throw Error("extraction_limit");
                auto hits = fuzzy_outline(file, symbol);
                if (hits.empty()) throw Error("symbol_not_found");
                packet["path"] = path;
                return ranked_fuzzy(std::move(packet), symbol, hits, budget, false);
            }
            if (items.size() > 1) {
                packet["path"] = path;
                packet["symbol"] = symbol;
                packet["ambiguous"] = true;
                return list(items.size(), [&](size_t i) {
                    return Item{&file, &file.outline.definitions[static_cast<size_t>(items[i])]};
                });
            }
            chosen = items[0];
        }
    }
    const Lines lines(*file.text);
    const auto& definitions = file.outline.definitions;
    if (symbol.empty() && !line) {
        packet["path"] = path;
        packet["lines"] = lines.count();
        packet["basis"] = file.language.empty() ? "none" : file.outline.basis;
        array rows;
        for (size_t i = 0; i < std::min(definitions.size(), most_rows); ++i) {
            const auto& item = definitions[i];
            rows.push_back(object{{"name", string(item.name)}, {"kind", string(item.kind)},
                                  {"start_line", item.first}, {"end_line", item.last}});
        }
        reserve(packet, "symbols", definitions.size());
        fill(packet, "symbols", std::move(rows), definitions.size(), budget);
        if ((definitions.size() && packet.at("symbols").as_array().empty()) || !fits(packet, budget))
            throw Error("budget_too_small");
        attach_related(packet, inv, path, {}, args, budget);
        if (!fits(packet, budget)) throw Error("budget_too_small");
        return packet;
    }
    if (line > lines.count()) {
        UsageError error("invalid_arguments", "The file has fewer lines.");
        error.detail["lines"] = lines.count();
        throw error;
    }
    if (line)
        for (size_t i = 0; i < definitions.size(); ++i)
            if (definitions[i].first <= line && line <= definitions[i].last &&
                (!end_line || definitions[i].last >= end_line)) chosen = static_cast<int>(i);
    if (chosen < 0 && !end_line) throw Error("no_definition");
    for (int up = 0; up < outer && definitions[static_cast<size_t>(chosen)].parent >= 0; ++up)
        chosen = definitions[static_cast<size_t>(chosen)].parent;
    int first = line, last = std::min(end_line, lines.count());
    packet["path"] = file.path;
    if (chosen >= 0) {
        const auto& item = definitions[static_cast<size_t>(chosen)];
        if (!end_line) {
            first = item.first;
            last = item.last;
        }
        packet["symbol"] = item.name;
        packet["kind"] = item.kind;
        if (auto described = lore::describe(file, item); described.contains("parent")) packet["parent"] = described.at("parent");
        packet["basis"] = file.outline.basis;
    } else packet["kind"] = "lines";
    if (end_line) packet["kind"] = "lines";
    if (file.outline.gap) packet["gap"] = file.outline.gap;
    packet["start"] = first;
    packet["end"] = last;

    std::map<string, std::pair<array, size_t>> context;
    if (include.contains("header")) {
        const int around = chosen < 0 || end_line ? chosen : definitions[static_cast<size_t>(chosen)].parent;
        auto rows = header(file, lines, first, around);
        const auto count = rows.size();
        context["header"] = {std::move(rows), count};
    }
    if (relations) {
        const auto name_at = chosen < 0 ? string::npos : definitions[static_cast<size_t>(chosen)].name_at;
        // Callers can be anywhere, and whether a name is unique depends on every file.
        map.emplace(inv, db, load_bindings(db, inv, scalar(db, "SELECT project FROM meta")), string_view{}, file.path);
        Place place;
        for (size_t f = 0; f < map->files().size() && chosen >= 0; ++f) {
            const auto& other = map->files()[f];
            if (other.path != file.path) continue;
            for (size_t i = 0; i < other.outline.definitions.size(); ++i)
                if (other.outline.definitions[i].name_at == name_at) place = {static_cast<int>(f), static_cast<int>(i)};
        }
        for (string key : {"callers", "callees"})
            if (include.contains(key)) {
                auto& [items, total] = context[key];
                items = related(*map, place, key == "callers", total);
            }
        if (!map->gaps.empty()) {
            auto& gaps = packet["relation_gaps"] = array{};
            for (auto gap : map->gaps) gaps.as_array().emplace_back(gap);
        }
    }
    for (const auto& [key, items] : context) reserve(packet, key, items.second);

    // As many whole lines as fit, from the first.
    auto with = [&](int count) {
        auto trial = packet;
        const int rest = last - first + 1 - count;
        trial["complete"] = !rest;
        if (rest) {
            trial["end"] = first + count - 1;
            trial["omitted_lines"] = rest;
            trial["next"] = object{{"line", first + count}, {"end_line", last}};
        }
        trial["text"] = lines.get(first, first + count - 1);
        return trial;
    };
    auto possible = [&](int count) {
        return static_cast<int64_t>(lines.get(first, first + count - 1).size()) < budget && fits(with(count), budget);
    };
    int low = 0, high = last - first + 1;
    if (possible(high)) low = high;
    else
        while (high - low > 1) {
            const int middle = low + (high - low) / 2;
            (possible(middle) ? low : high) = middle;
        }
    if (!low) throw Error("budget_too_small");
    packet = with(low);
    for (string key : {"header", "callers", "callees"})
        if (auto items = context.find(key); items != context.end())
            fill(packet, key, std::move(items->second.first), items->second.second, budget);
    attach_related(packet, inv, file.path, chosen >= 0 ? definitions[static_cast<size_t>(chosen)].name : string_view{},
                   args, budget);
    if (!fits(packet, budget)) throw Error("budget_too_small");
    return packet;
}
}
