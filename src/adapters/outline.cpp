#include "adapters/outline.hpp"
#include "adapters/rust_ts_extract.hpp"

#include <algorithm>
#include <array>
#include <unordered_map>
#include <unordered_set>

namespace lore {
namespace {
constexpr size_t none = string::npos;
constexpr size_t most_items = 65536;    // Definitions, calls and literals each.
constexpr size_t most_open = 1024;      // Brackets inside each other that are told apart.

struct Language {
    string_view name;
    bool c, js, rust, go, java, kotlin, cs, swift, scala, php, python, ruby;
    explicit Language(string_view name)
        : name(name), c(name == "c" || name == "cpp"), js(name == "javascript"), rust(name == "rust"), go(name == "go"),
          java(name == "java"), kotlin(name == "kotlin"), cs(name == "csharp"), swift(name == "swift"),
          scala(name == "scala"), php(name == "php"), python(name == "python"), ruby(name == "ruby") {}
    bool line_ends() const { return js || go || kotlin || swift || scala; }
    // Whether a function can be written without a word such as `fn` before its name.
    bool bare() const { return c || java || cs || js || swift; }
};

bool blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }
bool digit(char c) { return c >= '0' && c <= '9'; }

// Replaces comments and the insides of quoted texts by spaces.
class Mask {
    const string& text;
    const Language lang;
    Outline& out;
    string& code;
    const size_t size;
    // Each `${` of the template texts around this place, with its open brackets and the number of the text before it.
    struct Hole { int open = 0, before = -1; };
    std::vector<Hole> holes;

    bool at(size_t i, string_view s) const { return text.compare(i, s.size(), s) == 0; }
    size_t past(size_t i, string_view s) const {
        const auto end = i < size ? text.find(s, i) : none;
        return end == none ? size : end + s.size();
    }
    size_t line_end(size_t i) const { return std::min(text.find('\n', i), size); }
    void hide(size_t begin, size_t end) {
        for (; begin < end; ++begin) if (text[begin] != '\n') code[begin] = ' ';
    }
    // Returns the number of the text, or -1 if there are too many.
    int literal(size_t begin, size_t end) {
        hide(begin, end);
        if (out.literals.size() == most_items) {
            out.complete = false;
            return -1;
        }
        out.literals.push_back({begin, end});
        return static_cast<int>(out.literals.size()) - 1;
    }

    // Reads template text up to its end or to the next variable part. `before` is the text before the last one.
    size_t template_text(size_t i, int before = -1) {
        const size_t begin = i;
        while (i < size && text[i] != '`' && !at(i, "${")) i += text[i] == '\\' ? 2 : 1;
        i = std::min(i, size);
        const int part = literal(begin, i);
        if (before >= 0) out.literals[static_cast<size_t>(before)].next = part;
        if (i < size && text[i] == '$') {
            hide(i, i + 2);
            holes.push_back({0, part});
            return i + 2;
        }
        return i + 1;
    }

    // Reads a text whose opening quotes end at `i`. Returns the place after it, or none if it does not end. Then
    // `stop` is where reading ended.
    size_t quoted(size_t i, char quote, bool lines, bool escapes, size_t& stop) {
        const size_t begin = i;
        while (i < size && text[i] != quote && (lines || text[i] != '\n')) i += escapes && text[i] == '\\' ? 2 : 1;
        if (i >= size || text[i] != quote) {
            stop = i;
            return none;
        }
        literal(begin, i);
        return i + 1;
    }

    size_t tripled(size_t i, char quote) {
        size_t quotes = 3;
        if (lang.cs) while (i + quotes < size && text[i + quotes] == quote) ++quotes;
        const size_t begin = i + quotes;
        for (size_t end = begin; end < size; ++end) {
            if (text[end] == '\\' && !lang.cs && !lang.kotlin && !lang.scala) { ++end; continue; }
            if (text[end] != quote) continue;
            size_t run = 1;
            while (end + run < size && text[end + run] == quote && !(lang.python && run == quotes)) ++run;
            if (run >= quotes) {
                literal(begin, end + run - quotes);
                return end + run;
            }
            end += run - 1;
        }
        literal(begin, size);
        return size;
    }

public:
    Mask(const string& text, const Language& lang, Outline& out)
        : text(text), lang(lang), out(out), code(out.code), size(text.size()) { code = text; }

    void run() {
        const bool hash = lang.python || lang.ruby || lang.php;
        const bool nested = lang.rust || lang.kotlin || lang.swift || lang.scala;
        const bool triple = lang.python || lang.java || lang.kotlin || lang.cs || lang.swift || lang.scala;
        // Up to here a quote or slash is not the start of anything, because an earlier one has no end before this place.
        // Without this, the same text would be read again for each of them.
        std::array<size_t, 128> plain{};
        char before = 0;        // The last character of code that is not blank.
        size_t word = none;     // Where the word that ends there starts.
        bool line_start = true;
        for (size_t i = 0; i < size;) {
            const char c = text[i];
            if (c == '\n') { line_start = true; ++i; continue; }
            if (blank(c)) { ++i; continue; }
            const bool first = std::exchange(line_start, false);
            if (hash && c == '#' && !(lang.php && at(i, "#["))) {
                const auto end = line_end(i);
                hide(i, end);
                i = end;
                continue;
            }
            if (lang.ruby && c == '=' && (!i || text[i - 1] == '\n') && at(i, "=begin")) {
                const auto end = line_end(std::min(past(i, "\n=end"), size));
                hide(i, end);
                i = end;
                continue;
            }
            if (first && c == '#' && (lang.c || lang.cs)) {
                auto end = line_end(i);
                auto continued = [&] {
                    const auto stop = text[end - 1] == '\r' ? end - 1 : end;
                    return end < size && text[stop - 1] == '\\';
                };
                while (continued()) end = line_end(end + 1);
                // A comment that starts on the line can go on after it.
                const auto comment = string_view(text).substr(i, end - i).find("/*");
                if (comment != none) end = i + comment;
                hide(i, end);
                i = end;
                continue;
            }
            if (!lang.python && !lang.ruby && c == '/' && at(i, "//")) {
                const auto end = line_end(i);
                hide(i, end);
                i = end;
                continue;
            }
            if (!lang.python && !lang.ruby && c == '/' && at(i, "/*")) {
                size_t end = i + 2;
                if (!nested) end = past(end, "*/");
                else
                    for (int depth = 1; end < size && depth;) {
                        if (at(end, "*/")) { --depth; end += 2; }
                        else if (at(end, "/*")) { ++depth; end += 2; }
                        else ++end;
                    }
                hide(i, std::min(end, size));
                i = end;
                continue;
            }
            if (lang.js && c == '/' && i >= plain['/']) {
                const auto last = word == none ? string_view{} : string_view(text).substr(word, 7);
                if (!before || string_view("(,=:[!&|?{};+-*%~^>").find(before) != none ||
                    last.starts_with("return") || last.starts_with("typeof") || last.starts_with("case")) {
                    size_t end = i + 1;
                    bool set = false;
                    for (; end < size && text[end] != '\n' && (set || text[end] != '/'); ++end) {
                        if (text[end] == '\\') ++end;
                        else if (text[end] == '[') set = true;
                        else if (text[end] == ']') set = false;
                    }
                    if (end < size && text[end] == '/') {
                        hide(i + 1, end);
                        i = end + 1;
                        before = ')';
                        word = none;
                        continue;
                    }
                    plain['/'] = end;
                }
            }
            if (lang.js && c == '`') {
                i = template_text(i + 1);
                before = '`';
                word = none;
                continue;
            }
            if (!holes.empty() && (c == '{' || c == '}')) {
                if (c == '{') ++holes.back().open;
                else if (holes.back().open) --holes.back().open;
                else {
                    const int text_before = holes.back().before;
                    holes.pop_back();
                    hide(i, i + 1);
                    i = template_text(i + 1, text_before);
                    before = '`';
                    word = none;
                    continue;
                }
            }
            if (c == '"' || c == '\'' || (c == '`' && !lang.js)) {
                size_t end = none;
                const bool joined = i && name_character(text[i - 1]);
                size_t hashes = i;
                while (lang.rust && hashes && text[hashes - 1] == '#') --hashes;
                if (c == '\'' && lang.rust) {
                    // A character such as 'a' or '\n', and not a lifetime.
                    const auto lead = static_cast<unsigned char>(i + 1 < size ? text[i + 1] : 0);
                    if (lead == '\\') end = text.find('\'', std::min(i + 3, size));
                    else end = i + 1 + (lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4);
                    if (end != none && end < size && end - i < 14 && text[end] == '\'') hide(i + 1, end++);
                    else end = i + 1;
                } else if (c == '\'' && joined && digit(text[i - 1])) {
                    end = i + 1;    // 1'000 in C++.
                } else if (lang.rust && c == '"' && hashes && text[hashes - 1] == 'r') {
                    const auto close = '"' + string(i - hashes, '#');
                    end = past(i + 1, close);
                    literal(i + 1, std::max(i + 1, end - (end == size && !text.ends_with(close) ? 0 : close.size())));
                    hide(hashes, i);
                } else if (lang.c && c == '"' && i && text[i - 1] == 'R') {
                    const auto open = text.find_first_of("()\\\" \n", i + 1);
                    if (open != none && text[open] == '(' && open - i <= 17) {
                        const auto close = ")" + text.substr(i + 1, open - i - 1) + "\"";
                        end = past(open, close);
                        literal(open + 1, std::max(open + 1, end - (end == size ? 0 : close.size())));
                    }
                } else if (triple && at(i, string(3, c)) && (c == '"' || lang.python)) {
                    end = tripled(i, c);
                } else if (lang.cs && c == '"' && i && (text[i - 1] == '@' || (i > 1 && at(i - 2, "@$")))) {
                    size_t stop = i + 1;
                    while (stop < size && (text[stop] != '"' || at(stop, "\"\""))) stop += text[stop] == '"' ? 2 : 1;
                    literal(i + 1, std::min(stop, size));
                    end = stop + 1;
                }
                if (end == none) {
                    const bool lines = lang.rust || lang.php || (lang.go && c == '`');
                    auto& stop = plain[static_cast<size_t>(c)];
                    if (i >= stop) end = quoted(i + 1, c, lines, !(lang.go && c == '`'), stop);
                    if (end == none) end = i + 1;
                }
                i = end;
                before = c;
                word = none;
                continue;
            }
            if (name_character(c)) {
                word = i;
                while (i < size && name_character(text[i])) ++i;
                before = text[i - 1];
                continue;
            }
            before = c;
            word = none;
            ++i;
        }
    }
};

const std::unordered_map<string_view, string_view>& words_of(const Language& lang) {
    using Words = std::unordered_map<string_view, string_view>;
    static const Words rust{{"fn", "function"}, {"struct", "struct"}, {"enum", "enum"}, {"union", "struct"},
        {"trait", "trait"}, {"impl", "impl"}, {"mod", "module"}, {"type", "type"}, {"const", "variable"},
        {"static", "variable"}, {"macro_rules", "function"}};
    static const Words go{{"func", "function"}, {"type", "type"}, {"const", "variable"}, {"var", "variable"}};
    static const Words js{{"function", "function"}, {"class", "class"}, {"interface", "interface"}, {"enum", "enum"},
        {"namespace", "module"}, {"type", "type"}, {"const", "variable"}, {"let", "variable"}, {"var", "variable"}};
    static const Words java{{"class", "class"}, {"interface", "interface"}, {"enum", "enum"}, {"record", "class"}};
    static const Words kotlin{{"fun", "function"}, {"class", "class"}, {"interface", "interface"}, {"object", "class"},
        {"val", "variable"}, {"var", "variable"}, {"typealias", "type"}};
    static const Words cs{{"class", "class"}, {"interface", "interface"}, {"enum", "enum"}, {"struct", "struct"},
        {"record", "class"}, {"namespace", "module"}};
    static const Words swift{{"func", "function"}, {"class", "class"}, {"struct", "struct"}, {"enum", "enum"},
        {"protocol", "interface"}, {"extension", "impl"}, {"actor", "class"}, {"let", "variable"}, {"var", "variable"},
        {"typealias", "type"}};
    static const Words scala{{"def", "function"}, {"class", "class"}, {"object", "class"}, {"trait", "trait"},
        {"enum", "enum"}, {"val", "variable"}, {"var", "variable"}, {"type", "type"}};
    static const Words c{{"struct", "struct"}, {"class", "class"}, {"enum", "enum"}, {"union", "struct"},
        {"namespace", "module"}};
    static const Words php{{"function", "function"}, {"class", "class"}, {"interface", "interface"}, {"trait", "trait"},
        {"enum", "enum"}, {"const", "variable"}};
    static const Words empty;
    return lang.rust ? rust : lang.go ? go : lang.js ? js : lang.java ? java : lang.kotlin ? kotlin : lang.cs ? cs
         : lang.swift ? swift : lang.scala ? scala : lang.c ? c : lang.php ? php : empty;
}

// Words that can stand before a bracket or a block without being the name of a function.
bool control(string_view word) {
    static const std::unordered_set<string_view> words{
        "if", "else", "for", "foreach", "while", "do", "switch", "case", "default", "return", "match", "loop", "unsafe",
        "try", "catch", "finally", "with", "when", "guard", "defer", "go", "select", "new", "throw", "throws", "await",
        "yield", "delete", "typeof", "sizeof", "goto", "using", "lock", "synchronized", "fixed", "checked", "assert",
        "in", "of", "not", "and", "or", "is", "as", "elif", "except", "lambda", "print", "super", "typedef",
        "move", "let", "unless", "until", "begin", "rescue", "ensure", "end", "repeat"};
    return words.contains(word);
}

// Words with brackets that belong to the head of a function and are not its name.
bool attribute(string_view word) {
    return word == "__attribute__" || word == "__declspec" || word == "alignas" || word == "decltype" ||
           word == "noexcept" || word == "requires" || word == "explicit" || word == "throw" ||
           word == "async" || word == "pub";
}

// What has been read of one statement: enough to tell what it defines when its body or its end comes.
struct Statement {
    size_t begin = none;
    string_view first, kind, name, owner, last, callee, before_angle, colon, equal;
    size_t name_at = 0, last_at = 0, callee_at = 0, angle_at = 0, colon_at = 0, equal_at = 0;
    int angles = 0, definition = -1;
    bool equals = false, arrow = false, function_value = false, list = false, decorator = false, inner = false,
         closed = false;
};

struct Frame {
    char open = 0;
    // Whether functions and variables written directly here are listed.
    bool lists = true, object = false, type = false;
    bool inside = false;        // Part of a type, as in `load(): Promise<{ id: string }> {`.
    int definition = -1;
    size_t start = 0;
    Statement s;
};

class Blocks {
    const string& text;
    const string& code;
    const Language lang;
    Outline& out;
    const std::unordered_map<string_view, string_view>& keywords;
    std::vector<Frame> frames{Frame{}};
    size_t braces = 0;
    size_t end = 0;             // After the last token.
    char before = 0;            // Its last character.
    bool arrow = false;         // Whether it was `=>`.

    string_view view(size_t begin, size_t end) const { return string_view(text).substr(begin, end - begin); }

    int define(string_view kind, string_view name, size_t name_at, size_t begin, size_t until, bool body, string_view owner) {
        if (name.empty() || name.size() > 192) return -1;
        if (out.definitions.size() == most_items) {
            out.complete = false;
            return -1;
        }
        out.definitions.push_back({name, kind, owner, begin, until, name_at, body});
        return static_cast<int>(out.definitions.size()) - 1;
    }

    // What the statement defines so far.
    struct Found { string_view kind, name; size_t at = 0; bool expression = false; };
    Found found(const Frame& f, bool block) const {
        const auto& s = f.s;
        if (!s.kind.empty() && !s.name.empty()) {
            // `struct Point make(int x) {` in C defines a function.
            if (lang.c && s.kind != "module" && !s.callee.empty()) return {"function", s.callee, s.callee_at};
            if (lang.c && s.kind != "module" && s.equals) return {};
            if (s.kind != "variable") return {s.kind, s.name, s.name_at, lang.js && s.kind == "type"};
            if (lang.js && (s.arrow || s.function_value) && (f.lists || f.object || block))
                return {"function", s.name, s.name_at, true};
            if (f.lists) return {s.kind, s.name, s.name_at, true};
            return {};
        }
        if (lang.js && (s.arrow || s.function_value) && (f.lists || f.object)) {
            if (!s.colon.empty() && (f.object || f.type)) return {"function", s.colon, s.colon_at, true};
            if (!s.equal.empty()) return {"function", s.equal, s.equal_at, true};
        }
        if (lang.bare() && !s.callee.empty() && !s.equals && !s.arrow && !control(s.first) &&
            (lang.c || lang.java || lang.cs ? f.lists : f.type || f.object) && (block || (f.type && !lang.c)) &&
            (!lang.swift || s.callee == "init"))
            return {"function", s.callee, s.callee_at};
        // `int Twice(int x) => x * 2;` in C#.
        if (lang.cs && s.arrow && f.type && !s.equals && !s.callee.empty()) return {"function", s.callee, s.callee_at};
        return {};
    }

    void finish(Frame& f, size_t until) {
        auto& s = f.s;
        if (s.begin == none) return;
        if (s.definition >= 0) out.definitions[static_cast<size_t>(s.definition)].end = until;
        else if (!s.closed)
            if (auto item = found(f, false); !item.name.empty())
                define(item.kind, item.name, item.at, s.begin, until,
                       item.kind != "function" ? !lang.c : s.equals || s.arrow, s.owner);
        s = {};
    }

    void word(size_t begin, size_t until) {
        auto& f = frames.back();
        auto& s = f.s;
        const auto name = view(begin, until);
        const bool path = before == ':' || before == '.';
        if (s.decorator && begin != end) s.decorator = false;
        if (s.first.empty() && !s.decorator) s.first = name;
        s.last = name;
        s.last_at = begin;
        if (s.angles || s.decorator) return;
        if (s.kind == "impl" && lang.rust) {
            if (name == "for") s.name = {};
            else if (name == "where") s.angles = 1;     // Nothing after this names the type.
            else { s.name = name; s.name_at = begin; }
            return;
        }
        if (auto keyword = keywords.find(name); keyword != keywords.end() && !path && s.name.empty()) {
            if (s.equals) {
                s.function_value |= name == "function" || name == "func" || name == "fun" || name == "class";
                return;
            }
            if (!(s.kind == "enum" && (name == "class" || name == "struct"))) s.kind = keyword->second;
            s.callee = {};
            return;
        }
        if (s.kind.empty()) return;
        if (s.name.empty()) {
            if (lang.c && attribute(name)) return;
            if (name == "extends" || name == "implements" || s.equals || s.closed) return;
            s.name = name;
            s.name_at = begin;
        } else if (s.kind == "module" && path) {
            s.name = name;
            s.name_at = begin;
        } else if (lang.go && s.kind == "type" && !s.equals && (name == "struct" || name == "interface")) {
            s.kind = name;
        }
    }

    void open_bracket(size_t i, char c) {
        auto& s = frames.back().s;
        if (c == '(' && !s.decorator && s.callee.empty() && !s.equals) {
            auto name = s.last;
            auto at = s.last_at;
            if (before == '>' && !s.before_angle.empty()) { name = s.before_angle; at = s.angle_at; }
            const bool direct = before == '>' || (s.last_at + s.last.size() == end && !s.last.empty());
            const bool keyword = keywords.contains(name);
            if (s.kind == "function" && (!direct || keyword)) {
                // `func (r *T) Name(` in Go has the receiver first. Otherwise the function has no name.
                if (!(lang.go && s.first == "func" && frames.size() == 1) && s.name.empty()) {
                    s.kind = {};
                    s.function_value = true;
                }
            } else if (direct && !attribute(name) && (!keyword || lang.js)) {
                s.callee = name;
                s.callee_at = at;
                if (s.kind == "function") { s.name = name; s.name_at = at; }
                if (lang.c && at > 2 && code[at - 1] == ':' && code[at - 2] == ':') {
                    auto stop = at - 2, start = stop;
                    while (start && name_character(code[start - 1])) --start;
                    s.owner = view(start, stop);
                }
            }
        }
        s.decorator = false;
        frames.push_back({.open = c, .lists = false, .object = false, .type = false, .inside = false,
                          .definition = frames.back().definition, .start = i, .s = {}});
    }

    void open_brace(size_t i) {
        auto& f = frames.back();
        auto& s = f.s;
        const bool value = before && (arrow ? false : string_view("(=:,[?|&").find(before) != none);
        // In C++, `: size{n}` before the body of a constructor.
        const bool member = lang.c && s.list && (name_character(before) || before == '>');
        const bool inside = lang.js && s.kind != "variable" && (s.angles || (before == ':' && !s.callee.empty()));
        Found item = member || inside || s.definition >= 0 ? Found{} : found(f, true);
        Frame inner{.open = '{', .lists = false, .object = lang.js && (value || s.last == "return"), .type = false,
                    .inside = inside, .definition = f.definition, .start = i, .s = {}};
        if (!item.name.empty()) {
            const int id = define(item.kind, item.name, item.at, s.begin, i + 1, true, s.owner);
            if (id >= 0) {
                inner.definition = id;
                if (item.expression) s.definition = id;
            }
            inner.type = item.kind != "function" && item.kind != "variable" && item.kind != "module";
            inner.lists = inner.type || item.kind == "module";
            s.closed = !item.expression;
        } else {
            inner.lists = f.lists && (s.first == "extern" || s.first == "namespace" || s.first == "companion") && !s.equals;
        }
        ++braces;
        frames.push_back(std::move(inner));
    }

    void close(size_t i, char c) {
        if (c == '}') {
            if (!braces) return;
            while (frames.back().open != '{') frames.pop_back();
            finish(frames.back(), end);
            const auto done = frames.back();
            frames.pop_back();
            --braces;
            auto& f = frames.back();
            auto& s = f.s;
            if (done.definition >= 0 && done.definition != f.definition && s.definition != done.definition)
                out.definitions[static_cast<size_t>(done.definition)].end = i + 1;
            if (s.closed) {
                s = {};
            } else if (!done.inside && f.open != '(' && f.open != '[' && s.definition < 0 && !s.equals && !s.list && !s.arrow &&
                       !(f.object && !s.colon.empty())) {
                s = {};
            }
            return;
        }
        if (frames.back().open != (c == ')' ? '(' : '[')) return;
        const auto done = frames.back();
        frames.pop_back();
        auto& s = frames.back().s;
        if (c == ')' && lang.go && frames.size() == 1 && s.kind == "function" && s.name.empty()) {
            // The receiver ends with its type.
            auto stop = i;
            while (stop > done.start && !name_character(code[stop - 1])) --stop;
            auto start = stop;
            while (start > done.start && name_character(code[start - 1])) --start;
            s.owner = view(start, stop);
        }
        if (c == ']' && s.inner) s = {};
    }

    void sign(size_t i, char c) {
        auto& f = frames.back();
        auto& s = f.s;
        const char next = i + 1 < code.size() ? code[i + 1] : '\0';
        if (s.decorator && c != '.') s.decorator = false;
        if (c == '@') s.decorator = true;
        else if (c == '!' && lang.rust && before == '#' && s.begin == end - 1) s.inner = true;
        else if (c == '<') {
            if ((i == end && name_character(before)) || s.last == "template") {
                if (!s.angles++) { s.before_angle = s.last; s.angle_at = s.last_at; }
            }
        } else if (c == '>') {
            if (before == '=' && i == end) s.arrow |= !s.angles;
            else if (before != '-' && s.angles) --s.angles;
        } else if (c == ':') {
            if (next == ':' || (before == ':' && i == end)) return;
            if (s.colon.empty() && !s.equals && !s.angles) { s.colon = s.last; s.colon_at = s.last_at; }
            s.list |= lang.c && !s.callee.empty();
            if (lang.c && (s.last == "public" || s.last == "private" || s.last == "protected") && s.last == s.first) {
                s = {};
                return;
            }
        } else if (c == '=') {
            if (next == '=' || next == '>' || (i == end && string_view("=!<>+-*/%&|^").find(before) != none && before)) return;
            if (!s.equals) { s.equal = s.last; s.equal_at = s.last_at; }
            s.equals = true;
        }
        // A word such as `type` that is not followed by a name was not a keyword.
        if (!s.kind.empty() && s.name.empty() && !s.angles && s.kind != "function" && s.kind != "impl" && c != '*' &&
            c != '<' && c != '>' && c != '!' && c != '&') s.kind = {};
    }

    // Whether a statement goes on in the next line, where `c` comes first.
    bool goes_on(char c) const {
        return arrow || string_view("=,+-*/%&|<?:.([{!~^").find(before) != none ||
               string_view(".?:+*/%&|=,)]{<>").find(c) != none;
    }

public:
    Blocks(const string& text, const Language& lang, Outline& out)
        : text(text), code(out.code), lang(lang), out(out), keywords(words_of(lang)) {}

    void run() {
        size_t ignored = 0;     // Open brackets past the limit.
        bool new_line = false;
        for (size_t i = 0; i < code.size();) {
            const char c = code[i];
            if (c == '\n') { new_line = true; ++i; continue; }
            if (blank(c)) { ++i; continue; }
            if (ignored) {
                if (c == '(' || c == '[' || c == '{') ++ignored;
                if (c == ')' || c == ']' || c == '}') --ignored;
                end = ++i;
                before = c;
                continue;
            }
            const bool opens = c == '(' || c == '[' || c == '{', closes = c == ')' || c == ']' || c == '}';
            if (new_line && lang.line_ends() && (!frames.back().open || frames.back().open == '{') &&
                frames.back().s.begin != none && !goes_on(c)) {
                auto& s = frames.back().s;
                // A decorator belongs to what comes after it.
                if (text[s.begin] == '@' && s.kind.empty()) {
                    const auto begin = s.begin;
                    s = {};
                    s.begin = begin;
                }
                else finish(frames.back(), end);
            }
            new_line = false;
            if (!closes && c != ';' && c != ',' && frames.back().s.begin == none) frames.back().s.begin = i;
            size_t next = i + 1;
            if (name_character(c)) {
                while (next < code.size() && name_character(code[next])) ++next;
                word(i, next);
            } else if (opens) {
                if (frames.size() == most_open) {
                    out.complete = false;
                    ignored = 1;
                } else if (c == '{') open_brace(i);
                else open_bracket(i, c);
            } else if (closes) {
                close(i, c);
            } else if (c == ';') {
                finish(frames.back(), next);
            } else if (c == ',' && (frames.back().open == '(' || frames.back().open == '[' || frames.back().object)) {
                finish(frames.back(), end);
            } else {
                sign(i, c);
            }
            arrow = c == '>' && before == '=' && i == end;
            before = code[next - 1];
            end = i = next;
        }
        while (!frames.empty()) {
            finish(frames.back(), end);
            if (frames.back().definition >= 0) {
                auto& item = out.definitions[static_cast<size_t>(frames.back().definition)];
                item.end = std::max(item.end, end);
            }
            frames.pop_back();
        }
    }
};

// Python and Ruby: a definition goes on while lines are indented more than its first one.
void indented(const string& text, const Language& lang, Outline& out) {
    const auto& code = out.code;
    struct Open { size_t indent, id; };
    std::vector<Open> open;
    size_t depth = 0, literal = 0, last = 0, decorated = none;
    for (size_t start = 0; start < code.size();) {
        const auto stop = std::min(code.find('\n', start), code.size());
        while (literal < out.literals.size() && out.literals[literal].end < start) ++literal;
        const bool inside = depth || (literal < out.literals.size() && out.literals[literal].begin < start);
        size_t i = start, indent = 0;
        for (; i < stop && blank(code[i]); ++i) indent = code[i] == '\t' ? indent / 8 * 8 + 8 : indent + 1;
        if (i < stop) {
            if (!inside) {
                auto rest = string_view(code).substr(i, stop - i);
                const bool closing = lang.ruby && rest.starts_with("end") && (rest.size() == 3 || !name_character(rest[3]));
                while (!open.empty() && open.back().indent >= indent) {
                    const bool own = closing && open.back().indent == indent;
                    out.definitions[open.back().id].end = own ? stop : last;
                    open.pop_back();
                    if (own) break;
                }
                if (rest[0] == '@' && lang.python) {
                    if (decorated == none) decorated = i;
                } else {
                    const auto begin = decorated == none ? i : decorated;
                    decorated = none;
                    auto take = [&] {
                        while (i < stop && blank(code[i])) ++i;
                        const auto from = i;
                        while (i < stop && name_character(code[i])) ++i;
                        return std::pair{from, string_view(text).substr(from, i - from)};
                    };
                    auto [at, name] = take();
                    if (lang.python && name == "async") std::tie(at, name) = take();
                    string_view kind = name == "def" ? "function" : name == "class" ? "class"
                                     : lang.ruby && name == "module" ? "module" : "";
                    if (!kind.empty()) {
                        std::tie(at, name) = take();
                        while (lang.ruby && i < stop && (code[i] == '.' || code[i] == ':')) { ++i; std::tie(at, name) = take(); }
                    } else {
                        while (i < stop && blank(code[i])) ++i;
                        if (lang.python && !indent && i < stop && !control(name) &&
                            (code[i] == ':' || (code[i] == '=' && (i + 1 == stop || code[i + 1] != '=')))) kind = "variable";
                    }
                    if (!kind.empty() && !name.empty() && name.size() <= 192) {
                        if (out.definitions.size() < most_items) {
                            out.definitions.push_back({name, kind, {}, begin, stop, at, true});
                            open.push_back({indent, out.definitions.size() - 1});
                            if (lang.ruby && rest.ends_with("end")) open.pop_back();
                        } else out.complete = false;
                    }
                }
            }
            for (size_t k = start; k < stop; ++k) {
                if (code[k] == '(' || code[k] == '[' || code[k] == '{') ++depth;
                else if ((code[k] == ')' || code[k] == ']' || code[k] == '}') && depth) --depth;
                if (!blank(code[k])) last = k + 1;
            }
        }
        start = stop + 1;
    }
    for (const auto& item : open) out.definitions[item.id].end = last;
}

void find_calls(const string& text, const Language& lang, Outline& out) {
    const auto& code = out.code;
    std::unordered_set<size_t> defined;
    for (const auto& item : out.definitions) defined.insert(item.name_at);
    const auto& keywords = words_of(lang);
    char before = 0, earlier = 0;
    for (size_t i = 0; i < code.size();) {
        if (!name_character(code[i])) {
            if (lang.rust && code[i] == '#' && (code.compare(i, 2, "#[") == 0 || code.compare(i, 3, "#![") == 0)) {
                size_t depth = 0;
                do {
                    if (code[i] == '[') ++depth;
                    if (code[i] == ']') --depth;
                } while (++i < code.size() && (depth || code[i - 1] != ']'));
                before = ']';
                continue;
            }
            if (!blank(code[i]) && code[i] != '\n') { earlier = before; before = code[i]; }
            ++i;
            continue;
        }
        const auto begin = i;
        while (i < code.size() && name_character(code[i])) ++i;
        const auto name = string_view(text).substr(begin, i - begin);
        bool member = before == '.' || (before == '>' && earlier == '-');
        earlier = before = code[i - 1];
        auto next = i;
        // The bracket can be on another line where a line end does not end a statement.
        auto pass = [&](size_t at) {
            while (at < code.size() && (blank(code[at]) || ((lang.js || lang.rust) && code[at] == '\n'))) ++at;
            return at;
        };
        if (lang.js || lang.rust) {
            // The types in invoke<Reply>(...), invoke <Reply>(...) and parse::<Reply>(...).
            auto angle = pass(next);
            if (lang.rust && code.compare(angle, 3, "::<") == 0) angle += 2;
            else if (lang.rust) angle = next;
            if (angle < code.size() && code[angle] == '<' && (lang.js || angle != next)) {
                const auto most = std::min(code.size(), angle + 256);
                int depth = 0;
                for (auto at = angle; at < most; ++at) {
                    if (code[at] == '<') ++depth;
                    if (code[at] == '>' && !--depth) { next = at + 1; break; }
                    if (code[at] == ';' || code[at] == '(' || code[at] == '=') break;
                }
            }
        }
        next = pass(next);
        // Called only if it is there.
        if (lang.js && code.compare(next, 2, "?.") == 0)
            if (const auto open = pass(next + 2); open < code.size() && (code[open] == '(' || code[open] == '[')) next = open;
        string_view called = name;
        size_t at = begin;
        // A method read by a text, as in ipcMain['on'](...). The quotes stay in the masked code.
        if (lang.js && next < code.size() && code[next] == '[') {
            auto inner = pass(next + 1);
            if (inner < text.size() && (text[inner] == '\'' || text[inner] == '"')) {
                const char quote = text[inner];
                auto end = inner + 1;
                while (end < text.size() && text[end] != quote && text[end] != '\n' && end - inner <= 193) ++end;
                const auto method = string_view(text).substr(inner + 1, end > inner + 1 ? end - inner - 1 : 0);
                auto close = end < text.size() && text[end] == quote ? pass(end + 1) : code.size();
                bool named = !method.empty() && method.size() <= 192 && !digit(method[0]);
                for (char c : method) named = named && name_character(c);
                if (close < code.size() && code[close] == ']' && named) {
                    auto after = pass(close + 1);
                    if (code.compare(after, 2, "?.") == 0)
                        if (const auto open = pass(after + 2); open < code.size() && code[open] == '(') after = open;
                    if (after < code.size() && code[after] == '(') {
                        called = method;
                        at = next;
                        member = true;
                        next = after;
                    }
                }
            }
        }
        // A line that starts with '(' is not the rest of the name before it, as in text of a component.
        const bool starts_line = next < code.size() && code[next] == '(' && (!next || code[next - 1] == '\n' || code[next - 1] == '\r');
        if (next >= code.size() || code[next] != '(' || starts_line || called.size() > 192 || digit(called[0]) || control(called) ||
            attribute(called) || keywords.contains(called) || (called == name && defined.contains(begin))) continue;
        if (out.calls.size() == most_items) {
            out.complete = false;
            return;
        }
        out.calls.push_back({called, at, next, 0, -1, member});
    }
}

}

void settle(string_view text, Outline& out) {
    const auto starts = line_starts(text);
    auto line_of = [&](size_t at) {
        return static_cast<int>(std::ranges::upper_bound(starts, at) - starts.begin());
    };
    auto& items = out.definitions;
    std::ranges::stable_sort(items, [](const auto& a, const auto& b) {
        return a.begin != b.begin ? a.begin < b.begin : a.end > b.end;
    });
    std::vector<int> around;
    size_t call = 0;
    // The innermost function around the calls before `until`.
    auto own = [&](size_t until) {
        for (; call < out.calls.size() && out.calls[call].at < until; ++call) {
            auto& item = out.calls[call];
            item.line = line_of(item.at);
            while (!around.empty() && items[static_cast<size_t>(around.back())].end <= item.at) around.pop_back();
            for (int id = around.empty() ? -1 : around.back(); id >= 0; id = items[static_cast<size_t>(id)].parent)
                if (items[static_cast<size_t>(id)].kind == "function") { item.owner = id; break; }
        }
    };
    for (size_t i = 0; i < items.size(); ++i) {
        auto& item = items[i];
        own(item.begin);
        while (!around.empty() && items[static_cast<size_t>(around.back())].end <= item.begin) around.pop_back();
        item.parent = around.empty() ? -1 : around.back();
        item.first = line_of(item.begin);
        item.line = line_of(item.name_at);
        item.last = line_of(item.end ? item.end - 1 : 0);
        around.push_back(static_cast<int>(i));
    }
    own(none);
}

bool name_character(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || digit(c) || c == '_' || c == '$' ||
           static_cast<unsigned char>(c) >= 128;
}

std::vector<size_t> line_starts(string_view text) {
    std::vector<size_t> starts{0};
    for (size_t i = text.find('\n'); i != string_view::npos && i + 1 < text.size(); i = text.find('\n', i + 1))
        starts.push_back(i + 1);
    return starts;
}

string_view source_language(string_view path) {
    static const std::unordered_map<string_view, string_view> names{
        {"rs", "rust"}, {"ts", "javascript"}, {"tsx", "javascript"}, {"mts", "javascript"}, {"cts", "javascript"},
        {"js", "javascript"}, {"jsx", "javascript"}, {"mjs", "javascript"}, {"cjs", "javascript"}, {"vue", "javascript"},
        {"svelte", "javascript"}, {"go", "go"}, {"java", "java"}, {"kt", "kotlin"}, {"kts", "kotlin"}, {"cs", "csharp"},
        {"swift", "swift"}, {"scala", "scala"}, {"php", "php"}, {"c", "c"}, {"h", "cpp"}, {"cc", "cpp"}, {"cpp", "cpp"},
        {"cxx", "cpp"}, {"hh", "cpp"}, {"hpp", "cpp"}, {"hxx", "cpp"}, {"py", "python"}, {"pyi", "python"}, {"rb", "ruby"}};
    const auto file = path.substr(path.rfind('/') + 1);
    const auto dot = file.rfind('.');
    if (dot == string_view::npos || !dot) return {};
    auto found = names.find(lower(string(file.substr(dot + 1))));
    return found == names.end() ? string_view{} : found->second;
}

bool same_family(string_view one, string_view other) {
    auto family = [](string_view name) {
        return name == "cpp" ? string_view("c") : name == "kotlin" || name == "scala" ? string_view("java") : name;
    };
    return family(one) == family(other);
}

Outline outline(string_view path, const string& text) {
    Outline out;
    const Language lang(source_language(path));
    if (lang.name.empty()) return out;
    Mask(text, lang, out).run();
    if (lang.python || lang.ruby) indented(text, lang, out);
    else Blocks(text, lang, out).run();
    find_calls(text, lang, out);
    settle(text, out);
    return out;
}

// The C, C++, JavaScript, Python and Ruby parser stays in structure.cpp. Tests that
// link outline.cpp without structure.cpp keep the textual outline.
Outline parsed_outline_structure(string_view path, const string& text);
#ifndef BRANCHLORE_STRUCTURE
Outline parsed_outline_structure(string_view path, const string& text) {
    return outline(path, text);
}
#endif

Outline parsed_outline(string_view path, const string& text) {
    if (rust_ts_path(path)) {
        auto out = outline(path, text);
        rust_ts_extract(path, text, out);
        return out;
    }
    return parsed_outline_structure(path, text);
}
}
