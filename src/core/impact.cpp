#include "core/boundary.hpp"
#include "core/call_graph.hpp"
#include "core/code_map.hpp"
#include "core/contract.hpp"
#include "core/fuzzy.hpp"
#include "core/related.hpp"
#include "adapters/sqlite.hpp"
#include "memory/memory.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>

namespace lore {
using json::array;
using json::object;

namespace {
constexpr size_t most_reached = 2048;       // Functions and calls followed in one direction.
constexpr size_t most_members = 256;        // A type and its functions.
constexpr size_t most_listed = 512;         // Rows prepared for one list.

struct Step {
    Place place;                // The function that calls, or that is called.
    Place other;                // The one on the side of the changed symbol.
    Place site;                 // The caller whose file holds the call line.
    int hop = 0, line = 0;
    string_view name, reason;
    size_t candidates = 1;
    bool certain = false;       // Whether every link up to here is.
    const Link* link = nullptr;
};

using Roots = std::vector<std::pair<Place, bool>>;

class Walk {
    const CodeMap& map;
    const Boundaries& boundaries;
    std::deque<Link> links;
public:
    bool complete = true;
    Walk(const CodeMap& map, const Boundaries& boundaries) : map(map), boundaries(boundaries) {}

    // Starts at each root, which says whether it is certain that the chain starts there.
    std::vector<Step> run(const Roots& roots, bool callers, int hops) {
        std::vector<Step> found;
        std::map<Place, bool> known;       // Whether a chain of certain links leads there.
        std::vector<Place> level;
        for (auto [root, certain] : roots)
            if (auto [entry, added] = known.emplace(root, certain); added) level.push_back(root);
            else entry->second |= certain;
        for (int hop = 1; hop <= hops && !level.empty(); ++hop) {
            std::vector<Step> steps;
            for (auto place : level) {
                if (!map.definition(place)) continue;
                const bool certain = known.at(place);
                for (auto& reference : callers ? map.callers(place) : map.callees(place)) {
                    const bool clear = reference.targets.size() == 1;
                    steps.push_back({callers ? reference.from : clear ? reference.targets[0] : Place{}, place, reference.from, hop, reference.line, reference.name,
                                     reference.reason, reference.targets.size(), certain && reference.certain()});
                }
                for (auto& link : callers ? boundaries.incoming(place) : boundaries.outgoing(place)) {
                    links.push_back(link);
                    const auto& kept = links.back();
                    steps.push_back({callers ? kept.use->place : kept.leads() ? kept.handler->place : Place{}, place, kept.use->place, hop, kept.use->line,
                                     kept.use->key, kept.reason, kept.candidates, false, &kept});
                }
                if (steps.size() > most_reached) { complete = false; break; }
            }
            // Certain links first, so that a function reached in two ways is listed with the better one.
            std::ranges::stable_sort(steps, [](const Step& a, const Step& b) { return std::pair(!a.certain, a.candidates > 1) < std::pair(!b.certain, b.candidates > 1); });
            level.clear();
            std::set<std::pair<string_view, Place>> unclear;
            for (auto& step : steps) {
                if (found.size() == most_reached) { complete = false; return found; }
                // What an unclear name can mean is said, but not followed.
                if (step.candidates > 1 || step.place.file < 0) {
                    if (!known.contains(step.place) && unclear.insert({callers ? string_view{} : step.name, step.place}).second) found.push_back(step);
                    continue;
                }
                if (!known.emplace(step.place, step.certain).second) continue;
                level.push_back(step.place);
                found.push_back(step);
            }
        }
        return found;
    }
};

string qualified_symbol(const CodeMap& map, Place place) {
    const auto* item = map.definition(place);
    if (!item) return {};
    string name(item->name);
    if (!item->owner.empty()) return string(item->owner) + "::" + name;
    const auto path = map.file(place).path;
    if (path.ends_with(".rs")) {
        const auto slash = path.rfind('/');
        auto stem = slash == string_view::npos ? path : path.substr(slash + 1);
        if (stem.ends_with(".rs")) stem.remove_suffix(3);
        if (stem != "lib" && stem != "main" && stem != "mod" && stem != name) return string(stem) + "::" + name;
    }
    return name;
}

void locate(object& row, const CodeMap& map, Place place) {
    row["path"] = map.file(place).path;
    if (auto* item = map.definition(place)) {
        row["line"] = item->line;
        row["symbol"] = item->name;
        const auto qualified = clean_text(qualified_symbol(map, place), 192);
        if (!qualified.empty() && qualified != item->name) row["qualified"] = qualified;
    }
}

void rate(object& row, bool certain, string_view reason, size_t candidates) {
    row["certainty"] = certain ? "certain" : "inferred";
    row["reason"] = reason;
    if (candidates > 1) row["candidates"] = candidates;
}

string joined(const std::vector<string_view>& names) {
    string all;
    for (auto name : names) all += (all.empty() ? "" : ",") + string(name);
    return all;
}

object describe(const CodeMap& map, const Step& step) {
    object row;
    if (step.place.file >= 0) locate(row, map, step.place);
    else row["symbol"] = step.name;
    row["hop"] = step.hop;
    row["call_line"] = step.line;
    const Place site = step.site.file >= 0 ? step.site : step.place;
    if (site.file >= 0) {
        const auto& file = map.file(site);
        if (file.text) {
            const auto starts = line_starts(*file.text);
            if (step.line >= 1 && static_cast<size_t>(step.line) <= starts.size()) {
                const auto begin = starts[static_cast<size_t>(step.line) - 1];
                auto end = static_cast<size_t>(step.line) < starts.size() ? starts[static_cast<size_t>(step.line)] : file.text->size();
                auto line = std::string_view(*file.text).substr(begin, end - begin);
                while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.remove_suffix(1);
                if (auto text = clean_text(line); !text.empty()) row["text"] = std::move(text);
            }
        }
    }
    if (step.hop > 1) row["through"] = map.definition(step.other)->name;
    rate(row, step.certain, step.reason, step.candidates);
    if (step.link) {
        row["protocol"] = step.link->use->protocol;
        row["key"] = step.link->use->key;
    }
    return row;
}

object describe(const CodeMap& map, const Boundaries& boundaries, const Link& link, bool used) {
    const auto& site = used ? *link.use : *link.handler;
    object row{{"protocol", site.protocol}, {"key", link.use->key}, {"role", used ? "used_by" : "uses"}};
    const auto& methods = link.use->methods.empty() ? link.handler->methods : link.use->methods;
    if (!methods.empty()) row["method"] = joined(methods);
    locate(row, map, site.place);
    row["line"] = site.line;
    rate(row, false, link.reason, link.candidates);
    if (auto compared = boundaries.arguments(link); !compared.empty()) row["arguments"] = std::move(compared);
    return row;
}

object describe(const CodeMap& map, const Site& site) {
    object row{{"protocol", site.protocol}, {"key", site.key}, {"role", site.handler ? "handler" : "use"}};
    if (!site.methods.empty()) row["method"] = joined(site.methods);
    locate(row, map, site.place);
    row["line"] = site.line;
    return row;
}

bool type_like(string_view kind) {
    return kind == "struct" || kind == "class" || kind == "enum" || kind == "interface" || kind == "type";
}

// Whether a type says that it is written to or read from text or bytes.
bool serialized(const CodeFile& file, const Definition& item) {
    const auto text = string_view(*file.text).substr(item.begin, std::min<size_t>(item.end - item.begin, 4096));
    for (string_view mark : {"Serialize", "Deserialize", "BaseModel", "TypedDict", "@dataclass", "`json:\"", "@Serializable", "JsonProperty", "Codable",
                             "Decodable", "Encodable", "JsonPropertyName"})
        if (text.find(mark) != string_view::npos) return true;
    return false;
}

// The changed definition, and for a type also what is defined in it. It is certain that something belongs to the type only
// when it is written inside of it. A block such as `impl Store` can be for another type with this name.
Roots members(const CodeMap& map, Place chosen, bool& complete) {
    Roots out{{chosen, true}};
    const auto& item = *map.definition(chosen);
    if (!type_like(item.kind) && item.kind != "trait" && item.kind != "impl" && item.kind != "module") return out;
    const auto& all = map.file(chosen).outline.definitions;
    for (size_t i = 0; i < all.size(); ++i) {
        if (all[i].kind != "function" || static_cast<int>(i) == chosen.item) continue;
        bool part = all[i].owner == item.name, inside = false;
        for (int up = all[i].parent; up >= 0 && !inside; up = all[static_cast<size_t>(up)].parent)
            part |= (inside = up == chosen.item) || (all[static_cast<size_t>(up)].kind == "impl" && all[static_cast<size_t>(up)].name == item.name);
        if (!part) continue;
        if (out.size() == most_members) { complete = false; break; }
        out.push_back({{chosen.file, static_cast<int>(i)}, inside});
    }
    return out;
}
}

object impact(Database& db, const Inventory& inv, const object& args) {
    const string symbol(args.at("symbol").as_string());
    const auto* given = args.if_contains("path");
    const string path = given ? string(given->as_string()) : string{};
    const auto* far = args.if_contains("hops");
    int hops = far ? static_cast<int>(far->as_int64()) : 2;
    if (hops < 1) hops = 1;
    if (hops > max_hops) hops = max_hops;
    const int64_t budget = args.at("budget").as_object().at("bytes").as_int64();
    // The same answer for a path that is missing, excluded or outside of the project.
    if (!path.empty() && !inv.files.contains(path)) throw Error("blocked_path");

    ensure_call_graph(db, inv);
    const CodeMap map(inv, db, load_bindings(db, inv, scalar(db, "SELECT project FROM meta")), {}, path);
    const Boundaries boundaries(map);
    // Print after linking so `compared` includes pair visits in links(), not only route_links.
    struct Report {
        ~Report() {
            if (!std::getenv("BRANCHLORE_PROFILE")) return;
            const auto seen = impact_scan();
            std::fprintf(stderr, "profile_impact files=%zu bytes=%zu steps=%zu sites=%zu compared=%zu\n",
                         seen.files, seen.bytes, seen.steps, seen.sites, seen.compared);
        }
    } report;
    auto packet = begin_packet(inv, budget);
    packet["symbol"] = symbol;

    std::vector<const Site*> alone;
    std::vector<Link> keyed;
    // A route is a key, and never the name of a function.
    auto places = symbol.starts_with('/') ? std::vector<Place>{} : map.find(symbol, path);
    if (places.empty()) {
        if (path.empty()) keyed = boundaries.keyed(symbol, alone);
        if (keyed.empty() && alone.empty()) {
            if (map.unread(path) || symbol.starts_with('/'))
                throw Error(map.unread(path) ? "extraction_limit" : "symbol_not_found");
            auto hits = fuzzy_symbols(map, symbol, path);
            if (hits.empty()) throw Error("symbol_not_found");
            packet["match"] = "fuzzy";
            array rows;
            for (size_t i = 0; i < std::min(hits.size(), most_listed); ++i) {
                const auto& hit = hits[i];
                rows.push_back(object{{"path", hit.path}, {"line", hit.line}, {"end_line", hit.end_line},
                                      {"symbol", hit.name}, {"kind", hit.kind}, {"match", "fuzzy"}});
            }
            reserve(packet, "definitions", hits.size());
            fill(packet, "definitions", std::move(rows), hits.size(), budget);
            if (packet.at("definitions").as_array().empty() || !fits(packet, budget)) throw Error("budget_too_small");
            return packet;
        }
    }
    std::map<string_view, array> lists;
    auto tell = [&](const std::set<string_view>& gaps) {
        if (gaps.empty()) return;
        auto& all = packet["gaps"] = array{};
        for (auto gap : gaps) all.as_array().emplace_back(gap);
    };
    if (places.size() > 1) {
        packet["ambiguous"] = true;
        tell(map.gaps);
        for (auto place : places) {
            if (lists["definitions"].size() == most_listed) break;
            auto row = describe(map.file(place), *map.definition(place));
            row["signature"] = signature(map.file(place), *map.definition(place));
            lists["definitions"].push_back(std::move(row));
        }
        reserve(packet, "definitions", places.size());
        fill(packet, "definitions", std::move(lists["definitions"]), places.size(), budget);
        if (packet.at("definitions").as_array().empty() || !fits(packet, budget)) throw Error("budget_too_small");
        return packet;
    }

    Walk walk(map, boundaries);
    Roots above, below;
    std::map<string_view, size_t> totals;
    auto list = [&](string_view key, auto row) {
        if (++totals[key] <= most_listed) lists[key].push_back(row());
    };
    if (places.size() == 1) {
        const auto& item = *map.definition(places[0]);
        const auto& file = map.file(places[0]);
        packet["path"] = file.path;
        packet["line"] = item.line;
        packet["end_line"] = item.last;
        packet["kind"] = item.kind;
        above = below = members(map, places[0], walk.complete);
        if (above.size() > 1) packet["members"] = above.size() - 1;
        for (auto [place, _] : above) {
            for (const auto& link : boundaries.incoming(place)) list("bindings", [&] { return describe(map, boundaries, link, true); });
            for (const auto& link : boundaries.outgoing(place)) list("bindings", [&] { return describe(map, boundaries, link, false); });
        }
        if (type_like(item.kind))
            for (auto other : map.find(item.name)) {
                const auto& twin = *map.definition(other);
                const auto& source = map.file(other);
                if (!type_like(twin.kind) || same_family(source.language, file.language) || (!serialized(file, item) && !serialized(source, twin))) continue;
                list("bindings", [&] {
                    object row{{"protocol", "shared_type"}, {"key", item.name}, {"role", "same_name"}};
                    locate(row, map, other);
                    rate(row, false, "same_type_name", 1);
                    return row;
                });
            }
    } else {
        packet["kind"] = "key";
        std::set<Place> users, handlers;
        for (const auto& link : keyed) {
            list("bindings", [&] {
                auto row = describe(map, boundaries, link, true);
                object to;
                locate(to, map, link.handler->place);
                to["line"] = link.handler->line;
                row["handler"] = std::move(to);
                row.erase("role");
                return row;
            });
            users.insert(link.use->place);
            if (link.leads()) handlers.insert(link.handler->place);
        }
        for (const auto* site : alone) {
            list("unlinked", [&] { return describe(map, *site); });
            if (!site->handler) users.insert(site->place);
            else if (site->answer != Answer::unknown) handlers.insert(site->place);
        }
        for (auto place : users) above.emplace_back(place, false);
        for (auto place : handlers) below.emplace_back(place, false);
    }
    for (bool callers : {true, false})
        for (const auto& step : walk.run(callers ? above : below, callers, hops))
            list(callers ? "callers" : "callees", [&] { return describe(map, step); });
    if (lists.contains("callers")) {
        std::ranges::stable_sort(lists["callers"], [](const json::value& a, const json::value& b) {
            auto rank = [](const json::value& row) {
                const auto& item = row.as_object();
                if (item.contains("certainty") && item.at("certainty").as_string() == "certain") return 0;
                if (item.contains("reason") && item.at("reason").as_string() == "unknown_receiver") return 2;
                return 1;
            };
            return rank(a) < rank(b);
        });
    }

    packet["hops"] = hops;
    packet["note"] = "Found by name or key, so others can exist. complete only means that no limit was reached and no source file was skipped.";
    if (boundaries.dynamic) packet["dynamic_keys"] = boundaries.dynamic;
    auto gaps = map.gaps;
    if (!boundaries.complete || !walk.complete) gaps.insert("impact_limit");
    tell(gaps);
    packet["complete"] = false;
    if (totals.contains("unlinked")) reserve(packet, "unlinked", totals["unlinked"]);
    for (string_view key : {"bindings", "callers", "callees"}) reserve(packet, key, totals[key]);
    if (!fits(packet, budget)) throw Error("budget_too_small");
    // Each list gets a part first, so that a long one does not leave out all of the others.
    std::map<string_view, size_t> used;
    auto take = [&](string_view key, int64_t limit) {
        if (!totals[key] || used[key] == totals[key]) return;
        auto& items = lists[key];
        array rest;
        for (auto i = used[key]; i < items.size(); ++i) rest.push_back(items[i]);
        const auto before = packet.at(key).as_array().size();
        fill(packet, key, std::move(rest), totals[key] - used[key], limit);
        used[key] += packet.at(key).as_array().size() - before;
    };
    const auto left = budget - static_cast<int64_t>(json_size(packet)) - 1;
    take("unlinked", budget - left * 7 / 8);
    take("bindings", budget - left / 2);
    take("callers", budget - left / 4);
    take("callees", budget);
    for (string_view key : {"bindings", "callers", "unlinked"}) take(key, budget);
    bool all = gaps.empty();
    for (const auto& [key, total] : totals) all &= used[key] == total;
    packet["complete"] = all;
    const string_view file = packet.contains("path") ? string_view(packet.at("path").as_string()) : string_view(path);
    attach_related(packet, inv, file, symbol, args, budget);
    attach_graph_impact(packet, db, inv, symbol, file, hops, budget);
    if (!fits(packet, budget)) throw Error("budget_too_small");
    return packet;
}
}
