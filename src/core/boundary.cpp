#include "core/boundary.hpp"

#include <algorithm>
#include <array>

namespace lore {
namespace {
constexpr size_t most_sites = 32768, most_routes = 2048, most_key = 256, most_arguments = 4096, most_parts = 24;
constexpr size_t most_compared = 500000;     // Pairs of routes.
constexpr auto none = string_view::npos;

constexpr string_view tauri = "tauri_command", electron = "electron_ipc", message = "electron_message", event = "event", route = "http_route";

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
size_t skip(string_view code, size_t at) {
    while (at < code.size() && space(code[at])) ++at;
    return at;
}

template <size_t N> bool one_of(string_view name, const std::array<string_view, N>& names) {
    return std::ranges::find(names, name) != names.end();
}

// The name before the last dot or colons in front of a call, as `http` in `http.get(`.
string_view receiver(string_view code, size_t at) {
    auto end = at;
    while (end && (code[end - 1] == '.' || code[end - 1] == ':' || code[end - 1] == '?')) --end;
    if (end == at) return {};
    auto start = end;
    while (start && name_character(code[start - 1])) --start;
    return code.substr(start, end - start);
}

// Where the bracket at `open` closes, or none within the limit.
size_t closing(string_view code, size_t open, size_t limit = most_arguments) {
    int depth = 0;
    for (size_t i = open; i < code.size() && i - open < limit; ++i) {
        const char c = code[i];
        if (c == '(' || c == '[' || c == '{') ++depth;
        if ((c == ')' || c == ']' || c == '}') && !--depth) return i;
    }
    return none;
}

// The parts between commas that are not inside of other brackets.
std::vector<string_view> split(string_view code) {
    std::vector<string_view> out;
    int depth = 0, angle = 0;
    size_t begin = 0;
    for (size_t i = 0; i <= code.size() && out.size() < 64; ++i) {
        const char c = i < code.size() ? code[i] : ',';
        if (c == '(' || c == '[' || c == '{') ++depth;
        if (c == ')' || c == ']' || c == '}') --depth;
        if (c == '<') ++angle;
        if (c == '>' && angle && code[i - 1] != '-' && code[i - 1] != '=') --angle;
        if (c == ',' && ((depth <= 0 && angle <= 0) || i == code.size())) {
            auto part = code.substr(begin, i - begin);
            while (!part.empty() && space(part.front())) part.remove_prefix(1);
            while (!part.empty() && space(part.back())) part.remove_suffix(1);
            if (!part.empty()) out.push_back(part);
            begin = i + 1;
        }
    }
    return out;
}

struct Written { string text; size_t end = 0; bool fixed = true; };

// The text that starts at `at`, with `*` for each part that is filled in later. No value if it is not a text.
std::optional<Written> literal(const CodeFile& file, size_t at, bool formatted = false) {
    const auto& text = *file.text;
    at = skip(file.outline.code, at);
    for (int letters = 0; letters < 2 && at < text.size() && ((text[at] | 32) == 'f' || (text[at] | 32) == 'r' || (text[at] | 32) == 'b'); ++at, ++letters)
        formatted |= (text[at] | 32) == 'f' && file.language == "python";
    if (at >= text.size() || (text[at] != '"' && text[at] != '\'' && text[at] != '`')) return {};
    const char quote = text[at];
    Written out;
    for (size_t i = at + 1; i < text.size() && out.text.size() <= most_key; ++i) {
        const char c = text[i];
        if (c == quote) {
            out.end = i + 1;
            return out;
        }
        if (c == '\n' || c == '\\') return {};
        const bool hole = quote == '`' && c == '$' && i + 1 < text.size() && text[i + 1] == '{';
        if (hole || (formatted && c == '{')) {
            const auto close = closing(text, hole ? i + 1 : i, 512);
            if (close == none) return {};
            out.text += '*';
            out.fixed = false;
            i = close;
        } else out.text += c;
    }
    return {};
}

// The fixed and variable parts of a path. Every form of a parameter, as {id}, :id or <int:id>, becomes `*`.
std::vector<string> path_parts(string_view path, bool& based) {
    based = false;
    if (auto scheme = path.find("://"); scheme != none) {
        const auto host = path.find('/', scheme + 3);
        path = host == none ? string_view("/") : path.substr(host);
    } else if (path.starts_with('*')) {
        based = true;       // The start is a variable, such as the address of a server.
        path.remove_prefix(1);
    }
    if (!path.starts_with('/')) return {};
    path = path.substr(0, path.find_first_of("?#"));
    std::vector<string> out;
    while (!path.empty() && out.size() < most_parts) {
        path.remove_prefix(1);
        const auto end = std::min(path.find('/'), path.size());
        const auto part = path.substr(0, end);
        if (!part.empty()) out.emplace_back(part.find_first_of("*{<:") != none ? "*" : part);
        path.remove_prefix(end);
    }
    return out;
}

string joined(const std::vector<string>& parts) {
    string out;
    for (const auto& part : parts) out += "/" + part;
    return out.empty() ? "/" : out;
}

string normal_route(string_view path) {
    bool based = false;
    auto parts = path_parts(path, based);
    return (based ? "*" : "") + joined(parts);
}

string_view verb(string_view name) {
    static constexpr std::array<std::pair<string_view, string_view>, 7> verbs{{{"get", "GET"}, {"post", "POST"}, {"put", "PUT"},
        {"patch", "PATCH"}, {"delete", "DELETE"}, {"head", "HEAD"}, {"options", "OPTIONS"}}};
    for (auto [word, method] : verbs)
        if (name.size() == word.size() && (name[0] | 32) == word[0] && name.substr(1) == word.substr(1)) return method;
    return {};
}

string camel(string_view name) {
    string out;
    bool upper = false;
    for (char c : name) {
        if (c == '_') { upper = !out.empty(); continue; }
        out += upper && c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
        upper = false;
    }
    return out;
}

constexpr std::array<string_view, 4> renderer_calls{"invoke", "send", "sendSync", "postMessage"};
constexpr std::array<string_view, 4> main_handlers{"handle", "handleOnce", "on", "once"};
constexpr std::array<string_view, 7> emitters{"emit", "emit_to", "emit_all", "emit_filter", "emit_str", "emitTo", "emit_and_trigger"};
constexpr std::array<string_view, 5> listeners{"listen", "listen_any", "listen_global", "once", "once_any"};
constexpr std::array<string_view, 14> servers{"app", "router", "server", "blueprint", "bp", "routes", "mux", "fastify", "r", "e",
                                              "web", "Router", "engine", "group"};
constexpr std::array<string_view, 16> clients{"axios", "http", "https", "$http", "httpClient", "client", "request", "requests", "ky",
                                              "got", "superagent", "httpx", "session", "reqwest", "Client", "api"};
}

void Boundaries::add(Site site) {
    if (sites.size() == most_sites) complete = false;
    else sites.push_back(std::move(site));
}

void Boundaries::read(int id) {
    const auto& file = map.files()[static_cast<size_t>(id)];
    const string_view text = *file.text, code = file.outline.code;
    const auto& definitions = file.outline.definitions;
    const bool rust = file.language == "rust", js = file.language == "javascript";
    const bool uses_tauri = text.find("__TAURI") != none || text.find("@tauri-apps/") != none;
    auto has = [&](string_view word) { return text.find(word) != none; };
    if (rust && has("command")) {
        const bool imported = has("use tauri::");
        for (size_t i = 0; i < definitions.size(); ++i) {
            const auto& item = definitions[i];
            if (item.kind != "function") continue;
            const auto head = code.substr(item.begin, std::min<size_t>(item.name_at - item.begin, most_arguments));
            if (head.find("tauri::command") == none && (!imported || (head.find("#[command]") == none && head.find("#[command(") == none))) continue;
            add({.protocol = tauri, .key = string(item.name), .method = {}, .place = {id, static_cast<int>(i)}, .line = item.line, .handler = true, .sure = true, .arguments = 0});
        }
        for (string_view macro : {"generate_handler!", "collect_commands!"})
            for (size_t from = code.find(macro); from != none; from = code.find(macro, from + macro.size())) {
                const auto open = skip(code, from + macro.size());
                const auto close = open < code.size() && (code[open] == '[' || code[open] == '(' || code[open] == '{') ? closing(code, open, 65536) : none;
                if (close == none) continue;
                for (size_t i = open + 1, begin = i; i <= close; ++i) {
                    if (name_character(code[i])) continue;
                    // The last name of a path counts, which a comma, a bracket or a type argument comes after.
                    if (i > begin && (code[skip(code, i)] == ',' || skip(code, i) == close || code[i] == '<')) registered.emplace(code.substr(begin, i - begin));
                    begin = i + 1;
                }
            }
    }
    if (rust)
        // Routes as attributes, as in #[get("/users")].
        for (size_t i = 0; i < definitions.size(); ++i) {
            const auto& item = definitions[i];
            if (item.kind != "function") continue;
            const auto head = code.substr(item.begin, std::min<size_t>(item.name_at - item.begin, most_arguments));
            for (size_t at = head.find("#["); at != none; at = head.find("#[", at + 2)) {
                auto begin = at + 2, end = begin;
                while (end < head.size() && name_character(head[end])) ++end;
                if (end == begin || end >= head.size() || head[end] != '(') continue;
                const auto method = verb(head.substr(begin, end - begin));
                if (method.empty()) continue;
                if (auto path = literal(file, item.begin + end + 1); path && path->text.starts_with('/'))
                    add({.protocol = route, .key = normal_route(path->text), .method = method, .place = {id, static_cast<int>(i)}, .line = item.line, .handler = true, .sure = false, .arguments = 0});
            }
        }
    // Other names for invoke in Rust, as in #[wasm_bindgen(js_name = invoke)] fn invoke_args(...).
    std::set<string_view> named_invoke{"invoke"};
    if (rust)
        for (size_t at = code.find("js_name"); at != none; at = code.find("js_name", at + 7)) {
            const auto from = text.find_first_not_of(" =\"", at + 7);
            if (from == none || text.substr(from, 6) != "invoke" || (from + 6 < text.size() && name_character(text[from + 6]))) continue;
            const auto near = code.substr(from, 512);
            auto begin = near.find("fn ");
            if (begin == none) continue;
            begin = skip(near, begin + 3);
            auto end = begin;
            while (end < near.size() && name_character(near[end])) ++end;
            named_invoke.insert(near.substr(begin, end - begin));
        }
    size_t next = 0;    // The first definition that starts after the call.
    for (const auto& call : file.written.empty() ? file.outline.calls : file.written) {
        while (next < definitions.size() && definitions[next].begin <= call.at) ++next;
        const Place around{id, call.owner};
        const auto on = receiver(code, call.at);
        auto site = [&](string_view protocol, bool handler, const Written& key, bool sure) {
            add({.protocol = protocol, .key = key.text, .method = {}, .place = around, .line = call.line, .handler = handler, .sure = sure, .arguments = key.end});
        };
        const auto first = literal(file, call.open + 1);
        const bool fixed = first && first->fixed && !first->text.empty();
        if (js && on == "ipcRenderer" && one_of(call.name, renderer_calls)) {
            if (fixed) site(electron, false, *first, true);
            else ++dynamic;
        } else if (js && on == "ipcMain" && one_of(call.name, main_handlers)) {
            if (fixed) site(electron, true, *first, true);
            else ++dynamic;
        } else if (js && on == "ipcRenderer" && (call.name == "on" || call.name == "once")) {
            if (fixed) site(message, true, *first, true);
            else ++dynamic;
        } else if (js && on == "webContents" && call.name == "send") {
            if (fixed) site(message, false, *first, true);
            else ++dynamic;
        } else if ((js || rust) && named_invoke.contains(call.name)) {
            if (fixed) site(tauri, false, *first, uses_tauri);
            else if (uses_tauri) ++dynamic;
        } else if ((js || rust) && one_of(call.name, emitters)) {
            const bool second = call.name == "emit_to" || call.name == "emitTo";
            const auto close = second ? closing(code, call.open) : none;
            if (second && close != none) {
                const auto parts = split(code.substr(call.open + 1, close - call.open - 1));
                if (parts.size() > 1)
                    if (auto name = literal(file, static_cast<size_t>(parts[1].data() - code.data())); name && name->fixed) site(event, false, *name, false);
            } else if (fixed) site(event, false, *first, false);
        } else if ((js || rust) && one_of(call.name, listeners)) {
            if (fixed) site(event, true, *first, false);
        } else if (first && (first->text.starts_with('/') || first->text.find("://") != none || first->text.starts_with("*/"))) {
            const auto method = verb(call.name);
            const bool decorated = call.at && [&] {
                auto start = call.at;
                while (start && (name_character(code[start - 1]) || code[start - 1] == '.')) --start;
                return start && code[start - 1] == '@';
            }();
            const bool mapping = call.name.ends_with("Mapping") && decorated;
            const bool registers = call.name == "route" || call.name == "HandleFunc" || call.name == "Handle" || call.name == "handle_func" ||
                                   call.name == "add_url_rule" || call.name == "add_api_route" || call.name == "all";
            const auto close = closing(code, call.open);
            Site found{.protocol = route, .key = normal_route(first->text), .method = method, .place = around, .line = call.line, .handler = false, .sure = false, .arguments = first->end};
            if (decorated && (!method.empty() || registers || mapping)) {
                found.handler = true;
                if (mapping) found.method = verb(call.name.substr(0, call.name.size() - 7));
                // The function that the decorator is written on.
                for (auto i = next; i-- > 0 && next - i < 8;)
                    if (definitions[i].kind == "function" && definitions[i].begin <= call.at && call.at < definitions[i].name_at) {
                        found.place = {id, static_cast<int>(i)};
                        break;
                    }
            } else if ((registers && (call.member || !on.empty())) || (!method.empty() && one_of(on, servers))) {
                found.handler = true;
                // The last name in the arguments that is one known function.
                bool named = false;
                if (close != none) {
                    const auto rest = code.substr(call.open + 1, close - call.open - 1);
                    string_view how;
                    for (size_t i = 0; i < rest.size();) {
                        if (!name_character(rest[i])) { ++i; continue; }
                        const auto begin = i;
                        while (i < rest.size() && name_character(rest[i])) ++i;
                        const auto name = rest.substr(begin, i - begin);
                        if (auto word = verb(name); !word.empty()) { how = word; continue; }
                        auto places = map.find(name);
                        std::erase_if(places, [&](Place p) { return map.definition(p)->kind != "function" || !same_family(map.file(p).language, file.language); });
                        if (std::ranges::any_of(places, [&](Place p) { return p.file == id; })) std::erase_if(places, [&](Place p) { return p.file != id; });
                        if (places.size() != 1) continue;
                        found.place = places[0];
                        if (registers) found.method = how;
                        named = true;
                        // Rust writes several of them in one call, as in get(list).post(create).
                        if (registers && rust) add(found);
                    }
                    if (named && registers && rust) continue;
                }
                if (method.empty() && !named) found.method = {};
            } else if (call.name == "fetch" || (!method.empty() && one_of(on, clients)) || (on == "http" && call.name == "NewRequest")) {
                if (call.name == "fetch") {
                    found.method = "GET";
                    if (close != none && split(code.substr(call.open + 1, close - call.open - 1)).size() > 1) {
                        found.method = {};
                        const auto at = code.substr(0, close).find("method", first->end);
                        if (at != none)
                            if (auto value = literal(file, std::min(close, code.find(':', at)) + 1)) found.method = verb(lower(value->text));
                    }
                }
            } else continue;
            add(std::move(found));
        }
    }
}

Boundaries::Boundaries(const CodeMap& map) : map(map) {
    for (size_t i = 0; i < map.files().size(); ++i) read(static_cast<int>(i));
    size_t count = 0, asked = 0;
    for (size_t i = 0; i < sites.size(); ++i) {
        const auto& site = sites[i];
        if (site.protocol == route) {
            if (++(site.handler ? count : asked) > most_routes) {
                complete = false;
                continue;
            }
            if (site.handler) {
                bool based = false;
                const auto parts = path_parts(site.key, based);
                auto last = std::ranges::find_if(parts.rbegin(), parts.rend(), [](const string& part) { return part != "*"; });
                routes[last == parts.rend() ? "" : *last].push_back(i);
            }
        }
        (site.handler ? handlers : uses)[{site.protocol, site.key}].push_back(i);
        at[site.place].push_back(i);
    }
    size_t work = 0;
    for (const auto& [key, all] : uses)
        if (key.first == route)
            for (auto i : all)
                for (const auto& link : route_links(sites[i], work)) {
                    routed[i].push_back(link);
                    routed[static_cast<size_t>(link.handler - sites.data())].push_back(link);
                }
    if (work > most_compared) complete = false;
}

std::vector<Link> Boundaries::resolve(const Site& use) const {
    std::vector<Link> out;
    if (use.protocol != route) {
        // Commands of a plugin are written as plugin:name|command.
        const auto bar = use.key.starts_with("plugin:") ? use.key.find('|') : string::npos;
        auto found = handlers.find({use.protocol, bar == string::npos ? string_view(use.key) : string_view(use.key).substr(bar + 1)});
        if (found == handlers.end()) return out;
        for (auto i : found->second) {
            const auto& handler = sites[i];
            Link link{&use, &handler, use.protocol == event ? 1 : found->second.size(), false, {}};
            if (use.protocol == event) link.reason = "same_event_name";
            else if (link.candidates > 1) link.reason = "ambiguous";
            else if (use.protocol == tauri && !registered.contains(handler.key)) link.reason = "not_registered";
            else if (!use.sure || bar != string::npos) link.reason = "same_key";
            else {
                link.certain = true;
                link.reason = "exact_key";
            }
            out.push_back(link);
        }
        return out;
    }
    auto known = routed.find(static_cast<size_t>(&use - sites.data()));
    return known == routed.end() ? out : known->second;
}

std::vector<Link> Boundaries::route_links(const Site& use, size_t& work) const {
    std::vector<Link> out;
    bool based = false, ignored = false;
    const auto parts = path_parts(use.key, based);
    if (parts.empty() && !based) {
        for (auto i : routes.contains("") ? routes.at("") : std::vector<size_t>{})
            if (sites[i].key == "/") out.push_back({&use, &sites[i], 1, false, "same_route"});
        return out;
    }
    size_t best = 0;
    std::set<size_t> tried;
    std::set<string_view> words(parts.begin(), parts.end());
    words.insert("");
    for (auto word : words) {
        auto entry = routes.find(string(word));
        if (entry == routes.end()) continue;
        for (auto i : entry->second) {
            if (++work > most_compared) return {};
            const auto& handler = sites[i];
            if (!handler.method.empty() && !use.method.empty() && handler.method != use.method) continue;
            const auto wanted = path_parts(handler.key, ignored);
            // The client can have a longer path, when the server adds the handlers under a prefix.
            if (wanted.empty() || wanted.size() > parts.size()) continue;
            const auto more = parts.size() - wanted.size();
            size_t fixed = 0;
            bool same = true;
            for (size_t k = 0; k < wanted.size() && same; ++k) {
                same = wanted[k] == parts[more + k] || wanted[k] == "*" || (parts[more + k] == "*" && k);
                fixed += wanted[k] == parts[more + k] && wanted[k] != "*";
            }
            if (!same || (more && !fixed)) continue;
            // The one with the most fixed parts wins, as in most servers.
            const auto score = 1 + fixed * 2 + (more ? 0 : 100);
            if (score < best) continue;
            if (score > best) out.clear();
            best = score;
            if (tried.insert(i).second) out.push_back({&use, &handler, 1, false, more ? "route_suffix" : "same_route"});
        }
    }
    for (auto& link : out) {
        link.candidates = out.size();
        if (out.size() > 1) link.reason = "ambiguous";
    }
    return out;
}

std::vector<Link> Boundaries::outgoing(Place place) const {
    std::vector<Link> out;
    if (auto found = at.find(place); found != at.end())
        for (auto i : found->second)
            if (!sites[i].handler) for (auto& link : resolve(sites[i])) out.push_back(link);
    return out;
}

std::vector<Link> Boundaries::incoming(Place place) const {
    std::vector<Link> out;
    auto found = at.find(place);
    if (found == at.end()) return out;
    for (auto i : found->second) {
        if (!sites[i].handler) continue;
        auto take = [&](size_t use) {
            for (auto& link : resolve(sites[use])) if (link.handler == &sites[i]) out.push_back(link);
        };
        if (sites[i].protocol != route) {
            if (auto entry = uses.find({sites[i].protocol, sites[i].key}); entry != uses.end()) for (auto use : entry->second) take(use);
            if (sites[i].protocol == tauri)
                for (auto entry = uses.lower_bound({tauri, "plugin:"}); entry != uses.end() && entry->first.first == tauri &&
                                                                        entry->first.second.starts_with("plugin:"); ++entry)
                    if (entry->first.second.ends_with("|" + sites[i].key)) for (auto use : entry->second) take(use);
        } else if (auto known = routed.find(i); known != routed.end()) out.insert(out.end(), known->second.begin(), known->second.end());
    }
    return out;
}

std::vector<Link> Boundaries::keyed(string_view key, std::vector<const Site*>& alone) const {
    std::vector<Link> out;
    const auto path = key.starts_with('/') ? normal_route(key) : string{};
    auto wanted = [&](const Site& site) { return site.protocol == route ? !path.empty() && site.key == path : site.key == key; };
    std::set<const Site*> linked;
    for (const auto& site : sites) {
        if (!wanted(site)) continue;
        if (site.handler) {
            for (auto& link : incoming(site.place)) if (link.handler == &site && linked.insert(link.use).second) out.push_back(link);
        } else
            for (auto& link : resolve(site)) if (linked.insert(link.use).second || link.candidates > 1 || site.protocol == event) out.push_back(link);
    }
    std::ranges::sort(out, {}, [](const Link& link) { return std::pair(link.use, link.handler); });
    out.erase(std::unique(out.begin(), out.end(), [](const Link& a, const Link& b) { return a.use == b.use && a.handler == b.handler; }), out.end());
    std::set<const Site*> paired;
    for (const auto& link : out) { paired.insert(link.use); paired.insert(link.handler); }
    for (const auto& site : sites) if (wanted(site) && !paired.contains(&site)) alone.push_back(&site);
    return out;
}

json::object Boundaries::arguments(const Link& link) const {
    if (link.use->protocol != tauri || !link.use->arguments || link.handler->place.item < 0) return {};
    const auto& target = map.file(link.handler->place);
    const auto& item = *map.definition(link.handler->place);
    const string_view code = target.outline.code;
    const auto open = code.find('(', item.name_at);
    const auto close = open == none ? none : closing(code, open);
    if (close == none) return {};
    // Tauri expects camelCase unless the command says otherwise. The name of the case is inside of a text.
    const auto head = string_view(*target.text).substr(item.begin, item.name_at - item.begin);
    const auto renamed = head.find("rename_all");
    const bool snake = renamed != none && head.substr(renamed, 40).find("snake_case") != none;
    std::map<string, bool> wanted;      // Whether each one is needed.
    for (auto part : split(code.substr(open + 1, close - open - 1))) {
        const auto colon = part.find(':');
        if (colon == none) continue;
        auto name = part.substr(0, colon);
        while (!name.empty() && space(name.back())) name.remove_suffix(1);
        if (auto gap = name.find_last_of(" \t\n"); gap != none) name.remove_prefix(gap + 1);
        const auto type = part.substr(colon + 1);
        bool given = false;     // Tauri itself fills these in.
        for (string_view known : {"State<", "AppHandle", "Window", "Webview", "ipc::Request", "CommandScope<", "GlobalScope<"})
            given |= type.find(known) != none;
        if (!given) wanted[snake ? string(name) : camel(name)] = type.find("Option<") == none;
    }
    const auto& source = map.file(link.use->place);
    const string_view client = source.outline.code;
    if (source.language != "javascript") return {};
    std::set<string> sent;
    if (auto comma = skip(client, link.use->arguments); comma < client.size() && client[comma] == ',') {
        const auto begin = skip(client, comma + 1);
        if (begin < client.size() && client[begin] == '{') {
            const auto end = closing(client, begin);
            if (end == none) return {};
            for (auto part : split(client.substr(begin + 1, end - begin - 1))) {
                auto stop = size_t{0};
                while (stop < part.size() && name_character(part[stop])) ++stop;
                const auto after = skip(part, stop);
                if (stop && (after == part.size() || part[after] == ':')) sent.emplace(part.substr(0, stop));
                else if (part[0] == '"' || part[0] == '\'') {
                    auto name = literal(source, static_cast<size_t>(part.data() - client.data()));
                    if (!name) return {};
                    sent.insert(name->text);
                } else return {};       // Spread or computed.
            }
        } else if (begin < client.size() && client[begin] != ')') return {};
    }
    json::array matched, missing, unknown;
    for (const auto& [name, needed] : wanted) {
        if (sent.contains(name)) matched.emplace_back(name);
        else if (needed) missing.emplace_back(name);
    }
    for (const auto& name : sent) if (!wanted.contains(name)) unknown.emplace_back(name);
    json::object out{{"matched", std::move(matched)}};
    if (!missing.empty()) out["missing"] = std::move(missing);
    if (!unknown.empty()) out["unknown"] = std::move(unknown);
    return out;
}
}
