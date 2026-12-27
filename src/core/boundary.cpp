#include "core/boundary.hpp"

#include <algorithm>
#include <array>

namespace lore {
namespace {
constexpr size_t most_sites = 32768, most_routes = 2048, most_key = 256, most_arguments = 4096, most_parts = 24;
constexpr size_t most_compared = 500000;     // Pairs of routes.
constexpr size_t most_links = 2048;          // Links in one answer.
constexpr auto none = string_view::npos;

constexpr string_view tauri = "tauri_command", electron = "electron_ipc", electron_send = "electron_send", message = "electron_message", event = "event", route = "http_route";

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

// Where the bracket at `open` closes, or none within the limit. Shape does this for many places in one file.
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
    const string_view text = *file.text;
    const auto& all = file.outline.literals;
    at = skip(file.outline.code, at);
    for (int letters = 0; letters < 2 && at < text.size() && ((text[at] | 32) == 'f' || (text[at] | 32) == 'r' || (text[at] | 32) == 'b'); ++at, ++letters)
        formatted |= (text[at] | 32) == 'f' && file.language == "python";
    if (at >= text.size() || (text[at] != '"' && text[at] != '\'' && text[at] != '`')) return {};
    auto piece = std::ranges::lower_bound(all, at + 1, {}, &Literal::begin);
    if (piece == all.end() || piece->begin != at + 1) return {};
    Written out;
    for (;;) {
        const auto part = text.substr(piece->begin, piece->end - piece->begin);
        if (part.size() > 4 * most_key || part.find_first_of("\n\\") != none) return {};
        for (size_t i = 0; i < part.size(); ++i) {
            if (!formatted || part[i] != '{') { out.text += part[i]; continue; }
            i = closing(part, i);
            if (i == none) return {};
            out.text += '*';
            out.fixed = false;
        }
        if (out.text.size() > most_key) return {};
        if (piece->next < 0) break;
        out.text += '*';
        out.fixed = false;
        piece = all.begin() + piece->next;
    }
    if (piece->end >= text.size() || text[piece->end] != text[at]) return {};
    out.end = piece->end + 1;
    return out;
}

// Whether the argument that ends there has nothing after it, as `+ name` or `[0]`.
bool whole(string_view code, size_t end) {
    end = skip(code, end);
    return end < code.size() && (code[end] == ',' || code[end] == ')');
}

// What is read of a file once, so that places inside each other do not cause it to be read again for each.
class Shape {
    std::vector<uint32_t> ends;     // For each opening bracket, where it closes, or 0.
    std::vector<bool> text;         // Whether the place can be text between the tags of a component.
public:
    explicit Shape(const CodeFile& file) : ends(file.outline.code.size()) {
        const string_view code = file.outline.code;
        const bool js = file.language == "javascript";
        // Files that have code only inside of a tag.
        const bool page = file.path.ends_with(".vue") || file.path.ends_with(".svelte");
        if (js) text.resize(code.size());
        std::vector<uint32_t> open;
        // Text between tags cannot hold a brace, and its other brackets need not match. So only braces count: a tag
        // that starts before a place, and not inside of braces that end before it, can be around the place.
        std::vector<bool> tags{false};
        for (size_t i = 0; i < code.size(); ++i) {
            const char c = code[i];
            if (js && c == '<' && tag(code, i)) {
                if (page && code.substr(i + 1, 6) == "script") tags = {false};
                else tags.back() = true;
            }
            if (js) text[i] = tags.back();
            if (c == '(' || c == '[' || c == '{') open.push_back(static_cast<uint32_t>(i));
            if ((c == ')' || c == ']' || c == '}') && !open.empty()) {
                ends[open.back()] = static_cast<uint32_t>(i);
                open.pop_back();
            }
            if (c == '{') tags.push_back(false);
            if (c == '}' && tags.size() > 1) {
                // An apostrophe in the text can hide the brace that belongs to this one.
                const bool inner = tags.back();
                tags.pop_back();
                if (inner) tags.back() = true;
            }
        }
    }
    static bool tag(string_view code, size_t at) {
        const char next = at + 1 < code.size() ? code[at + 1] : ' ';
        // A name before it makes it the start of type arguments, or a comparison.
        return (next == '>' || next == '/' || name_character(next)) &&
               (!at || !name_character(code[at - 1]) || code.substr(0, at).ends_with("return"));
    }
    size_t end(size_t open, size_t limit = none) const { return ends[open] && ends[open] - open < limit ? ends[open] : none; }
    bool markup(size_t at) const { return at < text.size() && text[at]; }

    // Where the second argument starts, or none. Jumps over brackets in the first one.
    size_t second(string_view code, size_t open) const {
        const auto close = end(open);
        if (close == none) return none;
        for (size_t i = open + 1; i < close; ++i) {
            if (ends[i]) i = ends[i];
            else if (code[i] == ',') return (i = skip(code, i + 1)) < close ? i : none;
        }
        return none;
    }

    // Where the next comma after `at` is that is not inside of brackets, or `close`.
    size_t comma(string_view code, size_t at, size_t close) const {
        for (; at < close && code[at] != ','; ++at) if (ends[at]) at = ends[at];
        return std::min(at, close);
    }
};

// Whether a name stands alone, and not after a dot as in `other.name`.
bool alone(string_view code, size_t at) {
    while (at && space(code[at - 1])) --at;
    return !at || code[at - 1] != '.';
}

// The names that a JavaScript file imports from Tauri and Electron under their own name.
class Imports {
    struct Import {
        size_t at;          // Of the name in the import.
        string module;
        bool all;           // Stands for the whole module, as in `import * as core from`.
        bool sure = true;   // Whether the name cannot mean anything else in this file.
    };
    std::map<string_view, Import> names;
    const CodeFile& file;
    const string_view code;

    size_t word_end(size_t at) const {
        while (at < code.size() && name_character(code[at])) ++at;
        return at;
    }
    string_view word(size_t at) const { return code.substr(at, word_end(at) - at); }

    using Found = std::vector<std::pair<size_t, bool>>;
    // Reads `{ one, two as three }`. Only names that stay the same are used.
    size_t listed(const Shape& shape, size_t open, Found& found) const {
        const auto close = shape.end(open);
        if (close == none) return none;
        for (size_t i = skip(code, open + 1); i < close;) {
            const auto end = word_end(i), after = skip(code, end);
            if (end > i && (code[after] == ',' || after == close)) found.push_back({i, false});
            while (i < close && code[i] != ',') ++i;
            i = skip(code, i + 1);
        }
        return skip(code, close + 1);
    }

    void add(const Found& found, size_t module) {
        const auto name = module == none ? std::nullopt : literal(file, module);
        if (!name || !name->fixed || !(name->text.starts_with("@tauri-apps/") || name->text == "electron" || name->text.starts_with("electron/"))) return;
        for (auto [at, all] : found)
            if (auto [entry, added] = names.try_emplace(word(at), Import{at, name->text, all}); !added) entry->second.sure = false;
    }

    // `import { a }, * as b from "module"` from the word after `import`.
    void imported(const Shape& shape, size_t at) {
        Found found;
        while (at < code.size()) {
            if (code[at] == '{') at = listed(shape, at, found);
            else if (code[at] == '*') {
                at = skip(code, at + 1);
                if (word(at) != "as") return;
                at = skip(code, at + 2);
                found.push_back({at, true});
                at = skip(code, word_end(at));
            } else if (const auto end = word_end(at); end > at) at = skip(code, end);
            else return;
            if (at == none || at >= code.size()) return;
            if (code[at] != ',') break;
            at = skip(code, at + 1);
        }
        if (at < code.size() && word(at) == "from") add(found, at + 4);
    }

    // `const { a } = require("module")` or `= await import("module")` from the word after `const`.
    void required(const Shape& shape, size_t at) {
        Found found;
        if (at >= code.size()) return;
        if (code[at] == '{') at = listed(shape, at, found);
        else {
            found.push_back({at, true});
            at = skip(code, word_end(at));
        }
        if (at == none || at >= code.size() || code[at] != '=') return;
        at = skip(code, at + 1);
        if (word(at) == "await") at = skip(code, at + 5);
        const auto call = word(at);
        at = skip(code, at + call.size());
        if ((call != "require" && call != "import") || at >= code.size() || code[at] != '(') return;
        const auto close = shape.end(at);
        const auto name = literal(file, at + 1);
        if (!name || close == none || skip(code, name->end) != close) return;
        // Not a part of the module, as in `require("module").other`.
        const auto after = skip(code, close + 1);
        if (after == code.size() || (code[after] != '.' && code[after] != '[' && code[after] != '(' && code[after] != '?')) add(found, at + 1);
    }

    // Whether the name between `at` and `end` is only used here, and not given another meaning, such as a parameter.
    bool used(size_t at, size_t end) const {
        auto before = at;
        while (before && space(code[before - 1])) --before;
        const auto prior = code.substr(0, before);
        if (prior.ends_with('.')) return !prior.ends_with("..");
        const auto next = skip(code, end);
        if (next >= code.size()) return false;
        if (code[next] == '.' || code.substr(next, 2) == "?.") return true;
        return (code[next] == '(' || code[next] == '<') && !prior.ends_with("function") && !prior.ends_with('*');
    }

public:
    Imports(const CodeFile& file, const Shape& shape) : file(file), code(file.outline.code) {
        for (size_t i = 0; i < code.size();) {
            if (!name_character(code[i])) {
                const auto close = shape.end(i);
                i = close == none ? i + 1 : close + 1;
                continue;
            }
            const auto begin = i;
            i = word_end(i);
            const auto name = code.substr(begin, i - begin);
            const bool declares = name == "const" || name == "let" || name == "var";
            if ((name != "import" && !declares) || shape.markup(begin)) continue;
            auto start = begin;
            while (start && (code[start - 1] == ' ' || code[start - 1] == '\t')) --start;
            if (start && code[start - 1] != '\n' && code[start - 1] != ';' && code[start - 1] != '}') continue;
            if (declares) required(shape, skip(code, i));
            else imported(shape, skip(code, i));
        }
        if (names.empty()) return;
        for (size_t i = 0; i < code.size(); ++i) {
            if (!name_character(code[i])) continue;
            const auto end = word_end(i);
            if (auto known = names.find(code.substr(i, end - i)); known != names.end() && known->second.at != i && !used(i, end)) known->second.sure = false;
            i = end;
        }
    }
    // Whether the name at `at` is certain to come from this module, or to be all of it.
    bool from(string_view name, size_t at, string_view module, bool all = false) const {
        const auto known = names.find(name);
        return known != names.end() && known->second.sure && known->second.all == all && known->second.module.starts_with(module) && alone(code, at);
    }
};

// Whether `use tauri::...;` brings in the attribute `command`.
bool imports_command(string_view code) {
    constexpr string_view start = "use tauri::";
    for (size_t at = code.find(start); at != none; at = code.find(start, at + start.size())) {
        auto names = code.substr(at + start.size() - 1, 1024);
        names = names.substr(0, names.find(';'));
        for (size_t i = names.find_first_of("c*"); i != none; i = names.find_first_of("c*", i + 1)) {
            const size_t size = names[i] == '*' ? 1 : 7;
            if (size > 1 && names.substr(i, size) != "command") continue;
            auto before = i;
            while (before && space(names[before - 1])) --before;
            const auto after = skip(names, i + size);
            // Not from a module inside of it, as in `tauri::menu::*`.
            if ((before == 1 || names[before - 1] == '{' || names[before - 1] == ',') && (after == names.size() || names[after] == ',' || names[after] == '}')) return true;
        }
    }
    return false;
}

// Whether the text in front of a function has the attribute of Tauri, and not that of another library.
bool commanded(string_view head, bool imported) {
    constexpr string_view name = "tauri::command";
    for (size_t at = head.find(name); at != none; at = head.find(name, at + 1))
        if ((!at || !name_character(head[at - 1])) && (at + name.size() == head.size() || !name_character(head[at + name.size()]))) return true;
    return imported && (head.find("#[command]") != none || head.find("#[command(") != none);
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

// The command that a client asks for. Those of a plugin are written as plugin:name|command.
string_view command(const Site& site) {
    const string_view key = site.key;
    const auto bar = !site.handler && site.protocol == tauri && key.starts_with("plugin:") ? key.find('|') : none;
    return bar == none ? key : key.substr(bar + 1);
}

string_view verb(string_view name) {
    static constexpr std::array<std::pair<string_view, string_view>, 7> verbs{{{"get", "GET"}, {"post", "POST"}, {"put", "PUT"},
        {"patch", "PATCH"}, {"delete", "DELETE"}, {"head", "HEAD"}, {"options", "OPTIONS"}}};
    for (auto [word, method] : verbs)
        if (name.size() == word.size() && (name[0] | 32) == word[0] && name.substr(1) == word.substr(1)) return method;
    return {};
}

// The method in the options of fetch, which is GET when they have none. Empty when they do not say it as a text, or can
// have it in a part that is not written there.
string_view fetch_method(const CodeFile& file, const Shape& shape, size_t open) {
    const string_view code = file.outline.code;
    const auto close = code[open] == '{' ? shape.end(open) : none;
    if (close == none) return {};
    string_view method = "GET";
    for (auto at = skip(code, open + 1); at < close; at = skip(code, shape.comma(code, at, close) + 1)) {
        string_view name;
        if (code[at] == '"' || code[at] == '\'') {
            const auto key = literal(file, at);
            if (!key) return {};
            name = string_view(*file.text).substr(at + 1, key->end - at - 2);
            at = key->end;
        } else {
            const auto begin = at;
            while (name_character(code[at])) ++at;
            name = code.substr(begin, at - begin);
        }
        at = skip(code, at);
        // A spread, a computed key, or `get method() {}`.
        if (name.empty() || name_character(code[at])) return {};
        if (name != "method") continue;
        const auto value = code[at] == ':' ? literal(file, at + 1) : std::nullopt;
        if (!value) return {};
        at = skip(code, value->end);
        if (at != close && code[at] != ',' && code.substr(at, 3) != "as ") return {};
        method = verb(lower(value->text));
        if (method.empty()) return {};
    }
    return method;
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

// What answers `invoke` in Electron does not hear `send`, and the other way around.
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

// The one function with this name that code of this file can mean.
std::optional<Place> Boundaries::function(string_view name, int file) {
    const auto language = map.files()[static_cast<size_t>(file)].language;
    auto [entry, added] = functions.try_emplace({name, language});
    auto& places = entry->second;
    if (added) {
        places = map.find(name);
        std::erase_if(places, [&](Place p) { return map.definition(p)->kind != "function" || !same_family(map.file(p).language, language); });
    }
    const auto here = std::ranges::equal_range(places, file, {}, &Place::file);
    if (here.empty() ? places.size() != 1 : here.size() != 1) return {};
    return here.empty() ? places[0] : here.front();
}

void Boundaries::read(int id) {
    const auto& file = map.files()[static_cast<size_t>(id)];
    const string_view text = *file.text, code = file.outline.code;
    const auto& definitions = file.outline.definitions;
    const bool rust = file.language == "rust", js = file.language == "javascript";
    auto has = [&](string_view word) { return text.find(word) != none; };
    const bool uses_tauri = has("__TAURI") || has("@tauri-apps/");
    std::optional<Shape> read_shape;
    auto shape = [&]() -> const Shape& {
        if (!read_shape) read_shape.emplace(file);
        return *read_shape;
    };
    if (rust && has("command")) {
        const bool imported = imports_command(code);
        for (size_t i = 0; i < definitions.size(); ++i) {
            const auto& item = definitions[i];
            if (item.kind != "function") continue;
            const auto head = code.substr(item.begin, std::min<size_t>(item.name_at - item.begin, most_arguments));
            if (!commanded(head, imported)) continue;
            add({.protocol = tauri, .key = string(item.name), .method = {}, .place = {id, static_cast<int>(i)}, .line = item.line, .handler = true, .sure = true, .arguments = 0});
        }
    }
    if (rust)
        for (string_view macro : {"generate_handler!", "collect_commands!"})
            for (size_t from = code.find(macro); from != none; from = code.find(macro, from)) {
                const auto open = skip(code, from += macro.size());
                const auto close = open < code.size() ? shape().end(open) : none;
                if (close == none) continue;
                for (size_t i = open + 1, begin = i; i <= close; ++i) {
                    if (name_character(code[i])) continue;
                    // The last name of a path counts, which a comma, a bracket or a type argument comes after.
                    if (const auto after = skip(code, i); i > begin && (code[after] == ',' || after == close || code[i] == '<' || code.substr(after, 3) == "::<"))
                        registered.emplace(code.substr(begin, i - begin));
                    begin = i + 1;
                }
                from = close;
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
    std::optional<Imports> imports;
    if (js && (has("@tauri-apps/") || has("electron"))) imports.emplace(file, shape());
    // Each name in this file that is one known function, with the name of an HTTP method before it.
    struct Known { uint32_t at, verb_at; string_view verb; Place place; };
    std::optional<std::vector<Known>> known;
    auto known_between = [&](size_t from, size_t to) {
        if (!known) {
            known.emplace();
            uint32_t last = 0;
            string_view method;
            for (size_t i = 0; i < code.size(); ++i) {
                if (!name_character(code[i])) continue;
                const auto begin = i;
                while (i < code.size() && name_character(code[i])) ++i;
                const auto name = code.substr(begin, i - begin);
                if (const auto found = verb(name); !found.empty()) {
                    last = static_cast<uint32_t>(begin);
                    method = found;
                } else if (const auto answers = function(name, id)) known->push_back({static_cast<uint32_t>(begin), last, method, *answers});
            }
        }
        const auto first = std::ranges::lower_bound(*known, from, {}, &Known::at);
        return std::ranges::subrange(first, std::ranges::lower_bound(first, known->end(), to, {}, &Known::at));
    };
    size_t next = 0;    // The first definition that starts after the call.
    for (const auto& call : file.with_arguments()) {
        if (!call.open) continue;       // A key read from another place would be one of something else.
        if (sites.size() == most_sites) {
            complete = false;
            return;
        }
        while (next < definitions.size() && definitions[next].begin <= call.at) ++next;
        const Place around{id, call.owner};
        const auto on = receiver(code, call.at);
        auto site = [&](string_view protocol, bool handler, const Written& key, bool sure) {
            add({.protocol = protocol, .key = key.text, .method = {}, .place = around, .line = call.line, .handler = handler, .sure = sure, .arguments = key.end});
        };
        const auto first = literal(file, call.open + 1);
        const bool fixed = first && first->fixed && !first->text.empty() && whole(code, first->end);
        // Whether the object in front of the call is the one that Electron exports under this name.
        auto electron_object = [&] {
            return imports && !shape().markup(call.at) && imports->from(on, static_cast<size_t>(on.data() - code.data()), "electron");
        };
        if (js && on == "ipcRenderer" && one_of(call.name, renderer_calls)) {
            if (fixed) site(call.name == "invoke" ? electron : electron_send, false, *first, electron_object());
            else ++dynamic;
        } else if (js && on == "ipcMain" && one_of(call.name, main_handlers)) {
            if (fixed) site(call.name.starts_with("handle") ? electron : electron_send, true, *first, electron_object());
            else ++dynamic;
        } else if (js && on == "ipcRenderer" && (call.name == "on" || call.name == "once")) {
            if (fixed) site(message, true, *first, electron_object());
            else ++dynamic;
        } else if (js && on == "webContents" && call.name == "send") {
            // Any object can have this property.
            if (fixed) site(message, false, *first, false);
            else ++dynamic;
        } else if ((js || rust) && named_invoke.contains(call.name)) {
            auto sure = [&] {
                if (!imports || shape().markup(call.at)) return false;
                if (alone(code, call.at)) return imports->from(call.name, call.at, "@tauri-apps/");
                return !on.empty() && imports->from(on, static_cast<size_t>(on.data() - code.data()), "@tauri-apps/", true);
            };
            if (fixed) site(tauri, false, *first, sure());
            else if (uses_tauri) ++dynamic;
        } else if ((js || rust) && one_of(call.name, emitters)) {
            if (call.name == "emit_to" || call.name == "emitTo") {
                const auto at = shape().second(code, call.open);
                if (at != none)
                    if (auto name = literal(file, at); name && name->fixed && whole(code, name->end)) site(event, false, *name, false);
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
            const auto close = shape().end(call.open, most_arguments);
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
                    for (const auto& item : known_between(call.open, close)) {
                        found.place = item.place;
                        if (registers) found.method = item.verb_at > call.open ? item.verb : string_view{};
                        named = true;
                        // Rust writes several of them in one call, as in get(list).post(create).
                        if (registers && rust) add(found);
                        if (sites.size() == most_sites) break;
                    }
                    if (named && registers && rust) continue;
                }
                if (method.empty() && !named) found.method = {};
            } else if (call.name == "fetch" || (!method.empty() && one_of(on, clients)) || (on == "http" && call.name == "NewRequest")) {
                if (call.name == "fetch") {
                    found.method = "GET";
                    if (const auto more = shape().second(code, call.open); more != none) found.method = fetch_method(file, shape(), more);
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
        (site.handler ? handlers : uses)[{site.protocol, command(site)}].push_back(i);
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
    all_read = complete && !map.gaps.contains("extraction_limit");
}

Link Boundaries::pair(const Site& use, const Site& handler, size_t candidates) const {
    Link link{&use, &handler, use.protocol == event ? 1 : candidates, false, {}};
    if (use.protocol == event) link.reason = "same_event_name";
    else if (link.candidates > 1) link.reason = "ambiguous";
    else if (use.protocol == tauri && !registered.contains(handler.key)) link.reason = "not_registered";
    else if (!use.sure || !handler.sure || use.key != handler.key) link.reason = "same_key";
    else if (!all_read) link.reason = "incomplete_extraction";     // Another one can be in what was not read.
    else {
        link.certain = true;
        link.reason = "exact_key";
    }
    return link;
}

bool Boundaries::links(size_t id, std::vector<Link>& out) const {
    const auto& site = sites[id];
    auto take = [&](const Link& link) {
        if (out.size() == most_links) return complete = false;
        out.push_back(link);
        return true;
    };
    if (site.protocol == route) {
        const auto known = routed.find(id);
        return known == routed.end() || std::ranges::all_of(known->second, take);
    }
    const std::pair key{site.protocol, command(site)};
    const auto answers = handlers.find(key), asks = uses.find(key);
    if (answers == handlers.end() || asks == uses.end()) return true;
    const auto count = answers->second.size();
    return std::ranges::all_of(site.handler ? asks->second : answers->second, [&](size_t other) {
        return take(site.handler ? pair(sites[other], site, count) : pair(site, sites[other], count));
    });
}

std::vector<Link> Boundaries::route_links(const Site& use, size_t& work) const {
    std::vector<Link> out;
    bool based = false, ignored = false;
    const auto parts = path_parts(use.key, based);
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
            if (wanted.size() > parts.size()) continue;
            // The root is only the same as the root.
            if (wanted.empty() && (based || !parts.empty() || handler.key != "/")) continue;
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

std::vector<Link> Boundaries::around(Place place, bool handler) const {
    std::vector<Link> out;
    if (auto found = at.find(place); found != at.end())
        for (auto i : found->second)
            if (sites[i].handler == handler && !links(i, out)) break;
    return out;
}

std::vector<Link> Boundaries::keyed(string_view key, std::vector<const Site*>& alone) const {
    std::vector<Link> out;
    const auto path = key.starts_with('/') ? normal_route(key) : string{};
    bool more = true;
    for (size_t i = 0; i < sites.size(); ++i) {
        const auto& site = sites[i];
        if (site.protocol == route ? path.empty() || site.key != path : site.key != key) continue;
        const std::pair answer{site.protocol, command(site)};
        if (site.protocol == route ? !routed.contains(i) : !(site.handler ? uses : handlers).contains(answer)) alone.push_back(&site);
        else if (more) more = links(i, out);
    }
    std::ranges::sort(out, {}, [](const Link& link) { return std::pair(link.use, link.handler); });
    out.erase(std::unique(out.begin(), out.end(), [](const Link& a, const Link& b) { return a.use == b.use && a.handler == b.handler; }), out.end());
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
    const auto head = string_view(*target.text).substr(item.begin, std::min(item.name_at - item.begin, most_arguments));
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
