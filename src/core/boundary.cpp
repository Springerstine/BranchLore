#include "core/boundary.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <set>
#include <tuple>

namespace lore {
namespace {
constexpr size_t most_sites = 32768, most_routes = 2048, most_key = 256, most_arguments = 4096;
constexpr size_t most_compared = 500000;     // Pairs of routes.
constexpr size_t most_links = 2048;          // Links in one answer.
constexpr auto none = string_view::npos;

constexpr string_view tauri = "tauri_command", electron = "electron_ipc", electron_send = "electron_send", message = "electron_message", event = "event", route = "http_route";

thread_local ImpactScan impact_counts;

void step(size_t n = 1) { impact_counts.steps += n; }

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
size_t skip(string_view code, size_t at) {
    while (at < code.size() && space(code[at])) {
        step();
        ++at;
    }
    return at;
}

template <size_t N> bool one_of(string_view name, const std::array<string_view, N>& names) {
    return std::ranges::find(names, name) != names.end();
}

string_view word(string_view code, size_t at) {
    auto end = std::min(at, code.size());
    const auto begin = end;
    while (end < code.size() && name_character(code[end])) ++end;
    return code.substr(begin, end - begin);
}
string_view word_before(string_view code, size_t end) {
    auto begin = end;
    while (begin && name_character(code[begin - 1])) {
        step();
        --begin;
    }
    return code.substr(begin, end - begin);
}
size_t skip_back(string_view code, size_t end) {
    while (end && space(code[end - 1])) {
        step();
        --end;
    }
    return end;
}

// Where what is in front of the dot at the end of `code` ends, as `http` in `http.` or `ipc` in `ipc ?.`, or none.
size_t before_dot(string_view code, size_t end) {
    end = skip_back(code, end);
    if (!end || code[end - 1] != '.') return none;
    if (--end && code[end - 1] == '.') return none;     // Three of them, or a range.
    end = skip_back(code, end);
    if (end && (code[end - 1] == '?' || code[end - 1] == '!')) --end;
    return skip_back(code, end);
}

// The name before the last dot or colons in front of a call, as `http` in `http.get(`. The dot can be on another line.
// A call written as ipcMain['on']( starts at the `[`, and the object is the name in front of it.
string_view receiver(string_view code, size_t at) {
    if (at < code.size() && code[at] == '[') {
        auto end = skip_back(code, at);
        if (end >= 2 && code[end - 1] == '.' && code[end - 2] == '?') end = skip_back(code, end - 2);
        return word_before(code, end);
    }
    if (at > 1 && code[at - 1] == ':' && code[at - 2] == ':') return word_before(code, at - 2);
    const auto end = before_dot(code, at);
    return end == none ? string_view{} : word_before(code, end);
}

// Where the bracket at `open` closes, or none within the limit. Shape does this for many places in one file.
size_t closing(string_view code, size_t open, size_t limit = most_arguments) {
    int depth = 0;
    for (size_t i = open; i < code.size() && i - open < limit; ++i) {
        step();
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
public:
    explicit Shape(const CodeFile& file) : ends(file.outline.code.size()) {
        const string_view code = file.outline.code;
        std::vector<uint32_t> open;
        for (size_t i = 0; i < code.size(); ++i) {
            step();
            const char c = code[i];
            if (c == '(' || c == '[' || c == '{') open.push_back(static_cast<uint32_t>(i));
            if ((c == ')' || c == ']' || c == '}') && !open.empty()) {
                ends[open.back()] = static_cast<uint32_t>(i);
                open.pop_back();
            }
        }
    }
    size_t end(size_t open, size_t limit = none) const { return ends[open] && ends[open] - open < limit ? ends[open] : none; }

    // Where the argument after the one that `at` is in starts, or none. Jumps over brackets in that one.
    size_t after(string_view code, size_t open, size_t at) const {
        const auto close = end(open);
        if (close == none) return none;
        at = skip(code, comma(code, at, close) + 1);
        return at < close ? at : none;
    }
    size_t second(string_view code, size_t open) const { return after(code, open, open + 1); }
    size_t last(string_view code, size_t open) const {
        size_t found = skip(code, open + 1);
        for (auto at = found; at != none; at = after(code, open, at)) found = at;
        return found;
    }

    // Where the next comma after `at` is that is not inside of brackets, or `close`.
    size_t comma(string_view code, size_t at, size_t close) const {
        for (; at < close && code[at] != ','; ++at) {
            step();
            if (ends[at]) at = ends[at];
        }
        return std::min(at, close);
    }
};

// Whether a text of the file is the name of this module or of one inside of it.
bool imports(const CodeFile& file, string_view module) {
    const string_view text = *file.text;
    return std::ranges::any_of(file.outline.literals, [&](const Literal& part) {
        const auto name = text.substr(part.begin, part.end - part.begin);
        return name.starts_with(module) && (name.size() == module.size() || name[module.size()] == '/');
    });
}

// Each place of a name in the code of a file, up to the first for which `found` is true.
bool any_word(string_view code, string_view name, auto found) {
    for (auto at = code.find(name); at != none; at = code.find(name, at + name.size()))
        if ((!at || !name_character(code[at - 1])) && (at + name.size() == code.size() || !name_character(code[at + name.size()])) && found(at)) return true;
    return false;
}

// The other names that a JavaScript file gives to what it uses of Electron and Tauri, as in `bus = win.webContents.ipc`,
// `{ ipcMain: bus } = electron` or `{ invoke as call }`. Each one counts in all of the file.
std::map<string_view, string_view> other_names(string_view code) {
    constexpr size_t most = 512;    // Characters of one statement.
    std::map<string_view, string_view> out;
    for (string_view known : {"ipcMain", "ipcRenderer", "webContents", "ipc", "invoke"})
        any_word(code, known, [&](size_t at) {
            auto add = [&](string_view name) { if (!name.empty() && name != known) out.try_emplace(name, known); };
            const auto next = skip(code, at + known.size());
            const char sign = next < code.size() ? code[next] : ';';
            if (sign == ':') {
                const auto name = word(code, skip(code, next + 1));
                const auto rest = code.substr(next, most);
                if (const auto close = rest.find('}'); close != none)
                    if (const auto after = skip(rest, close + 1); after + 1 < rest.size() && rest[after] == '=' && rest[after + 1] != '=') add(name);
                return false;
            }
            if (word(code, next) == "as") add(word(code, skip(code, next + 2)));
            if (sign == '.' || sign == '(' || sign == '[' || sign == '<' || sign == '=' || code.substr(next, 2) == "?.") return false;
            // Back over what it is a part of, up to the sign that gives it to a name.
            const auto least = at > most ? at - most : 0;
            auto from = skip_back(code, at);
            for (auto end = before_dot(code, from); end != none && end > least; end = before_dot(code, from)) {
                for (int depth = 0; end > least && (depth || code[end - 1] == ')' || code[end - 1] == ']'); --end) {
                    step();
                    if (code[end - 1] == ')' || code[end - 1] == ']') ++depth;
                    if (code[end - 1] == '(' || code[end - 1] == '[') --depth;
                }
                from = skip_back(code, end - word_before(code, end).size());
            }
            if (word_before(code, from) == "await") from = skip_back(code, from - 5);
            if (from < 2 || code[from - 1] != '=' || string_view("=!<>+-*/%&|^?").find(code[from - 2]) != none) return false;
            auto end = skip_back(code, from - 1);
            auto name = word_before(code, end);
            // With a type, as in `bus: Electron.IpcMain = `.
            auto start = end - name.size();
            while (start && (code[start - 1] == '.' || name_character(code[start - 1])) && end - start < most) --start;
            if (const auto colon = skip_back(code, start); colon && code[colon - 1] == ':') name = word_before(code, skip_back(code, colon - 1));
            add(name);
            return false;
        });
    return out;
}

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
    if (imported && (head.find("#[command]") != none || head.find("#[command(") != none)) return true;
    // Inside the crate that owns the attribute, Tauri writes #[command(root = "crate")].
    for (size_t at = head.find("#[command("); at != none; at = head.find("#[command(", at + 1)) {
        const auto rest = head.substr(at + 10);
        const auto args = rest.substr(0, rest.find(')'));
        for (size_t i = args.find("root"); i != none; i = args.find("root", i + 4)) {
            if (i && name_character(args[i - 1])) continue;
            const auto after = skip(args, i + 4);
            if (after < args.size() && args[after] == '=') return true;
        }
    }
    return false;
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
    while (!path.empty()) {     // A key is short, so there is no need for another limit.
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

// The plugin in plugin:name|command, or empty when the key is not that form.
string_view plugin_of(string_view key) {
    if (!key.starts_with("plugin:")) return {};
    const auto bar = key.find('|');
    return bar == none || bar == 7 ? string_view{} : key.substr(7, bar - 7);
}

// The plugin named by Builder ... new("name") at `at`, or empty. `at` moves to the end of this scan, so a file is
// read once even when many builders are written. The scan of one builder is bounded.
string plugin_named(const CodeFile& file, size_t& at) {
    const string_view code = file.outline.code;
    auto i = at + string_view("Builder").size();
    const auto stop = std::min(code.size(), i + most_arguments);
    auto angles = [&] {
        if (i >= stop || code[i] != '<') return;
        int depth = 0;
        for (; i < stop; ++i) {
            step();
            if (code[i] == '<') ++depth;
            if (code[i] == '>' && !--depth) { ++i; break; }
        }
    };
    angles();
    i = skip(code, i);
    if (code.substr(i, 2) == "::") {
        i = skip(code, i + 2);
        angles();
        i = skip(code, i);
        if (code.substr(i, 2) == "::") i = skip(code, i + 2);
    }
    if (code.substr(i, 3) != "new") { at = i; return {}; }
    i = skip(code, i + 3);
    if (i >= code.size() || code[i] != '(') { at = i; return {}; }
    auto named = literal(file, i + 1);
    at = named ? named->end : i;
    return named && named->fixed ? named->text : string{};
}

// The folder of a path, with its slash, or empty at the root.
string_view folder(string_view path) {
    const auto slash = path.rfind('/');
    return slash == string_view::npos ? string_view{} : path.substr(0, slash + 1);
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

// The methods in a list such as ["GET", "POST"], or in one text. Empty when they are not all known.
std::vector<string_view> listed_methods(const CodeFile& file, const Shape& shape, size_t at) {
    const string_view code = file.outline.code;
    if (at >= code.size()) return {};
    const bool list = code[at] == '[' || code[at] == '(' || code[at] == '{';
    const auto close = list ? shape.end(at) : none;
    if (list && close == none) return {};
    std::vector<string_view> out;
    if (list) at = skip(code, at + 1);
    while (!list || at < close) {
        const auto text = literal(file, at);
        const auto method = text && text->fixed ? verb(lower(text->text)) : string_view{};
        if (method.empty()) return {};
        out.push_back(method);
        at = skip(code, text->end);
        if (at >= code.size() || (code[at] != ',' && at != close && !(!list && code[at] == ')'))) return {};
        if (!list) break;
        at = skip(code, at + 1);
    }
    return out;
}

// Those of a handler in Python, as in @app.route("/users", methods=["POST"]).
std::vector<string_view> python_methods(const CodeFile& file, const Shape& shape, size_t open) {
    const string_view code = file.outline.code;
    for (auto at = shape.second(code, open); at != none; at = shape.after(code, open, at)) {
        if (code.substr(at, 2) == "**") return {};
        if (code.substr(at, 7) != "methods") continue;
        const auto sign = skip(code, at + 7);
        if (sign < code.size() && code[sign] == '=') return listed_methods(file, shape, skip(code, sign + 1));
    }
    return {"GET"};
}

// Whether a function is written at this place, as in `async (event) => {` or `move |event|`.
bool writes_function(const CodeFile& file, const Shape& shape, size_t at) {
    const string_view code = file.outline.code;
    if (at >= code.size()) return false;
    auto first = word(code, at);
    if (first == "async" || (first == "move" && file.language == "rust")) {
        if (const auto next = skip(code, at + first.size()); next < code.size() && code.substr(next, 2) != "=>") first = word(code, at = next);
    }
    if (file.language == "rust") return at < code.size() && code[at] == '|';
    if (file.language == "go") return first == "func";
    if (file.language == "python") return first == "lambda";
    if (file.language != "javascript") return false;
    if (first == "function") return true;
    if (code[at] == '(' && shape.end(at) == none) return false;
    const auto after = skip(code, code[at] == '(' ? shape.end(at) + 1 : at + first.size());
    return after < code.size() && (code.substr(after, 2) == "=>" || (code[at] == '(' && code[after] == ':'));
}

// The last part of a name such as handlers::save, when it is all that is written at this place.
string_view only_name(string_view code, size_t at) {
    auto begin = at, end = at;
    for (; end < code.size() && (name_character(code[end]) || code[end] == '.' || code[end] == ':'); ++end)
        if (!name_character(code[end])) begin = end + 1;
    return whole(code, end) ? code.substr(begin, end - begin) : string_view{};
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
constexpr std::array<string_view, 5> main_handlers{"handle", "handleOnce", "on", "once", "addListener"};
// They return the object again, as in ipcMain.on("a", f).on("b", g).
constexpr std::array<string_view, 9> chained{"on", "once", "addListener", "off", "removeListener", "removeAllListeners", "prependListener", "prependOnceListener",
                                             "setMaxListeners"};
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
            const bool renamed = any_word(head, "rename", [](size_t) { return true; });
            add({.protocol = tauri, .key = string(item.name), .methods = {}, .place = {id, static_cast<int>(i)}, .line = item.line, .handler = true, .library = !renamed, .arguments = 0, .answer = Answer::written});
        }
    }
    if (rust) {
        std::vector<std::pair<size_t, string>> plugins;     // Where each Builder names itself.
        if (has("Builder"))
            for (size_t at = code.find("Builder"); at != none;) {
                const bool word = (!at || !name_character(code[at - 1])) &&
                                  (at + 7 == code.size() || !name_character(code[at + 7]));
                const auto begin = at;
                if (word)
                    if (auto plugin = plugin_named(file, at); !plugin.empty()) {
                        plugins.emplace_back(begin, plugin);
                        named.emplace_back(file.path, std::move(plugin));
                    }
                if (at <= begin) at = begin + 1;
                at = code.find("Builder", at);
            }
        auto plugin_before = [&](size_t at) {
            string name;
            for (const auto& [where, plugin] : plugins) {
                if (where > at) break;
                name = plugin;
            }
            if (name.empty() && plugins.size() == 1) name = plugins.front().second;
            return name;
        };
        for (string_view macro : {"generate_handler", "collect_commands"})
            for (size_t from = code.find(macro); from != none; from = code.find(macro, from)) {
                const bool word = (!from || !name_character(code[from - 1])) &&
                                  (from + macro.size() == code.size() || !name_character(code[from + macro.size()]));
                from += macro.size();
                if (!word) continue;
                const auto bang = skip(code, from);
                if (bang >= code.size() || code[bang] != '!') continue;
                const auto open = skip(code, bang + 1);
                const auto close = open < code.size() ? shape().end(open) : none;
                if (close == none) continue;
                const auto plugin = plugin_before(from);
                for (size_t i = open + 1, begin = i; i <= close; ++i) {
                    step();
                    if (name_character(code[i]) || code[i] == ':') continue;
                    // A comma, a bracket or a type argument comes after the path of a command.
                    // The blanks after it are read once, and not again for each of them.
                    const auto after = i > begin ? skip(code, i) : i;
                    if (i > begin && (code[after] == ',' || after == close || code[i] == '<' || code.substr(after, 3) == "::<")) {
                        auto path = code.substr(begin, i - begin);
                        while (path.ends_with(':')) path.remove_suffix(1);
                        const auto name = word_before(path, path.size());
                        path.remove_suffix(name.size());
                        const auto module = path.ends_with("::") ? word_before(path, path.size() - 2) : string_view{};
                        const auto owned = module == "crate" || module == "self" || module == "super" ? string_view{} : module;
                        registered.emplace(name, owned);
                        listed.push_back({string(name), string(owned), plugin, file.path});
                    }
                    begin = i + 1;
                }
                from = close;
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
                if (auto path = literal(file, item.begin + end + 1); path && path->text.starts_with('/') && whole(code, path->end))
                    add({.protocol = route, .key = normal_route(path->text), .methods = {method}, .place = {id, static_cast<int>(i)}, .line = item.line, .handler = true, .library = false, .arguments = 0, .answer = Answer::written});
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
    const bool for_electron = js && has("electron") && imports(file, "electron"), for_tauri = js && has("@tauri-apps/") && imports(file, "@tauri-apps");
    const auto names = js && (uses_tauri || has("ipc") || has("webContents")) ? other_names(code) : std::map<string_view, string_view>{};
    std::set<string_view> modules;      // As `core` in `import * as core`.
    if (for_tauri)
        for (size_t at = code.find("* as "); at != none; at = code.find("* as ", at + 5)) modules.insert(word(code, skip(code, at + 5)));
    if (uses_tauri) for (auto [name, known] : names) if (known == "invoke") named_invoke.insert(name);
    // Each name in this file that is one known function, with the name of an HTTP method before it.
    struct Known { uint32_t at, verb_at; string_view verb; Place place; };
    std::optional<std::vector<Known>> known;
    auto known_between = [&](size_t from, size_t to) {
        if (!known) {
            known.emplace();
            uint32_t last = 0;
            string_view method;
            for (size_t i = 0; i < code.size(); ++i) {
                step();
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
    std::unordered_map<size_t, string_view> returned;       // The object that a call returns again, by where its bracket closes.
    size_t next = 0;    // The first definition that starts after the call.
    for (const auto& call : file.with_arguments()) {
        if (!call.open) continue;       // A key read from another place would be one of something else.
        if (sites.size() == most_sites) {
            complete = false;
            return;
        }
        while (next < definitions.size() && definitions[next].begin <= call.at) ++next;
        const Place around{id, call.owner};
        auto on = receiver(code, call.at);
        if (const auto other = names.find(on); other != names.end()) on = other->second;
        if (on.empty() && !returned.empty())
            if (const auto end = before_dot(code, call.at); end != none && end)
                if (const auto object = returned.find(end - 1); object != returned.end()) on = object->second;
        if (js && (on == "ipcMain" || on == "ipcRenderer" || on == "ipc") && one_of(call.name, chained))
            if (const auto close = shape().end(call.open); close != none) returned.emplace(close, on);
        // The function that is given at this place to answer.
        auto answered = [&](Site& found, size_t at) {
            if (at == none) return;
            if (writes_function(file, shape(), at)) found.answer = Answer::written;
            else if (const auto name = only_name(code, at); !name.empty())
                if (const auto place = function(name, id)) {
                    found.place = *place;
                    found.answer = Answer::named;
                }
        };
        auto site = [&](string_view protocol, bool handler, const Written& key, bool library) {
            Site found{.protocol = protocol, .key = key.text, .methods = {}, .place = around, .line = call.line, .handler = handler, .library = library, .arguments = key.end};
            if (handler) answered(found, shape().second(code, call.open));
            add(std::move(found));
        };
        auto first = literal(file, call.open + 1);
        std::vector<string_view> asked;     // The methods that a call names before the address.
        const bool request = file.language == "go" && on == "http" && (call.name == "NewRequest" || call.name == "NewRequestWithContext");
        if (request) {
            auto at = call.name == "NewRequest" ? skip(code, call.open + 1) : shape().second(code, call.open);
            first.reset();
            if (at != none) {
                if (const auto text = literal(file, at)) {
                    if (const auto method = verb(lower(text->text)); !method.empty() && whole(code, text->end)) asked = {method};
                } else if (const auto name = only_name(code, at); name.starts_with("Method"))
                    if (const auto method = verb(lower(string(name.substr(6)))); !method.empty()) asked = {method};
                if ((at = shape().after(code, call.open, at)) != none) first = literal(file, at);
            }
        }
        const bool fixed = first && first->fixed && !first->text.empty() && whole(code, first->end);
        if (js && on == "ipcRenderer" && one_of(call.name, renderer_calls)) {
            if (fixed) site(call.name == "invoke" ? electron : electron_send, false, *first, for_electron);
            else ++dynamic;
        } else if (js && (on == "ipcMain" || (on == "ipc" && (for_electron || has("webContents")))) && one_of(call.name, main_handlers)) {
            const auto protocol = call.name.starts_with("handle") ? electron : electron_send;
            if (fixed) site(protocol, true, *first, for_electron || on == "ipc");
            else ++dynamic;
        } else if (js && on == "ipcRenderer" && (call.name == "on" || call.name == "once" || call.name == "addListener")) {
            if (fixed) site(message, true, *first, for_electron);
            else ++dynamic;
        } else if (js && on == "webContents" && call.name == "send") {
            if (fixed) site(message, false, *first, for_electron);
            else ++dynamic;
        } else if ((js || rust) && named_invoke.contains(call.name)) {
            // Not a function of another object, such as `lambda.invoke`.
            if (fixed) site(tauri, false, *first, for_tauri && (on.empty() || modules.contains(on)));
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
            Site found{.protocol = route, .key = normal_route(first->text), .methods = {}, .place = around, .line = call.line, .handler = false, .library = false, .arguments = first->end};
            if (!method.empty()) found.methods = {method};
            if (decorated && (!method.empty() || registers || mapping)) {
                found.handler = true;
                if (mapping)
                    if (const auto named = verb(call.name.substr(0, call.name.size() - 7)); !named.empty()) found.methods = {named};
                // Python frameworks take GET when no methods are given.
                if (registers && file.language == "python" && call.name != "all") found.methods = python_methods(file, shape(), call.open);
                // The function that the decorator is written on.
                for (auto i = next; i-- > 0 && next - i < 8;)
                    if (definitions[i].kind == "function" && definitions[i].begin <= call.at && call.at < definitions[i].name_at) {
                        found.place = {id, static_cast<int>(i)};
                        found.answer = Answer::written;
                        break;
                    }
            } else if ((registers && (call.member || !on.empty())) || (!method.empty() && one_of(on, servers))) {
                found.handler = true;
                // The last name in the arguments that is one known function.
                bool named = false;
                if (close != none) {
                    for (const auto& item : known_between(call.open, close)) {
                        found.place = item.place;
                        found.answer = Answer::named;
                        if (registers && file.language != "python") {
                            found.methods.clear();
                            if (item.verb_at > call.open && !item.verb.empty()) found.methods = {item.verb};
                        }
                        named = true;
                        // Rust writes several of them in one call, as in get(list).post(create).
                        if (registers && rust && whole(code, first->end)) add(found);
                        if (sites.size() == most_sites) break;
                    }
                    if (named && registers && rust && whole(code, first->end)) continue;
                }
                if (registers && file.language == "python") found.methods = python_methods(file, shape(), call.open);
                if (!named && writes_function(file, shape(), shape().last(code, call.open))) found.answer = Answer::written;
            } else if (call.name == "fetch") {
                const auto more = shape().second(code, call.open);
                const auto sent = more == none ? string_view("GET") : fetch_method(file, shape(), more);
                found.methods.clear();
                if (!sent.empty()) found.methods = {sent};
            } else if (request) found.methods = std::move(asked);
            else if (method.empty() || !one_of(on, clients)) continue;
            // A part of an address, as in "/users" + "/me", would be another one.
            if (whole(code, first->end)) add(std::move(found));
            else ++dynamic;
        }
    }
}

Boundaries::Boundaries(const CodeMap& map) : map(map) {
    impact_counts = {};
    impact_counts.files = map.files().size();
    for (const auto& file : map.files()) impact_counts.bytes += file.outline.code.size();
    for (size_t i = 0; i < map.files().size(); ++i) read(static_cast<int>(i));
    // A list with no Builder of its own takes the one plugin named in the same folder, if there is only one.
    for (auto& item : listed) {
        if (!item.plugin.empty()) continue;
        const auto dir = folder(item.path);
        string only;
        bool one = true;
        for (const auto& [path, plugin] : named) {
            if (folder(path) != dir) continue;
            if (only.empty()) only = plugin;
            else if (only != plugin) { one = false; break; }
        }
        if (one) item.plugin = std::move(only);
    }
    std::set<std::tuple<string, string, string, string_view>> seen_listed;
    for (size_t i = 0; i < listed.size(); ++i) {
        step();
        const auto& item = listed[i];
        if (item.plugin.empty()) continue;
        if (!seen_listed.emplace(item.plugin, item.name, item.module, item.path).second) continue;
        listed_by_plugin[{item.plugin, item.name}].push_back(i);
    }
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
                auto parts = path_parts(site.key, based);
                auto last = std::ranges::find_if(parts.rbegin(), parts.rend(), [](const string& part) { return part != "*"; });
                const auto key = last == parts.rend() ? string{} : *last;
                routes[key].emplace_back(i, std::move(parts));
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
    impact_counts.sites = sites.size();
    impact_counts.compared = work;
    // Count non-route pair visits once per key, so a later ambiguous query cannot hide them.
    // Only when a profile is asked for: a scan that is not measured pays nothing for this.
    if (std::getenv("BRANCHLORE_PROFILE")) {
        std::map<std::pair<string_view, string>, std::vector<Link>> measured;
        for (size_t i = 0; i < sites.size(); ++i) {
            const auto& site = sites[i];
            if (site.protocol == route || site.handler) continue;
            auto& seen = measured[{site.protocol, string(command(site))}];
            if (seen.size() == most_links) continue;
            const bool was = complete;
            links(i, seen);
            complete = was;
        }
    }
}

ImpactScan impact_scan() { return impact_counts; }

// Why it is not clear that a list of handlers has this command, or "". A name behind a module that does not fit the file
// can still be this one, through `pub use`, the name of the crate or `#[path]`.
string_view Boundaries::unlisted(const Site& command) const {
    const auto first = registered.lower_bound(std::pair(command.key, string{}));
    if (first == registered.end() || first->first != command.key) return "not_registered";
    auto named = [&](string_view module) {
        string name(module);
        std::ranges::replace(name, '-', '_');
        return registered.contains(std::pair(command.key, std::move(name)));
    };
    if (named("")) return {};
    const auto& file = map.file(command.place);
    for (string_view path = file.path; !path.empty();) {
        const auto end = std::min(path.find('/'), path.size());
        if (named(path.substr(0, end == path.size() ? path.find('.') : end))) return {};
        path.remove_prefix(std::min(end + 1, path.size()));
    }
    int most = 32;
    for (int up = map.definition(command.place)->parent; up >= 0 && most--; up = file.outline.definitions[static_cast<size_t>(up)].parent)
        if (named(file.outline.definitions[static_cast<size_t>(up)].name)) return {};
    return "registration_unclear";
}

bool Boundaries::belongs(const Site& handler, string_view plugin) const {
    if (plugin.empty()) return false;
    const auto& file = map.file(handler.place);
    auto named = [&](string_view module, string_view path) {
        string name(module);
        std::ranges::replace(name, '-', '_');
        const auto dir = folder(path);
        if (!dir.empty() && file.path != path && !file.path.starts_with(dir)) return false;
        if (name.empty()) return true;
        for (string_view part = file.path; !part.empty();) {
            const auto end = std::min(part.find('/'), part.size());
            const auto piece = part.substr(0, end == part.size() ? part.find('.') : end);
            string folded(piece);
            std::ranges::replace(folded, '-', '_');
            if (folded == name) return true;
            part.remove_prefix(std::min(end + 1, part.size()));
        }
        int most = 32;
        for (int up = map.definition(handler.place)->parent; up >= 0 && most--; up = file.outline.definitions[static_cast<size_t>(up)].parent)
            if (file.outline.definitions[static_cast<size_t>(up)].name == name) return true;
        return false;
    };
    const auto found = listed_by_plugin.find(std::pair(string(plugin), handler.key));
    if (found == listed_by_plugin.end()) return false;
    return std::ranges::any_of(found->second, [&](size_t i) {
        step();
        const auto& item = listed[i];
        return named(item.module, item.path);
    });
}

const std::vector<size_t>* Boundaries::handlers_of(string_view plugin, string_view name) const {
    auto key = std::pair(string(plugin), string(name));
    if (const auto found = by_plugin.find(key); found != by_plugin.end())
        return found->second.empty() ? nullptr : &found->second;
    auto& out = by_plugin[key];
    if (!listed_by_plugin.contains(key)) return nullptr;
    const string owned(name);
    const auto answers = handlers.find({tauri, owned});
    if (answers == handlers.end()) return nullptr;
    for (size_t i : answers->second) {
        ++impact_counts.compared;
        if (!belongs(sites[i], plugin)) continue;
        if (out.empty() || out.back() != i) out.push_back(i);
    }
    return out.empty() ? nullptr : &out;
}

bool Boundaries::same_written_key(const Site& use, const Site& handler) const {
    if (use.key == handler.key) return true;
    const auto plugin = use.protocol == tauri ? plugin_of(use.key) : string_view{};
    return !plugin.empty() && command(use) == handler.key && belongs(handler, plugin);
}

// A link by key is never certain, whatever its reason is. Neither side has to be what it looks like, and another handler
// can be written in a way that is not found here. So "exact_key" says only that both sides write the same complete key,
// that both use the library, and that one handler was found, which is listed if it is a command. More than one is always
// "ambiguous". Do not add a rule that tries to prove more from the text.
// Only a call that an operator imported is certain; CodeMap::refer says so. Whatever follows a link by key is not.
Link Boundaries::judge(const Site& use, const Site& handler, size_t candidates) const {
    Link link{&use, &handler, use.protocol == event ? 1 : candidates, {}};
    if (use.protocol == event) link.reason = "same_event_name";
    else if (link.candidates != 1) link.reason = "ambiguous";
    else if (handler.answer == Answer::unknown) link.reason = "unknown_handler";
    else if (const auto why = use.protocol == tauri ? unlisted(handler) : string_view{}; !why.empty()) link.reason = why;
    else if (!use.library || !handler.library || !same_written_key(use, handler)) link.reason = "same_key";
    else if (handler.answer == Answer::named) link.reason = "handler_by_name";
    else link.reason = "exact_key";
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
    auto visit = [&] { ++impact_counts.compared; };
    auto chosen = [&](const Site& use, const std::vector<size_t>& all) -> const std::vector<size_t>* {
        const auto plugin = use.protocol == tauri ? plugin_of(use.key) : string_view{};
        if (plugin.empty()) return &all;
        visit();
        return handlers_of(plugin, command(use));
    };
    if (site.handler) {
        return std::ranges::all_of(asks->second, [&](size_t other) {
            visit();
            const auto* kept = chosen(sites[other], answers->second);
            if (!kept || kept->empty() || std::ranges::find(*kept, id) == kept->end()) return true;
            return take(judge(sites[other], site, kept->size()));
        });
    }
    const auto* kept = chosen(site, answers->second);
    if (!kept || kept->empty()) return true;
    return std::ranges::all_of(*kept, [&](size_t other) {
        visit();
        return take(judge(site, sites[other], kept->size()));
    });
}

std::vector<Link> Boundaries::route_links(const Site& use, size_t& work) const {
    std::vector<Link> out;
    bool based = false;
    const auto parts = path_parts(use.key, based);
    size_t best = 0;
    std::set<size_t> tried;
    std::set<string_view> words(parts.begin(), parts.end());
    words.insert("");
    for (auto word : words) {
        auto entry = routes.find(string(word));
        if (entry == routes.end()) continue;
        for (const auto& [i, wanted] : entry->second) {
            if (++work > most_compared) return {};
            const auto& handler = sites[i];
            if (!handler.methods.empty() && !use.methods.empty() && std::ranges::find_first_of(handler.methods, use.methods) == handler.methods.end()) continue;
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
            if (tried.insert(i).second) out.push_back({&use, &handler, 1, more ? "route_suffix" : "same_route"});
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
        bool linked = site.protocol == route ? routed.contains(i) : (site.handler ? uses : handlers).contains(answer);
        // A plugin key is linked only to a handler of that plugin. Another plugin with the same command does not count.
        if (linked && !site.handler && site.protocol == tauri)
            if (const auto plugin = plugin_of(site.key); !plugin.empty())
                linked = handlers_of(plugin, command(site)) != nullptr;
        if (!linked) alone.push_back(&site);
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
