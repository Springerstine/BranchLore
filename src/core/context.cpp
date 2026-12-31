#include "core/contract.hpp"
#include "core/task_context.hpp"
#include "memory/memory.hpp"
#include "memory/stats.hpp"
#include "core/boundary.hpp"
#include "core/select.hpp"
#include "adapters/git.hpp"
#include "adapters/posix.hpp"
#ifdef BRANCHLORE_STRUCTURE
#include "adapters/structure.hpp"
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <set>
#include <sstream>
#include <system_error>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <process.h>
#else
#include <sys/file.h>
#include <unistd.h>
#endif

namespace lore {
namespace {
size_t digits(size_t n) {
    size_t d = 1;
    while (n >= 10) { n /= 10; ++d; }
    return d;
}

bool ident_byte(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

bool ident_task(string_view task) {
    if (task.empty() || task.size() > 192) return false;
    if (task.front() >= '0' && task.front() <= '9') return false;
    for (char c : task)
        if (!ident_byte(c) && c != ':' && c != '.') return false;
    return true;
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

string_view trim_line(string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    return text;
}

bool comment_line(string_view trimmed) {
    if (trimmed.starts_with("//") || trimmed.starts_with("/*") || trimmed.starts_with("*/")) return true;
    if (trimmed.starts_with("*") && (trimmed.size() == 1 || trimmed[1] == ' ' || trimmed[1] == '/' || trimmed[1] == '*'))
        return true;
    return trimmed.starts_with("#") && !trimmed.starts_with("#include");
}

bool skip_word(string_view& text, string_view word) {
    if (!text.starts_with(word)) return false;
    if (text.size() > word.size() && ident_byte(text[word.size()])) return false;
    text.remove_prefix(word.size());
    text = trim_line(text);
    return true;
}

bool named_definition(string_view trimmed, string_view name) {
    auto rest = trimmed;
    skip_word(rest, "export");
    skip_word(rest, "default");
    skip_word(rest, "async");
    skip_word(rest, "pub");
    if (skip_word(rest, "extern")) {
        if (rest.starts_with("\"")) {
            rest.remove_prefix(1);
            const auto end = rest.find('"');
            if (end == string_view::npos) return false;
            rest = trim_line(rest.substr(end + 1));
        }
    }
    skip_word(rest, "async");
    static constexpr string_view keys[] = {"def", "class", "function", "fn", "const", "let", "var",
                                           "struct", "enum", "type", "interface", "static", "inline"};
    bool keyed = false;
    for (auto key : keys) keyed |= skip_word(rest, key);
    if (keyed) return rest.starts_with(name) && (rest.size() == name.size() || !ident_byte(rest[name.size()]));
    if (comment_line(trimmed)) return false;
    // C++ and similar signatures: a type token, then the name, then '('.
    if (trimmed.starts_with("return ") || trimmed.starts_with("if ") || trimmed.starts_with("for ") ||
        trimmed.starts_with("while ") || trimmed.starts_with("switch "))
        return false;
    for (size_t at = 0; (at = trimmed.find(name, at)) != string_view::npos; at += name.size()) {
        const bool left = at == 0 || !ident_byte(trimmed[at - 1]);
        const bool right = at + name.size() == trimmed.size() || !ident_byte(trimmed[at + name.size()]);
        if (!left || !right || at == 0) continue;
        size_t before = at;
        while (before > 0 && (trimmed[before - 1] == ' ' || trimmed[before - 1] == '\t')) --before;
        if (before == 0) continue;
        const char prev = trimmed[before - 1];
        if (prev == '.' || prev == '>' || prev == '(' || prev == ':') continue;
        size_t after = at + name.size();
        while (after < trimmed.size() && (trimmed[after] == ' ' || trimmed[after] == '\t')) ++after;
        if (after < trimmed.size() && trimmed[after] == '(') return true;
    }
    return false;
}

bool import_or_reexport(string_view trimmed) {
    return trimmed.starts_with("import ") || trimmed.starts_with("from ") || trimmed.starts_with("export ") ||
           trimmed.starts_with("#include") || trimmed.starts_with("use ");
}

bool sym_alias(string_view trimmed, string_view name) {
    for (size_t at = 0; (at = trimmed.find("sym ", at)) != string_view::npos; at += 4) {
        auto rest = trim_line(trimmed.substr(at + 4));
        if (rest.starts_with(name) && (rest.size() == name.size() || !ident_byte(rest[name.size()]))) return true;
    }
    return false;
}

// Page 1 keeps exact definitions, imports, re-exports, and `sym name` matches
// even when rank would place them after the small first-page cap.
bool exact_symbol_row(string_view text, string_view name) {
    if (!whole_word(text, name)) return false;
    const auto trimmed = trim_line(text);
    if (comment_line(trimmed)) return false;
    return import_or_reexport(trimmed) || named_definition(trimmed, name) || sym_alias(trimmed, name);
}

bool index_reexport_row(string_view path, string_view text, string_view name) {
    const auto slash = path.rfind('/');
    const auto file = slash == string_view::npos ? path : path.substr(slash + 1);
    if (file != "index.ts" && file != "index.js" && file != "index.tsx" && file != "__init__.py") return false;
    const auto trimmed = trim_line(text);
    if (comment_line(trimmed)) return false;
    if (whole_word(text, name)) return true;
    return trimmed.starts_with("export ") || trimmed.starts_with("from ") || trimmed.starts_with("import ");
}

int pin_rank(const Span* span, string_view task) {
    if (!span) return 3;
    if (named_definition(trim_line(span->text), task) || sym_alias(trim_line(span->text), task)) return 0;
    if (index_reexport_row(span->path, span->text, task)) return 1;
    if (exact_symbol_row(span->text, task)) return 2;
    return 3;
}

void pin_symbol_rows(std::vector<const Span*>& spans, string_view task) {
    if (!ident_task(task)) return;
    std::vector<std::pair<int, const Span*>> ranked;
    ranked.reserve(spans.size());
    for (auto* span : spans) ranked.emplace_back(pin_rank(span, task), span);
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& left, const auto& right) {
        return left.first < right.first;
    });
    for (size_t i = 0; i < spans.size(); ++i) spans[i] = ranked[i].second;
}
}

size_t json_size(string_view text) {
    static constexpr auto extra = [] {
        std::array<uint8_t, 256> t{};
        for (int c = 0; c < 32; ++c) t[c] = 5;
        for (char c : {'"', '\\', '\b', '\f', '\n', '\r', '\t'}) t[static_cast<unsigned char>(c)] = 1;
        return t;
    }();
    size_t size = text.size() + 2;
    for (char c : text) size += extra[static_cast<unsigned char>(c)];
    return size;
}

size_t json_size(const json::object& object) {
    size_t size = object.empty() ? 2 : 1;
    for (const auto& [key, value] : object) size += json_size(string_view(key)) + json_size(value) + 2;
    return size;
}

size_t json_size(const json::value& value) {
    if (auto* text = value.if_string()) return json_size(string_view(*text));
    if (auto* number = value.if_int64(); number && *number >= 0) return digits(static_cast<size_t>(*number));
    if (auto* object = value.if_object()) return json_size(*object);
    auto* array = value.if_array();
    if (!array) return json::serialize(value).size();
    size_t size = array->empty() ? 2 : 1;
    for (const auto& item : *array) size += json_size(item) + 1;
    return size;
}

namespace {
json::array excluded_entries(const Inventory& inv) {
    auto entries = inv.exclusions;
    std::ranges::sort(entries, {}, &Exclusion::path);
    json::array list;
    for (const auto& entry : entries) {
        json::object item;
        if (utf8(entry.path)) item["path"] = entry.path;
        else {
            // JSON cannot hold these bytes, so they are written as \xNN and a backslash as \\.
            string path;
            for (unsigned char c : entry.path) {
                constexpr char hex[] = "0123456789abcdef";
                if (c >= 0x80) path += {'\\', 'x', hex[c >> 4], hex[c & 15]};
                else path += c == '\\' ? string("\\\\") : string(1, static_cast<char>(c));
            }
            item["path"] = path;
            item["path_escaped"] = true;
        }
        if (entry.directory) item["directory"] = true;
        item["reason"] = entry.reason;
        if (!entry.rule.empty()) item["rule"] = entry.rule;
        if (entry.line) item["line"] = entry.line;
        list.emplace_back(std::move(item));
    }
    return list;
}

// Reads arguments that prepare() has checked one by one, and refuses combinations that do not work.
Request validate(string_view op, const json::object& args) {
    Request r;
    if (op == "index" || op == "status" || op == "rebuild") return r;
    r.explore = op == "explore";
    auto text = [&](const char* key) {
        auto* value = args.if_contains(key);
        return value ? string(value->as_string()) : string{};
    };
    r.budget = args.at("budget").as_object().at("bytes").as_int64();
    if (auto* batch = args.if_contains("handles"))
        for (const auto& handle : batch->as_array()) r.handles.emplace_back(handle.as_string());
    if (op == "expand") return r;
    if (auto scope = text("scope"); !scope.empty()) {
        if (scope.ends_with('/')) scope.pop_back();
        check_path(scope, "invalid_scope");
        r.prefix = scope + "/";
    }
    r.focus = text("focus");
    if (auto* radius = args.if_contains("around")) r.around = static_cast<int>(radius->as_int64());
    if (args.contains("view")) r.view = text("view");
    r.to = text("to");
    const bool chain = r.view == "path" || r.view == "explain";
    if (auto* on = args.if_contains("records")) r.records = on->as_bool();
    r.since = text("since");
    if (auto mode = text("since_mode"); !mode.empty()) {
        r.only_changed = mode == "only";
        if (r.only_changed && r.since.empty()) throw UsageError("invalid_arguments", "Only changed files needs a ref to compare with.");
    }
    if (!r.since.empty() && r.view != "find_code" && r.view != "symbol_history")
        throw UsageError("invalid_arguments", "Only views find_code and symbol_history can prefer what changed since a ref.");
    if (args.contains("to") != (r.view == "path"))
        throw UsageError("invalid_arguments", "View path needs to, the destination symbol. Other views do not take it.");
    if (chain) {
        if (args.contains("anchors") || args.contains("proposed_changes"))
            throw UsageError("invalid_arguments", "Views path and explain take no anchors or proposed changes.");
        field(args,"task",192,"invalid_task");
    }
    if (auto* paths = args.if_contains("anchors"))
        for (const auto& path : paths->as_array()) r.anchors.emplace_back(path.as_string());
    r.more = text("more");
    if (op == "search" && !r.more.empty()) throw Error("invalid_arguments");
    r.task = text("task");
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

constexpr size_t slack = 64; // how close to the limit a size is counted exactly

// Adds every span that fits. `measure` gives the serialized size of the next item, 0 to add nothing,
// or any number of at least `room` when it cannot fit. `make` builds the item last measured.
// `strict` counts the rows already left out, so a row that is added never has to be dropped again.
void pack(json::object& packet, json::array& evidence, json::value& omitted,
          const std::vector<const Span*>& spans, size_t limit, auto measure, auto make, bool grouped = false,
          bool strict = false) {
    // CLI and MCP append a trailing newline, so the serialized packet must leave one byte.
    size_t bytes = json_size(packet) + 1;
    const size_t frame = bytes - digits(spans.size());
    size_t used = 0, remaining = spans.size(), skipped = 0;
    const Span* rejected = nullptr;
    for (auto* s : spans) {
        size_t before = remaining;
        --remaining;
        if (strict) bytes = frame + digits(skipped + remaining) + used;
        const size_t room = limit + slack > bytes ? limit + slack - bytes : 0;
        const size_t size = measure(*s, room);
        const size_t add = size ? size + !evidence.empty() : 0;
        if (!strict && digits(remaining) < digits(before)) --bytes;
        bool exact = !strict && bytes + add + slack > limit && bytes + add < limit + slack;
        const size_t total = exact ? frame + digits(remaining) + used + add : bytes + add;
        if (total <= limit) {
            if (size) evidence.emplace_back(make(*s));
            used += add;
            bytes = total;
            continue;
        }
        if (++skipped == 1) rejected = s;
        if (exact) bytes = frame + digits(skipped) + used;
    }
    omitted = skipped;
    // Dropping the count of omitted rows can make room for the only one. It now follows the last row,
    // so it is measured again.
    if (grouped && rejected && skipped == 1 && measure(*rejected, limit)) {
        evidence.emplace_back(make(*rejected));
        json::object trial = packet;
        trial.erase("omitted");
        if (json_size(trial) + 1 <= limit) skipped = 0;
        else evidence.pop_back();
    }
    if (grouped && skipped == 0) packet.erase("omitted");
    if (json_size(packet) + 1 > limit) {
        auto bump = [&](size_t dropped) {
            if (!packet.contains("omitted")) packet["omitted"] = static_cast<int64_t>(dropped);
            else if (packet.at("omitted").is_object()) packet.at("omitted").as_object()["spans"] = dropped;
            else packet["omitted"] = static_cast<int64_t>(dropped);
        };
        size_t dropped = skipped;
        while (json_size(packet) + 1 > limit && !evidence.empty()) {
            evidence.pop_back();
            bump(++dropped);
        }
    }
    if ((!spans.empty() && evidence.empty()) || json_size(packet) + 1 > limit)
        throw Error("budget_too_small");
}

// Drops items from the end of a list until `over` bytes are saved, and says how many were dropped.
void cut(json::object& report, string_view key, size_t keep, size_t& over) {
    auto& items = report.at(key).as_array();
    const auto note = string(key) + "_omitted";
    const auto* earlier = report.if_contains(note);
    const size_t before = json_size(report), start = earlier ? earlier->to_number<size_t>() : 0;
    size_t size = before, dropped = start;
    while (items.size() > keep && size + over > before) {
        size -= json_size(items.back()) + (items.size() > 1);
        items.pop_back();
        size += dropped ? digits(dropped + 1) - digits(dropped) : json_size(note) + 3;
        ++dropped;
    }
    if (dropped == start) return;
    report[note] = dropped;
    over = size + over > before ? size + over - before : 0;
}

// The lines of the files being cited.
class Source {
    const Inventory& inv;
    std::map<const string*, std::vector<string_view>> split;
public:
    explicit Source(const Inventory& inv) : inv(inv) {}
    const std::vector<string_view>& lines(const Span& span) {
        const string* text = span.source;
        if (!text) {
            auto file = inv.files.find(string(span.path));
            if (file == inv.files.end()) throw Error("storage_corrupt");
            text = &file->second;
        }
        auto [cached, added] = split.try_emplace(text);
        if (added)
            for (string_view rest = *text; !rest.empty();) {
                auto end = rest.find('\n');
                auto line = rest.substr(0, end);
                if (line.ends_with('\r')) line.remove_suffix(1);
                cached->second.push_back(line);
                if (end == string_view::npos) break;
                rest.remove_prefix(end + 1);
            }
        return cached->second;
    }
    // A row read from the database may be cited only if the file still says the same.
    void check(const Span& span) {
        if (span.source) return;
        const auto& all = lines(span);
        if (span.line < 1 || static_cast<size_t>(span.line) > all.size() || all[span.line - 1] != span.text)
            throw Error("storage_corrupt");
    }
};

json::object describe(const Request& req, const Branch& branch) {
    return {{"ref", branch.ref}, {"commit", branch.commit}, {"base", branch.base},
            {"mode", req.only_changed ? "only" : "prefer"}, {"changed", branch.files.size()}};
}

json::object compact_answer(const Inventory& inv, const Request& req, const Embeddings& model, bool grouped,
                            const std::vector<const Span*>& spans, const Branch* branch, size_t capped = 0) {
    json::object packet{{"mode", model.reason.empty() ? "hybrid" : "lexical_only"}};
    if (!grouped || inv.excluded) packet["excluded"] = inv.excluded;
    if (!grouped || inv.partial) packet["partial_paths"] = inv.partial;
    packet["omitted"] = spans.size();
    if (branch) packet["since"] = json::object{{"commit", branch->commit}, {"changed", branch->files.size()}};
    auto key = grouped ? "rows" : "lines";
    packet[key] = json::array{};
    if (!model.reason.empty() && model.reason != "model_not_configured") packet["reason"] = model.reason;
    // The file of the last row in the packet, which rows without a path belong to, and the lines sent.
    string_view previous;
    std::map<string_view, std::set<int>> sent;
    Source source(inv);
    // The row last measured: its first line, its text, and whether it names its file.
    int first = 0, last = 0;
    string_view text;
    string window;
    bool names = false;
    auto measure = [&](const Span& s, size_t room) -> size_t {
        source.check(s);
        first = last = s.line - 1;
        text = s.text;
        if (req.around) {
            const auto& lines = source.lines(s);
            for (int i = 0; i < req.around && first > 0 && lines[first - 1].size() <= max_line; ++i) --first;
            for (int i = 0; i < req.around && last + 1 < static_cast<int>(lines.size()) &&
                            lines[last + 1].size() <= max_line; ++i) ++last;
            if (grouped) {
                const auto& covered = sent[s.path];
                while (first <= last && covered.contains(first)) ++first;
                while (last >= first && covered.contains(last)) --last;
                if (first > last) return 0;
            }
            window = lines[first];
            for (int i = first + 1; i <= last; ++i) {
                window += '\n';
                window += lines[i];
            }
            text = window;
        }
        names = !grouped || previous != s.path;
        if (text.size() >= room) return text.size();
        return digits(static_cast<size_t>(first) + 1) + json_size(text) + 3 +
               (names ? json_size(s.path) + 1 : 0);
    };
    auto make = [&](const Span& s) {
        previous = s.path;
        if (req.around && grouped) for (int i = first; i <= last; ++i) sent[s.path].insert(i);
        if (names) return json::array{s.path, first + 1, text};
        return json::array{first + 1, text};
    };
    pack(packet, packet.at(key).as_array(), packet.at("omitted"), spans, req.budget, measure, make, grouped);
    if (req.compact && capped) {
        auto& omitted = packet["omitted"];
        const auto prior = omitted.is_null() ? 0 : omitted.to_number<int64_t>();
        omitted = prior + static_cast<int64_t>(capped);
        auto& rows = packet.at(key).as_array();
        while (json_size(packet) + 1 > static_cast<size_t>(req.budget) && !rows.empty()) {
            rows.pop_back();
            omitted = omitted.to_number<int64_t>() + 1;
        }
        if (json_size(packet) + 1 > static_cast<size_t>(req.budget)) throw Error("budget_too_small");
    }
    // Expanded windows can crowd later matches out of a 4 KiB compact budget.
    // If any match was omitted, retry with the matching lines alone so the citation survives.
    if (req.around && packet.contains("omitted") && packet.at("omitted").to_number<int64_t>() > 0) {
        Request bare = req;
        bare.around = 0;
        auto fallback = compact_answer(inv, bare, model, grouped, spans, branch, capped);
        if (fallback.at(grouped ? "rows" : "lines").as_array().size() >
            packet.at(grouped ? "rows" : "lines").as_array().size())
            return fallback;
    }
    return packet;
}

bool hex8(string_view text) {
    if (text.size() != 8) return false;
    for (char c : text)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

string tag_of(string_view text) {
    uint32_t hash = 2166136261u;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 16777619u;
    }
    static constexpr char hex[] = "0123456789abcdef";
    string out(8, '0');
    for (int i = 7; i >= 0; --i) {
        out[static_cast<size_t>(i)] = hex[hash & 15];
        hash >>= 4;
    }
    return out;
}

void append_query_field(string& key, string_view value) {
    key += std::to_string(value.size());
    key += ':';
    key += value;
}

string search_query_key(const Request& req) {
    string key;
    append_query_field(key, lower(req.task));
    append_query_field(key, req.since);
    append_query_field(key, req.only_changed ? "only" : "prefer");
    append_query_field(key, req.prefix);
    append_query_field(key, std::to_string(req.around));
    append_query_field(key, req.focus);
    return key;
}

string search_query_tag(const Request& req) {
    return tag_of(search_query_key(req));
}

size_t parse_offset(string_view text) {
    if (text.empty()) throw Error("invalid_arguments");
    size_t offset = 0;
    const auto* first = text.data();
    const auto* last = first + text.size();
    auto [stop, error] = std::from_chars(first, last, offset);
    if (error != std::errc{} || stop != last) throw Error("invalid_arguments");
    return offset;
}

size_t parse_search_more(string_view text, string_view snapshot, string_view query_tag) {
    if (text.empty()) return 0;
    const auto first = text.find(':');
    const auto second = first == string_view::npos ? string_view::npos : text.find(':', first + 1);
    if (snapshot.empty() || first != snapshot.size() || second != first + 9 || second + 1 >= text.size())
        throw Error("invalid_arguments");
    const auto prefix = text.substr(0, first);
    const auto tag = text.substr(first + 1, 8);
    if (!hex8(tag)) throw Error("invalid_arguments");
    for (char c : prefix)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) throw Error("invalid_arguments");
    if (prefix != snapshot) throw Error("stale_handle");
    if (tag != query_tag) throw Error("invalid_arguments");
    const auto rest = text.substr(second + 1);
    if (rest.find(':') != string_view::npos) throw Error("invalid_arguments");
    return parse_offset(rest);
}

string search_more_handle(string_view snapshot, string_view query_tag, size_t offset) {
    return string(snapshot) + ":" + string(query_tag) + ":" + std::to_string(offset);
}

json::object search_page_answer(const Inventory& inv, const Request& req, const Embeddings& model, bool grouped,
                                const std::vector<const Span*>& incoming, const Branch* branch, size_t capped,
                                string_view bound_tag = {}) {
    std::vector<const Span*> spans = incoming;
    pin_symbol_rows(spans, req.task);
    const string query_tag = bound_tag.empty() ? search_query_tag(req) : string(bound_tag);
    const size_t kept = capped && spans.size() >= capped ? spans.size() - capped : spans.size();
    const size_t offset = parse_search_more(req.more, inv.snapshot, query_tag);
    if (!req.more.empty() && offset >= spans.size()) throw Error("invalid_arguments");
    const size_t page_end = offset == 0 ? kept : spans.size();
    json::object packet{{"mode", model.reason.empty() ? "hybrid" : "lexical_only"}, {"snapshot", inv.snapshot}};
    if (!grouped || inv.excluded) packet["excluded"] = inv.excluded;
    if (!grouped || inv.partial) packet["partial_paths"] = inv.partial;
    packet["omitted"] = static_cast<int64_t>(spans.size());
    packet["complete"] = false;
    packet["more"] = search_more_handle(inv.snapshot, query_tag, spans.size());
    if (branch) packet["since"] = json::object{{"commit", branch->commit}, {"changed", branch->files.size()}};
    auto key = grouped ? "rows" : "lines";
    packet[key] = json::array{};
    if (!model.reason.empty() && model.reason != "model_not_configured") packet["reason"] = model.reason;
    string_view previous;
    std::map<string_view, std::set<int>> sent;
    Source source(inv);
    int first = 0, last = 0;
    string_view text;
    string window;
    bool names = false;
    auto measure = [&](const Span& s, size_t room) -> size_t {
        source.check(s);
        first = last = s.line - 1;
        text = s.text;
        if (req.around) {
            const auto& lines = source.lines(s);
            for (int i = 0; i < req.around && first > 0 && lines[first - 1].size() <= max_line; ++i) --first;
            for (int i = 0; i < req.around && last + 1 < static_cast<int>(lines.size()) &&
                            lines[last + 1].size() <= max_line; ++i) ++last;
            if (grouped) {
                const auto& covered = sent[s.path];
                while (first <= last && covered.contains(first)) ++first;
                while (last >= first && covered.contains(last)) --last;
                if (first > last) return 0;
            }
            window = lines[first];
            for (int i = first + 1; i <= last; ++i) {
                window += '\n';
                window += lines[i];
            }
            text = window;
        }
        names = !grouped || previous != s.path;
        if (text.size() >= room) return text.size();
        return digits(static_cast<size_t>(first) + 1) + json_size(text) + 3 +
               (names ? json_size(s.path) + 1 : 0);
    };
    auto make = [&](const Span& s) {
        previous = s.path;
        if (req.around && grouped) for (int i = first; i <= last; ++i) sent[s.path].insert(i);
        if (names) return json::array{s.path, first + 1, text};
        return json::array{first + 1, text};
    };
    const size_t limit = static_cast<size_t>(req.budget);
    auto fits_alone = [&](const Span& span, size_t index, size_t skipped_now) {
        const auto saved_previous = previous;
        const auto saved_sent = sent;
        previous = {};
        sent.clear();
        json::object empty{{"mode", model.reason.empty() ? "hybrid" : "lexical_only"}, {"snapshot", inv.snapshot}};
        if (!grouped || inv.excluded) empty["excluded"] = inv.excluded;
        if (!grouped || inv.partial) empty["partial_paths"] = inv.partial;
        if (branch) empty["since"] = json::object{{"commit", branch->commit}, {"changed", branch->files.size()}};
        empty[key] = json::array{};
        if (!model.reason.empty() && model.reason != "model_not_configured") empty["reason"] = model.reason;
        const size_t room = limit > json_size(empty) + 1 ? limit - json_size(empty) - 1 : 0;
        const size_t size = measure(span, room);
        if (size) empty.at(key).as_array().emplace_back(make(span));
        if (index + 1 < spans.size()) {
            empty["omitted"] = static_cast<int64_t>(skipped_now + (spans.size() - (index + 1)));
            empty["complete"] = false;
            empty["more"] = search_more_handle(inv.snapshot, query_tag, index + 1);
        } else if (skipped_now) {
            empty["omitted"] = static_cast<int64_t>(skipped_now);
            empty["complete"] = true;
        } else {
            empty["complete"] = true;
            if (!grouped) empty["omitted"] = 0;
        }
        const bool fits = json_size(empty) + 1 <= limit;
        previous = saved_previous;
        sent = saved_sent;
        return fits;
    };
    size_t next = offset;
    size_t skipped = 0;
    while (next < page_end) {
        const Span& span = *spans[next];
        const auto saved_previous = previous;
        const auto saved_sent = sent;
        const size_t room = limit > json_size(packet) + 1 ? limit - json_size(packet) - 1 : 0;
        const size_t size = measure(span, room);
        json::object trial = packet;
        if (size) trial.at(key).as_array().emplace_back(make(span));
        const size_t remain_after = skipped + (spans.size() - (next + 1));
        trial["omitted"] = static_cast<int64_t>(remain_after);
        if (remain_after) {
            trial["complete"] = false;
            trial["more"] = search_more_handle(inv.snapshot, query_tag, next + 1);
        } else {
            trial.erase("more");
            trial["complete"] = true;
            if (grouped) trial.erase("omitted");
            else trial["omitted"] = 0;
        }
        if (json_size(trial) + 1 > limit) {
            previous = saved_previous;
            sent = saved_sent;
            if (!fits_alone(span, next, skipped)) {
                // A small first page must not skip a row that a later 4096-byte page can hold.
                if (static_cast<size_t>(req.budget) < static_cast<size_t>(compact_budget)) break;
                ++skipped;
                ++next;
                continue;
            }
            break;
        }
        packet = std::move(trial);
        ++next;
    }
    const size_t remain = skipped + (spans.size() - next);
    packet.erase("more");
    if (next < spans.size()) {
        packet["omitted"] = static_cast<int64_t>(remain);
        packet["complete"] = false;
        packet["more"] = search_more_handle(inv.snapshot, query_tag, next);
    } else if (skipped) {
        packet["omitted"] = static_cast<int64_t>(skipped);
        packet["complete"] = true;
    } else {
        packet["complete"] = true;
        if (grouped) packet.erase("omitted");
        else packet["omitted"] = 0;
    }
    if (json_size(packet) + 1 > limit) throw Error("budget_too_small");
    if (req.around && remain && packet.at(key).as_array().size() < (page_end - offset)) {
        Request bare = req;
        bare.around = 0;
        auto fallback = search_page_answer(inv, bare, model, grouped, spans, branch, capped, query_tag);
        if (fallback.at(grouped ? "rows" : "lines").as_array().size() >
            packet.at(grouped ? "rows" : "lines").as_array().size())
            return fallback;
    }
    return packet;
}

json::object answer(Database& db, const Project& project, const Request& req, const Inventory& inv,
                    Embeddings& model, const json::object& args) {
    auto query = req.task.empty() ? std::vector<float>{} : model.encode(req.task, true);
    // Compact queries need no span list. Contrast, change reports and other views see every span.
    const bool stored = !query.empty() || !req.handles.empty() || (!project.compact && req.task.empty());
    auto index = refresh(db, inv, model, req.match, req.prefix,
                         stored ? Spans::stored : project.compact ? Spans::none : Spans::source);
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
        if (project.list_excluded) packet["excluded_entries"] = excluded_entries(inv);
        return packet;
    }
    std::optional<Branch> branch;
    if (!req.since.empty() && project.retrieval.starts_with("graph"))
        throw UsageError("invalid_arguments", "Graph retrieval does not rank files, so it cannot prefer what changed since a ref.");
    if (!req.since.empty()) branch = branch_changes(project.root, inv, req.since);
    const Branch* changed = branch ? &*branch : nullptr;
    if (changed && !project.compact) packet["since"] = describe(req, *changed);
    json::array errors;
    // The reports do not depend on the ranking, so they come first and show how much room it has.
    constexpr size_t frame = string_view(R"({"id":"e","kind":"source","path":,"start":,"end":,"text":,"handle":""})").size() + 32;
    constexpr size_t closing = 256; // the fields that follow the ranking: checks, unknowns, omitted, cost
    const auto budget = static_cast<size_t>(req.budget);
    Room room{budget, project.compact ? string_view(R"([,"","",])").size() : frame};
    json::object changes, architecture;
    // Leave room for the surrounding packet and at least a little evidence.
    const size_t share = budget > 2048 ? budget - 2048 : budget / 2;
    size_t reported = 0;
    // Explore gives its steps, a next step and the first link of the explanation in full before anything else.
    json::object explanation, brief, plan;
    if (req.explore) {
        plan = explore_plan(req.task);
#ifdef BRANCHLORE_STRUCTURE
        std::vector<const Span*> explained;
        explanation = structure(inv, index, "explain", req.task, {}, explained,
                                load_bindings(db, inv, index.project), &db);
        brief = explanation;
        size_t all = json_size(brief);
        cut(brief, "relationships", 1, all);
        plan["explanation"] = brief;
#endif
        reported = json_size(plan);
    }
    // Only explore shortens its attachments, down to one item a list. Elsewhere one that is too long is an error.
    auto shorten = [](json::object& report, std::initializer_list<string_view> lists, size_t& over) {
        for (auto key : lists) if (over && report.contains(key)) cut(report, key, 1, over);
    };
#ifdef BRANCHLORE_STRUCTURE
    const bool structured = req.view != "find_code" || project.graph || project.retrieval.starts_with("graph") ||
                            project.task_map || project.impact_hops > 1;
#else
    constexpr bool structured = false;
#endif
    if (!project.compact && !req.task.empty()) {
        if (project.changes) {
            changes = change_report(db,inv,project,index);
            if (req.explore) {
                const size_t size = reported + json_size(changes);
                // An architecture report gets the other half.
                const size_t most = project.architecture ? share / 2 : share;
                size_t over = size > most ? size - most : 0;
                shorten(changes, {"impact", "files"}, over);
            }
            reported += json_size(changes);
        }
        if (project.architecture) {
#ifdef BRANCHLORE_STRUCTURE
            architecture = architecture_report(inv,index,load_bindings(db,inv,index.project),
                                               &db, snapshot_changes(db,inv));
            if (budget > 1024) trim_architecture(architecture, share - std::min(reported, share));
#else
            architecture = {{"gaps", json::array{"structure_unavailable"}}};
#endif
            reported += json_size(architecture);
        }
        const size_t used = json_size(packet) + closing + reported;
        // The structure report starts from the leading files and leaves an unknown amount of room.
        room.bytes = structured || used > budget ? 0 : budget - used;
    }
    Request ranked = req;
    ranked.compact = project.compact;
    ranked.search_page = project.search_page;
    size_t capped = 0;
    auto spans = select(index, ranked, inv, query, errors, project.retrieval, room, changed, &capped);
    Statement row(db, "SELECT body,handle FROM spans WHERE path=? AND line=?");
    // The stored row of a cited line gives its handle, and must hold what the file says.
    auto stored_handle = [&](const Span& s) {
        row.bind(1, s.path);
        row.bind(2, s.line);
        if (!row.row() || row.text(0) != s.text) throw Error("storage_corrupt");
        auto handle = row.text(1);
        row.reset();
        if (handle.size() != 32) throw Error("storage_corrupt");
        return handle;
    };
    if (project.compact && !project.grouped)
        for (auto* s : spans) if (s->source) stored_handle(*s);
    if (project.compact) {
        if (!req.focus.empty()) {
            auto hit = std::ranges::find_if(spans, [&](const Span* s) {
                return string(s->path) + ":" + std::to_string(s->line) == req.focus;
            });
            if (hit == spans.end()) throw Error("invalid_focus");
            spans = {*hit};
            capped = 0;
        }
        if (project.search_page)
            return search_page_answer(inv, ranked, model, project.grouped, spans, changed, capped);
        return compact_answer(inv, ranked, model, project.grouped, spans, changed, capped);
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
        if (structured)
            packet["structure"] = structure(inv,index,req.view,req.task,req.anchors,spans,
                                            load_bindings(db,inv,index.project), &db,req.to,
                                            project.impact_hops, project.task_map);
#endif
        // Anchors, relationships, decisions and checks can each add files.
        bool unchanged = false;
        auto keep_changed = [&] {
            if (req.only_changed && changed) unchanged |= std::erase_if(spans, [&](const Span* s) { return !changed->files.contains(s->path); }) > 0;
        };
        keep_changed();
        if (req.view == "symbol_history") {
            packet["history"] = history(db,inv,spans);
            if (inv.git) packet["git_history"] = git_history(project.root,inv,spans);
            packet.at("unknowns").as_array().push_back("File history does not establish symbol identity across edits.");
        }
        lessons(db,inv,project,req.task,args,spans,index,packet);
        checks(db,inv,packet,project.traces,spans,index);
        keep_changed();
        if (unchanged) packet.at("unknowns").as_array().push_back("Files that did not change since the ref were left out of the evidence.");
        if (project.changes) packet["changes"] = std::move(changes);
        if (project.architecture) packet["architecture"] = std::move(architecture);
        if (req.records && !req.explore && project.retrieval != "graph") {
            // They take only what leaves room for the other fields and for some evidence.
            const size_t used = json_size(packet) + 1024, limit = std::min<size_t>(budget / 4, budget > used ? budget - used : 0);
            if (auto why = records(inv, req.task, spans, limit); !why.empty()) packet["records"] = std::move(why);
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
    if (req.explore) {
        packet["explore"] = spans.empty() ? explore_plan(req.task, {}, brief) : plan;
        const size_t size = json_size(packet), most = share + 512; // the fields every packet has
        size_t over = size > most ? size - most : 0;
        if (packet.contains("structure"))
            shorten(packet.at("structure").as_object(), {"impact", "relationships"}, over);
        if (packet.contains("git_history"))
            shorten(packet.at("git_history").as_object(), {"revisions"}, over);
        shorten(packet, {"history"}, over);
        if (packet.contains("changes"))
            shorten(packet.at("changes").as_object(), {"impact", "files"}, over);
    }
    auto& evidence = packet.at("evidence").as_array();
    auto& omitted = packet.at("omitted").as_object().at("spans");
    Source source(inv);
    // Explore repeats the first row in its next step and its citations. It leaves out the copy in the citations
    // if the row does not fit otherwise.
    bool copied = false;
    auto repeated = [&](const Span& s, size_t size, size_t room) {
        if (evidence.size() == 1 && copied) return json_size(string_view("citations_omitted")) + 3;
        if (!evidence.empty()) return size_t{0};
        auto full = explore_plan(req.task, {json::object{{"path", s.path}, {"start", s.line}, {"text", s.text}}}, brief);
        const size_t before = json_size(plan);
        copied = size + json_size(full) - before + slack <= room;
        size_t all = json_size(full);
        if (!copied) cut(full, "citations", 0, all);
        return json_size(full) - before;
    };
    pack(packet, evidence, omitted, spans, req.budget, [&](const Span& s, size_t room) {
        if (s.text.size() >= room) return s.text.size();
        const size_t size = frame + digits(evidence.size() + 1) + json_size(s.path) +
                            2 * digits(static_cast<size_t>(s.line)) + json_size(s.text);
        return req.explore ? size + repeated(s, size, room) : size;
    }, [&](const Span& s) {
        source.check(s);
        return json::object{
            {"id", "e" + std::to_string(evidence.size() + 1)}, {"kind", "source"},
            {"path", s.path}, {"start", s.line}, {"end", s.line},
            {"text", s.text}, {"handle", s.source ? stored_handle(s) : s.handle}
        };
    }, false, req.explore);
    if (req.explore) {
        // Whatever space the evidence left goes to the rest of the explanation, then to more copies.
        auto& full = packet["explore"] = explore_plan(req.task, evidence, std::move(explanation));
        const size_t size = json_size(packet) + 1;
        size_t over = size > budget ? size - budget : 0;
        auto& parts = full.as_object();
        if (parts.contains("citations")) cut(parts, "citations", copied, over);
        if (parts.contains("explanation")) cut(parts.at("explanation").as_object(), "relationships", 1, over);
        if (over) throw Error("budget_too_small");
    }
    if (project.delta && !req.task.empty()) return continuation(db,project,args,std::move(packet));
    return packet;
}
}

void write_index_ready(const Project& project) {
    const auto dir = project.database.parent_path();
#ifndef _WIN32
    // The boot indexer holds this lock for the whole run. A manual index or status
    // must not replace in_progress while that lock is held.
    const int lockfd = lore_open(utf8_path(dir / "index.lock").c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (lockfd < 0) return;
    struct stat lockst{};
    if (lore_fstat(lockfd, &lockst) || !S_ISREG(lockst.st_mode) || ::flock(lockfd, LOCK_EX | LOCK_NB) != 0) {
        lore_close(lockfd);
        return;
    }
#endif
    const auto tmp = dir / ("index.status." + std::to_string(
#ifdef _WIN32
        static_cast<long>(_getpid())
#else
        static_cast<long>(::getpid())
#endif
        ) + ".tmp");
    const int fd = lore_open(utf8_path(tmp).c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd >= 0) {
        struct stat st{};
        if (!lore_fstat(fd, &st) && S_ISREG(st.st_mode)) {
            const char ready[] = "ready\n";
            lore_write(fd, ready, sizeof(ready) - 1);
            lore_close(fd);
            std::error_code ec;
            fs::rename(tmp, dir / "index.status", ec);
        } else {
            lore_close(fd);
        }
    }
#ifndef _WIN32
    ::flock(lockfd, LOCK_UN);
    lore_close(lockfd);
#endif
}

json::object run(const Project& project, string_view op, const json::object& args) {
    Quoted quoted;
    return run(project, op, args, quoted);
}

json::object run(const Project& project, string_view op, const json::object& args, Quoted& quoted) {
    // It does not need the index, so it answers even while that is locked.
    if (op == "stats") return usage_report(project);
    if (op == "setup") return setup_report(project);
    if (op == "usage") {
        const auto dir = project.database.parent_path();
        json::object out{{"schema_version", 1}, {"log", utf8_path(dir / "mcp-usage.jsonl")}};
        if (!directory_is_private(dir)) throw Error("usage_unreadable");
        json::array rows;
        json::object by_tool;
        std::vector<double> durations;
        int64_t errors = 0;
        auto read_log = [&](const fs::path& path) {
            int fd = lore_open(utf8_path(path).c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) {
                if (errno == ENOENT) return;
                throw Error("usage_unreadable");
            }
            struct stat st{};
            if (lore_fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > 2'000'000) {
                lore_close(fd);
                throw Error("usage_unreadable");
            }
            string data(static_cast<size_t>(st.st_size), '\0');
            size_t got = 0;
            while (got < data.size()) {
                const auto n = lore_read(fd, data.data() + got, data.size() - got);
                if (n <= 0) break;
                got += static_cast<size_t>(n);
            }
            lore_close(fd);
            data.resize(got);
            size_t at = 0;
            while (at < data.size()) {
                auto end = data.find('\n', at);
                if (end == string::npos) end = data.size();
                if (end - at > 4096) throw Error("usage_malformed");
                string line = data.substr(at, end - at);
                at = end + (end < data.size() ? 1 : 0);
                if (line.empty()) continue;
                boost::system::error_code ec;
                auto parsed = json::parse(line, ec);
                if (ec || !parsed.is_object()) throw Error("usage_malformed");
                const auto& row = parsed.as_object();
                if (!row.contains("tool") || !row.at("tool").is_string() || !row.contains("bytes") ||
                    !row.contains("duration_ms") || !row.contains("freshness"))
                    throw Error("usage_malformed");
                const string tool(row.at("tool").as_string());
                const auto bytes = row.at("bytes").is_int64() ? row.at("bytes").as_int64() : 0;
                const double ms = row.at("duration_ms").is_double() ? row.at("duration_ms").as_double()
                    : row.at("duration_ms").is_int64() ? static_cast<double>(row.at("duration_ms").as_int64()) : 0;
                durations.push_back(ms);
                if (row.at("freshness").is_string() && row.at("freshness").as_string() == "error") ++errors;
                auto& slot = by_tool[tool];
                if (!slot.is_object()) slot = json::object{{"count", 0}, {"bytes", 0}};
                slot.as_object()["count"] = slot.as_object()["count"].as_int64() + 1;
                slot.as_object()["bytes"] = slot.as_object()["bytes"].as_int64() + bytes;
                rows.push_back(parsed);
                if (rows.size() > 50) rows.erase(rows.begin());
            }
        };
        read_log(dir / "mcp-usage.jsonl.1");
        read_log(dir / "mcp-usage.jsonl");
        std::sort(durations.begin(), durations.end());
        auto pct = [&](double p) {
            if (durations.empty()) return 0.0;
            const auto i = static_cast<size_t>(p * static_cast<double>(durations.size() - 1));
            return durations[i];
        };
        out["recent"] = std::move(rows);
        out["summary"] = json::object{{"calls", static_cast<int64_t>(durations.size())}, {"errors", errors},
                                      {"by_tool", std::move(by_tool)}, {"duration_ms_p50", pct(0.50)},
                                      {"duration_ms_p95", pct(0.95)}};
        out["about"] = "Each row has tool, bytes, duration_ms and freshness. No file contents and no secrets.";
        return out;
    }
    using clock = std::chrono::steady_clock;
    const bool profile = std::getenv("BRANCHLORE_PROFILE") != nullptr;
    auto t0 = clock::now();
    Database db(project.database);
    auto t_db = clock::now();
    auto inv = scan(project.root, &db.passed_checks());
    auto t_scan = clock::now();
    // Commit this first, so a later failure cannot leave newly excluded text in the database file.
    if (drop_excluded(db, inv)) {
        verify_snapshot(project.root, inv);
        db.exec("COMMIT");
        db.erase();
        db.exec("BEGIN IMMEDIATE");
    }
    auto publish = [&](json::object packet) {
        auto t_answer = clock::now();
        verify_snapshot(project.root, inv);
        db.exec("COMMIT");
        db.erase();
        quoted = measure(inv, packet);
        if (op == "purge") forget_usage(project);
        if (profile) {
            auto ms = [](clock::time_point a, clock::time_point b) {
                return std::chrono::duration<double, std::milli>(b - a).count();
            };
            auto t_end = clock::now();
            std::fprintf(stderr,
                         "profile sqlite_ms=%.3f scan_ms=%.3f answer_ms=%.3f verify_ms=%.3f total_ms=%.3f\n",
                         ms(t0, t_db), ms(t_db, t_scan), ms(t_scan, t_answer), ms(t_answer, t_end), ms(t0, t_end));
        }
        return packet;
    };
    if (op == "propose" || op == "review" || op == "inspect" || op == "revoke" ||
        op == "import" || op == "purge") return publish(operate(db,inv,op,args));
    if (op == "slice" || op == "impact" || op == "task_context" || op == "outline" || op == "architecture") {
        db.store_passed(inv);
        if (op == "task_context") {
            Embeddings& model = Embeddings::shared({});
            refresh(db, inv, model, {}, {}, Spans::stored);
            return publish(task_context(db, inv, args));
        }
        if (op == "outline") return publish(slice(db, inv, args));
        if (op == "architecture") {
            Embeddings& model = Embeddings::shared({});
            auto index = refresh(db, inv, model, {}, {}, Spans::stored);
#ifdef BRANCHLORE_STRUCTURE
            auto report = architecture_report(inv, index, load_bindings(db, inv, index.project), &db, snapshot_changes(db, inv));
            const auto budget = args.contains("budget") && args.at("budget").is_object() && args.at("budget").as_object().contains("bytes")
                ? static_cast<size_t>(args.at("budget").as_object().at("bytes").as_int64()) : 4096;
            trim_architecture(report, budget > 256 ? budget - 256 : budget);
#else
            json::object report{{"gaps", json::array{"structure_unavailable"}}};
#endif
            report["schema_version"] = 1;
            report["snapshot"] = inv.snapshot;
            const auto budget_now = args.contains("budget") && args.at("budget").is_object() && args.at("budget").as_object().contains("bytes")
                ? static_cast<size_t>(args.at("budget").as_object().at("bytes").as_int64()) : 4096;
#ifdef BRANCHLORE_STRUCTURE
            if (json_size(report) + 1 > budget_now) trim_architecture(report, budget_now > 1 ? budget_now - 1 : budget_now);
#endif
            if (json_size(report) + 1 > budget_now) throw Error("budget_too_small");
            return publish(std::move(report));
        }
        return publish(op == "slice" ? slice(db, inv, args) : impact(db, inv, args));
    }
    auto req = validate(op, args);
    if (!req.prefix.empty()) {
        auto first = inv.files.lower_bound(req.prefix);
        if (first == inv.files.end() || !first->first.starts_with(req.prefix)) throw Error("invalid_scope");
    }
    if (args.contains("prior_receipt") && !project.delta) throw Error("invalid_arguments");
    for (const auto& path : req.anchors)
        if (!inv.files.contains(path)) throw Error("blocked_path");
    if (auto* hypothetical = args.if_contains("proposed_changes")) {
        auto from = field(hypothetical->as_object(),"from"), to = field(hypothetical->as_object(),"to");
        check_path(from);
        check_path(to);
        if (!inv.files.contains(from) || inv.files.contains(to) ||
            std::ranges::find(inv.unavailable,to) != inv.unavailable.end()) throw Error("invalid_arguments");
        req.anchors.push_back(from);
    }
    if (op == "rebuild") {
        confirm({{"action","rebuild"},{"project",scalar(db,"SELECT project FROM meta")}});
        db.exec("UPDATE meta SET snapshot='',staged_digest=''; DELETE FROM guard_results");
    }
    db.exec("SAVEPOINT inference");
    try {
        Embeddings& model = Embeddings::shared(
            project.retrieval == "hybrid" || project.retrieval == "dense" ? project.model : fs::path{});
        auto packet = publish(answer(db, project, req, inv, model,args));
        if (op == "index" || op == "status") write_index_ready(project);
        return packet;
    } catch (const ModelError& e) {
        db.exec("ROLLBACK TO inference");
        Embeddings fallback({});
        fallback.reason = e.what();
        auto packet = publish(answer(db, project, req, inv, fallback,args));
        if (op == "index" || op == "status") write_index_ready(project);
        return packet;
    }
}
}
