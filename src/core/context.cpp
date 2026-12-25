#include "memory/memory.hpp"
#include "core/select.hpp"
#include "adapters/git.hpp"
#ifdef BRANCHLORE_STRUCTURE
#include "adapters/structure.hpp"
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <set>
#include <sstream>

namespace lore {
namespace {
size_t digits(size_t n) {
    size_t d = 1;
    while (n >= 10) { n /= 10; ++d; }
    return d;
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

json::object compact_answer(const Inventory& inv, const Request& req, const Embeddings& model, bool grouped,
                            const std::vector<const Span*>& spans) {
    json::object packet{{"mode", model.reason.empty() ? "hybrid" : "lexical_only"}};
    if (!grouped || inv.excluded) packet["excluded"] = inv.excluded;
    if (!grouped || inv.partial) packet["partial_paths"] = inv.partial;
    packet["omitted"] = spans.size();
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
    auto spans = select(index, req, inv, query, errors, project.retrieval, room);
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
        if (structured)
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
        if (project.changes) packet["changes"] = std::move(changes);
        if (project.architecture) packet["architecture"] = std::move(architecture);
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

json::object run(const Project& project, string_view op, const json::object& args) {
    using clock = std::chrono::steady_clock;
    const bool profile = std::getenv("BRANCHLORE_PROFILE") != nullptr;
    auto t0 = clock::now();
    Database db(project.database);
    auto t_db = clock::now();
    auto inv = scan(project.root, &db.passed_checks());
    auto t_scan = clock::now();
    auto publish = [&](json::object packet) {
        auto t_answer = clock::now();
        verify_snapshot(project.root, inv);
        db.exec("COMMIT");
        db.erase();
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
        db.exec("UPDATE meta SET snapshot='',staged_digest=''; DELETE FROM guard_results");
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
