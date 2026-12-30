#include "adapters/structure.hpp"
#include "adapters/arch_report.hpp"
#include "adapters/outline.hpp"
#include "adapters/sqlite.hpp"
#include "core/code_map.hpp"
#include "core/fuzzy.hpp"
#include "core/parallel.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <climits>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <time.h>
#include "adapters/posix.hpp"

#ifdef BRANCHLORE_TREE_SITTER
#include "adapters/parser_heap.hpp"
#include "syntax_rules.hpp"
#include <tree_sitter/api.h>
extern "C" {
const TSLanguage* tree_sitter_c();
const TSLanguage* tree_sitter_cpp();
const TSLanguage* tree_sitter_ruby();
const TSLanguage* tree_sitter_javascript();
const TSLanguage* tree_sitter_python();
}
#endif

namespace lore {
namespace {
using Lines = std::vector<const Span*>;
constexpr size_t fact_limit = 65536;
// What is parsed at most: files, bytes in all, and bytes of one file.
constexpr size_t most_files = 2048, most_parsed = 32 * 1024 * 1024, most_file = 1024 * 1024;

// Symbols and callers are views of the inventory. The other views are of literals.
struct Fact {
    const Span* source;
    string_view kind;
    string_view symbol;
    string_view basis;
    const Span* target = nullptr;
    string_view status;
    string_view caller;
    const Span* owner = nullptr;
};

const Span* line_of(const Lines& lines, int number) {
    auto it = std::lower_bound(lines.begin(), lines.end(), number, [](auto* s, int n) { return s->line < n; });
    return it != lines.end() && (!number || (*it)->line == number) ? *it : nullptr;
}

struct Graph {
    std::map<string_view, Lines> files;
    std::vector<Fact> facts;
    std::set<string> gaps;
    std::deque<string> storage; // Names that are not a view of the inventory.

    string_view keep(string_view name) { return storage.emplace_back(name); }

    const Span* line(string_view path, int number = 0) const {
        auto file = files.find(path);
        return file == files.end() ? nullptr : line_of(file->second, number);
    }

    bool add(const Span* s, string_view kind, string_view name, string_view basis,
             const Span* target = nullptr, string_view status = {}) {
        if (!s || name.size() > 192 || facts.size() == fact_limit) {
            gaps.insert("extraction_limit");
            return false;
        }
        facts.push_back({s, kind, name, basis, target, status, {}});
        return true;
    }

    const Span* relative(string_view from, string_view name) const {
        if (name.empty() || name.size() > 2048 || name.front() == '/') return nullptr;
        // Lexical normalization only: no filesystem access, including for ../ imports.
        return line((fs::path(from).parent_path() / name).lexically_normal().generic_string());
    }
};

string_view filename(string_view path) {
    return path.substr(path.rfind('/') + 1);
}

// As fs::path::extension: a leading dot starts a name, not an extension.
string_view extension(string_view path) {
    auto name = filename(path);
    auto dot = name.rfind('.');
    return dot == string_view::npos || dot == 0 ? string_view{} : name.substr(dot);
}

string_view format(string_view path) {
    auto ext = extension(path);
    if (ext == ".c") return "c";
    if (ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".C" ||
        ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx") return "cpp";
    if (ext == ".rb") return "ruby";
    if (ext == ".js" || ext == ".mjs" || ext == ".cjs" || ext == ".jsx") return "javascript";
    if (ext == ".py") return "python";
    if (filename(path) == "CMakeLists.txt") return "cmake";
    if (filename(path) == "package.json") return "package";
    return "text";
}

// Languages whose code can call each other directly.
string_view family(string_view path) {
    auto lang = format(path);
    return lang == "cpp" ? "c" : lang;
}

constexpr auto identifiers = [] {
    std::array<bool, 256> table{};
    for (int c = 0; c < 256; ++c)
        table[c] = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                   c == '$' || c >= 128;
    return table;
}();

bool identifier(char c) {
    return identifiers[static_cast<unsigned char>(c)];
}

template<class Visit>
void words(string_view text, Visit visit) {
    for (size_t pos = 0; pos < text.size();) {
        if (!identifier(text[pos])) { ++pos; continue; }
        auto start = pos++;
        while (pos < text.size() && identifier(text[pos])) ++pos;
        if (pos - start <= 192) visit(text.substr(start, pos - start));
    }
}

#ifdef BRANCHLORE_TREE_SITTER
TSNode field(TSNode node, string_view name) {
    return ts_node_is_null(node) ? TSNode{} :
        ts_node_child_by_field_name(node, name.data(), static_cast<uint32_t>(name.size()));
}

string_view type(TSNode node) {
    return ts_node_is_null(node) ? "" : ts_node_type(node);
}

// Visits named children until `visit` returns false. Asking for each by number would start over every time.
template<class Visit>
void children(TSNode node, Visit visit) {
    auto cursor = ts_tree_cursor_new(node);
    std::unique_ptr<TSTreeCursor, decltype(&ts_tree_cursor_delete)> held(&cursor, ts_tree_cursor_delete);
    if (!ts_tree_cursor_goto_first_child(&cursor)) return;
    do {
        auto child = ts_tree_cursor_current_node(&cursor);
        if (ts_node_is_named(child) && !visit(child)) return;
    } while (ts_tree_cursor_goto_next_sibling(&cursor));
}

TSNode declarator(TSNode node) {
    for (int i = 0; i < 12; ++i) {
        if (type(node) == "identifier" || type(node) == "field_identifier" ||
            type(node) == "type_identifier") return node;
        node = field(node, type(node) == "qualified_identifier" ? "name" : "declarator");
        if (ts_node_is_null(node)) break;
    }
    return {};
}

constexpr std::array<string_view, 4> kinds{"defines", "declares", "possible_call", "imports"};

// A fact as offsets into the file it came from, so it can be stored and read back without copying.
// It holds nothing that depends on another file. `caller` and `owner_line` are set for calls.
// `from M import N` in Python has one record for M and one for each N, with M as its `caller`.
struct Record {
    int line = 0, kind = 0;
    bool flag = false; // A call through an unknown object, or an import relative to its own file.
    uint32_t begin = 0, size = 0;
    int owner_line = 0;
    uint32_t caller = 0, caller_size = 0;
    auto operator<=>(const Record&) const = default;
};

struct Parsed {
    bool complete = false;
    std::vector<string> gaps;
    std::vector<Record> records;

    void gap(const char* name) {
        if (std::ranges::find(gaps, name) == gaps.end()) gaps.emplace_back(name);
    }
};

struct Extractor {
    Parsed& out;
    string_view text, lang;
    // The nodes around the current one, outermost first. Asking a node for its parent searches from the
    // root, which deeply nested input would turn into quadratic work.
    std::vector<TSNode> around;

    string_view value(TSNode n) const {
        if (ts_node_is_null(n)) return {};
        auto start = ts_node_start_byte(n);
        return text.substr(start, ts_node_end_byte(n) - start);
    }

    TSNode parent(size_t up = 0) const {
        return up < around.size() ? around[around.size() - 1 - up] : TSNode{};
    }

    Record& record(TSNode n, int kind, bool flag) {
        auto start = ts_node_start_byte(n);
        return out.records.emplace_back(Record{static_cast<int>(ts_node_start_point(n).row) + 1, kind, flag, start,
                                               ts_node_end_byte(n) - start});
    }

    void symbol(TSNode name, int kind, bool dynamic);
    void visit(TSNode node);
    void python(TSNode node, string_view kind);
};

void Extractor::visit(TSNode node) {
    auto kind = type(node);
    if (lang == "python") return python(node, kind);
    TSNode name{}, source{};
    int relation = 0;
    bool dynamic = false, relative = false;
    if (kind == "function_definition" || kind == "type_definition") {
        name = declarator(node);
    } else if (kind == "function_declarator") {
        auto outer = type(parent());
        if (outer != "declaration" && outer != "field_declaration") return;
        name = declarator(node);
        relation = 1;
    } else if (kind == "class_specifier" || kind == "struct_specifier" || kind == "enum_specifier") {
        name = field(node, "name");
        if (ts_node_is_null(field(node, "body"))) relation = 1;
    } else if (kind == "preproc_def" || kind == "preproc_function_def" ||
               kind == "method" || kind == "singleton_method" || kind == "module" ||
               kind == "class" || kind == "method_definition" || kind == "class_declaration" ||
               kind == "function_declaration" || kind == "generator_function_declaration" ||
               kind == "variable_declarator") {
        name = field(node, "name");
    } else if (kind == "preproc_include") {
        source = field(node, "path");
        relative = true;
    } else if (kind == "import_statement" || kind == "export_statement") {
        source = field(node, "source");
    } else if (kind == "call" || kind == "call_expression") {
        name = field(node, kind == "call" ? "method" : "function");
        auto callee = value(name);
        if ((lang == "javascript" && (callee == "require" || callee == "import")) ||
            (lang == "ruby" && (callee == "require" || callee == "require_relative") &&
             ts_node_is_null(field(node, "receiver")))) {
            auto args = field(node, "arguments");
            if (!ts_node_is_null(args)) source = ts_node_named_child(args, 0);
            relative = callee == "require_relative";
            name = {};
        } else {
            relation = 2;
            dynamic = lang == "ruby" || type(name) != "identifier";
            if (type(name) == "member_expression") name = field(name, "property");
            else if (type(name) == "field_expression") name = field(name, "field");
            else if (type(name) == "qualified_identifier") name = field(name, "name");
        }
    } else {
        return;
    }
    if (!ts_node_is_null(source)) {
        record(source, 3, relative);
        auto literal = value(source);
        // An empty reference says that the import names no usable literal.
        if (!((type(source) == "string_literal" || type(source) == "string") &&
              literal.size() > 2 && literal.size() <= 2048 &&
              literal.find('\\') == string_view::npos && literal.find("#{") == string_view::npos))
            out.records.back().size = 0;
    } else if (!ts_node_is_null(name)) {
        symbol(name, relation, dynamic);
    }
}

// Records a definition or a call, and for a call the function around it.
void Extractor::symbol(TSNode name, int kind, bool dynamic) {
    auto spelling = value(name);
    if (spelling.empty() || !std::ranges::all_of(spelling, identifier)) {
        out.gap("unsupported_symbol");
        return;
    }
    auto& call = record(name, kind, dynamic);
    if (kinds[kind] != "possible_call") return;
    // Use syntax ancestry, not the preceding definition (which may be a sibling).
    for (size_t up = 0; up < 64 && up < around.size(); ++up) {
        auto node = parent(up);
        auto t = type(node);
        if (t == "lambda_expression" || t == "lambda") return;
        TSNode owner{};
        if (t == "function_definition") owner = lang == "python" ? field(node, "name") : declarator(node);
        else if (t == "method" || t == "singleton_method" || t == "method_definition" ||
                 t == "function_declaration" || t == "generator_function_declaration")
            owner = field(node, "name");
        else if (t == "arrow_function" || t == "function_expression" || t == "generator_function") {
            auto variable = parent(up + 1);
            if (type(variable) != "variable_declarator") return;
            owner = field(variable, "name");
        } else continue;
        auto id = value(owner);
        if (!id.empty() && id.size() <= 192 && std::ranges::all_of(id, identifier)) {
            call.owner_line = static_cast<int>(ts_node_start_point(owner).row) + 1;
            call.caller = ts_node_start_byte(owner);
            call.caller_size = static_cast<uint32_t>(id.size());
        }
        return;
    }
}

void Extractor::python(TSNode node, string_view kind) {
    auto module_of = [&](TSNode n) { return type(n) == "aliased_import" ? field(n, "name") : n; };
    if (kind == "function_definition") {
        // An overload is a signature. The function it describes is defined after it.
        bool overload = false;
        if (type(parent()) == "decorated_definition")
            children(parent(), [&](TSNode decorator) {
                if (type(decorator) == "decorator") {
                    auto name = value(ts_node_named_child(decorator, 0));
                    overload = name == "overload" || name.ends_with(".overload");
                }
                return !overload;
            });
        symbol(field(node, "name"), overload ? 1 : 0, false);
    } else if (kind == "class_definition") {
        symbol(field(node, "name"), 0, false);
    } else if (kind == "assignment") {
        auto left = field(node, "left");
        if (type(left) == "identifier" && type(parent(1)) == "module") symbol(left, 0, false);
    } else if (kind == "call") {
        auto callee = field(node, "function");
        if (type(callee) == "identifier") symbol(callee, 2, false);
        else if (type(callee) == "attribute") symbol(field(callee, "attribute"), 2, true);
    } else if (kind == "import_statement") {
        children(node, [&](TSNode child) {
            auto name = module_of(child);
            if (type(name) == "dotted_name") record(name, 3, false);
            return out.records.size() < fact_limit;
        });
    } else if (kind == "import_from_statement") {
        auto module = field(node, "module_name");
        if (ts_node_is_null(module)) return;
        record(module, 3, false);
        children(node, [&](TSNode child) {
            auto name = module_of(child);
            if (type(name) != "dotted_name" || ts_node_eq(child, module)) return true;
            auto& item = record(name, 3, false);
            item.caller = ts_node_start_byte(module);
            item.caller_size = ts_node_end_byte(module) - item.caller;
            return out.records.size() < fact_limit;
        });
    }
}


double cpu_seconds() {
    timespec now{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return static_cast<double>(now.tv_sec) + static_cast<double>(now.tv_nsec) / 1e9;
}

// Returns nothing if the text has an error or takes too much work. A file with an error is not used, and
// recovering from many can take long, so this stops at the first that it is told of. Work is counted in steps
// and bytes, so the same text gives the same facts on any machine. Some recovery work shows in neither, and for
// that there is a limit on time, far above what a file that parses needs. Everything here has to be safe to jump over.
TSTree* parse_tree(const string& text, const TSLanguage* language, const char*& gap) {
    static const bool counted = [] {
        ts_set_allocator([](size_t n) { return parser_heap().take(nullptr, n); },
                         [](size_t n, size_t each) { return parser_heap().zeroed(n, each); },
                         [](void* old, size_t n) { return parser_heap().take(old, n); }, Heap::release);
        return true;
    }();
    (void)counted;
    std::jmp_buf escape;
    // Real code takes about 100 bytes for each of its own.
    parser_heap().left = (16u << 20) + 512 * uint64_t{text.size()};
    parser_heap().escape = &escape;
    if (setjmp(escape)) {
        parser_heap().escape = nullptr;
        parser_heap().clear();
        gap = "parse_limit";
        return nullptr;
    }
    auto* parser = ts_parser_new();
    TSTree* tree = nullptr;
    if (!ts_parser_set_language(parser, language)) {
        gap = "grammar_unavailable";
    } else {
        TSInput input{};
        input.payload = const_cast<string*>(&text);
        input.read = [](void* data, uint32_t offset, TSPoint, uint32_t* bytes) -> const char* {
            const auto& s = *static_cast<const string*>(data);
            // In short pieces, because only asking for another one shows that text is read again.
            *bytes = offset < s.size() ? static_cast<uint32_t>(std::min<size_t>(s.size() - offset, 256)) : 0;
            parser_heap().spend(*bytes);
            return *bytes ? s.data() + offset : nullptr;
        };
        struct Progress {
            unsigned steps = 50000;
            bool error = false, late = false;
            double end = cpu_seconds() + 5;
        } progress;
        TSParseOptions options{&progress, [](TSParseState* state) {
            auto& p = *static_cast<Progress*>(state->payload);
            p.error |= state->has_error;
            p.late = cpu_seconds() > p.end;
            return p.error || p.late || --p.steps == 0;
        }};
        tree = ts_parser_parse_with_options(parser, nullptr, input, options);
        if (!tree) gap = progress.error ? "parse_error" : progress.late ? "parse_timeout" : "parse_limit";
    }
    ts_parser_delete(parser);
    parser_heap().escape = nullptr;
    return tree;
}

const TSLanguage* grammar(string_view lang) {
    return lang == "c" ? tree_sitter_c() : lang == "cpp" ? tree_sitter_cpp() : lang == "ruby" ? tree_sitter_ruby() :
           lang == "python" ? tree_sitter_python() : tree_sitter_javascript();
}

Parsed parse(const string& text, string_view lang) {
    Parsed out;
    const char* gap = nullptr;
    std::unique_ptr<TSTree, decltype(&ts_tree_delete)> tree(parse_tree(text, grammar(lang), gap), ts_tree_delete);
    if (!tree) {
        out.gap(gap);
        return out;
    }
    auto root = ts_tree_root_node(tree.get());
    if (ts_node_has_error(root)) {
        out.gap("parse_error");
        return out;
    }
    auto cursor = ts_tree_cursor_new(root);
    std::unique_ptr<TSTreeCursor, decltype(&ts_tree_cursor_delete)> held(&cursor, ts_tree_cursor_delete);
    Extractor extractor{out, text, lang, {}};
    while (out.records.size() < fact_limit) {
        auto node = ts_tree_cursor_current_node(&cursor);
        if (ts_node_is_named(node)) extractor.visit(node);
        if (ts_tree_cursor_goto_first_child(&cursor)) {
            extractor.around.push_back(node);
            continue;
        }
        while (!ts_tree_cursor_goto_next_sibling(&cursor)) {
            if (!ts_tree_cursor_goto_parent(&cursor)) {
                out.complete = true;
                return out;
            }
            extractor.around.pop_back();
        }
    }
    out.gap("extraction_limit");
    return out;
}

// Collects the definitions of a parsed file with the lines that they cover.
struct Extents {
    Outline& out;
    string_view text;
    std::vector<TSNode> around;

    void add(TSNode node, TSNode name, string_view kind, bool body = true) {
        if (ts_node_is_null(name)) return;
        const size_t at = ts_node_start_byte(name), stop = ts_node_end_byte(name);
        const auto spelling = text.substr(at, stop - at);
        if (spelling.empty() || spelling.size() > 192 || !std::ranges::all_of(spelling, identifier)) return;
        // What belongs to the definition can stand around it, such as decorators, `export` or `template<...>`.
        size_t up = 0;
        for (; up < around.size(); ++up) {
            const auto outer = around[around.size() - 1 - up];
            const auto t = type(outer);
            const bool list = t == "lexical_declaration" || t == "variable_declaration";
            if (t != "decorated_definition" && t != "template_declaration" && t != "export_statement" &&
                !(list && ts_node_named_child_count(outer) == 1)) break;
            node = outer;
        }
        string_view owner;
        if (at > 2 && text.substr(at - 2, 2) == "::") {
            auto start = at - 2;
            while (start && identifier(text[start - 1])) --start;
            owner = text.substr(start, at - 2 - start);
        }
        out.definitions.push_back({spelling, kind, owner, ts_node_start_byte(node), ts_node_end_byte(node), at, body});
    }

    void visit(TSNode node) {
        const auto t = type(node);
        const bool in_class = !around.empty() && type(around.back()) == "class_body";
        auto name = [&] { return field(node, "name"); };
        auto is_function = [](TSNode value) {
            auto kind = type(value);
            return kind == "arrow_function" || kind == "function_expression" || kind == "generator_function";
        };
        if (t == "function_definition") {
            auto plain = name(), inner = field(node, "declarator");
            // `const T& name()` has its declarator inside of one without a name for it.
            while (type(inner) == "reference_declarator" || type(inner) == "pointer_declarator")
                inner = type(inner)[0] == 'r' ? ts_node_named_child(inner, 0) : field(inner, "declarator");
            // `= delete` and `= default` have no body.
            add(node, ts_node_is_null(plain) ? declarator(inner) : plain, "function", !ts_node_is_null(field(node, "body")));
        } else if (t == "function_declaration" || t == "generator_function_declaration" || t == "method_definition" ||
                   t == "method" || t == "singleton_method" || t == "preproc_function_def") add(node, name(), "function");
        else if (t == "class_declaration" || t == "class_definition" || t == "class") add(node, name(), "class");
        else if (t == "module" && !around.empty()) add(node, name(), "module");
        else if (t == "namespace_definition") add(node, name(), "module");
        else if (t == "type_definition") add(node, declarator(node), "type");
        else if (t == "class_specifier" || t == "struct_specifier" || t == "union_specifier" || t == "enum_specifier") {
            if (!ts_node_is_null(field(node, "body")))
                add(node, name(), t == "class_specifier" ? "class" : t == "enum_specifier" ? "enum" : "struct");
        } else if (t == "variable_declarator") {
            const auto outer = around.size() > 1 ? type(around[around.size() - 2]) : string_view{};
            if (is_function(field(node, "value"))) add(node, name(), "function");
            else if (outer == "program" || outer == "export_statement") add(node, name(), "variable");
        } else if (t == "field_definition" && in_class) {
            if (is_function(field(node, "value"))) add(node, field(node, "property"), "function");
        } else if (t == "pair") {
            if (is_function(field(node, "value"))) add(node, field(node, "key"), "function");
        } else if (t == "assignment" && around.size() == 2) {
            auto left = field(node, "left");
            if (type(left) == "identifier") add(node, left, "variable");
        }
    }
};

// Where a Python import leads, by the file layout alone: no sys.path, installed package or import hook.
const Span* python_module(const Graph& graph, string_view from, string_view module, string_view name) {
    const auto dots = std::min(module.find_first_not_of('.'), module.size());
    string rest(module.substr(dots));
    if (!std::ranges::all_of(rest, [](char c) { return identifier(c) || c == '.'; })) return nullptr;
    std::ranges::replace(rest, '.', '/');
    if (!name.empty()) (rest += rest.empty() ? "" : "/") += name;
    auto above = [](string_view inner) {
        auto slash = inner.rfind('/');
        return inner.substr(0, slash == string_view::npos ? 0 : slash);
    };
    auto look = [&](string_view base) -> const Span* {
        string path(base);
        if (!path.empty() && !rest.empty()) path += '/';
        path += rest;
        if (!rest.empty())
            if (auto* line = graph.line(path + ".py")) return line;
        return graph.line(path.empty() ? "__init__.py" : path + "/__init__.py");
    };
    auto dir = above(from);
    if (dots) {
        for (size_t up = 1; up < dots; ++up) {
            if (dir.empty()) return nullptr;
            dir = above(dir);
        }
        return look(dir);
    }
    // An absolute import starts where the importer's own package starts, not inside that package.
    while (!dir.empty() && graph.files.contains(string(dir) + "/__init__.py")) dir = above(dir);
    for (auto base : {dir, string_view{}, string_view("src")}) if (auto* line = look(base)) return line;
    return nullptr;
}

// Adds what one file says, resolving its imports against the files that exist now.
bool apply(Graph& graph, string_view path, string_view text, string_view lang, const Parsed& parsed) {
    for (const auto& gap : parsed.gaps) graph.gaps.insert(gap);
    const auto& lines = graph.files.at(path);
    for (const auto& r : parsed.records) {
        auto* source = line_of(lines, r.line);
        auto value = text.substr(r.begin, r.size);
        // A stored parse has to agree with the text about where each name is.
        if (source && source->source) {
            const auto start = static_cast<size_t>(source->text.data() - text.data());
            if (r.begin < start || r.begin > start + source->text.size()) throw Error("storage_corrupt");
        }
        if (kinds[r.kind] == "imports" && lang == "python") {
            auto module = text.substr(r.caller, r.caller_size);
            auto* target = module.empty() ? python_module(graph, path, value, {})
                                          : python_module(graph, path, module, value);
            // An imported name is usually something inside the module, which has its own record.
            if ((!target && !module.empty()) || (target && target->path == path)) continue;
            graph.add(source, "imports", {}, "syntactic", target, target ? "module_candidate" : "unresolved");
        } else if (kinds[r.kind] == "imports") {
            const Span* target = nullptr;
            string_view status = "unresolved";
            if (value.size() == 1) throw Error("storage_corrupt"); // A literal has two quotes.
            if (!value.empty()) {
                auto ref = value.substr(1, value.size() - 2);
                if (r.flag || (lang == "javascript" && (ref.starts_with("./") || ref.starts_with("../")))) {
                    target = graph.relative(path, ref);
                    if (target) status = "literal_path";
                    else if (lang == "ruby" || lang == "javascript") {
                        target = graph.relative(path, string(ref) + (lang == "ruby" ? ".rb" : ".js"));
                        if (target) status = "extension_candidate";
                    }
                }
            }
            graph.add(source, "imports", {}, "syntactic", target, status);
        } else if (graph.add(source, kinds[r.kind], value, "syntactic", nullptr, r.flag ? "dynamic_unknown" : "") &&
                   r.owner_line) {
            graph.facts.back().caller = text.substr(r.caller, r.caller_size);
            graph.facts.back().owner = line_of(lines, r.owner_line);
        }
        if (graph.facts.size() == fact_limit) {
            graph.gaps.insert("extraction_limit");
            return false;
        }
    }
    return parsed.complete;
}

// Stored as numbers: 1 if complete, the number of gaps, then eight per record. Gaps follow as words.
string pack(const Parsed& parsed) {
    string out = std::to_string(parsed.complete) + ' ' + std::to_string(parsed.gaps.size());
    for (const auto& r : parsed.records)
        for (int64_t n : {int64_t{r.line}, int64_t{r.kind}, int64_t{r.flag}, int64_t{r.begin}, int64_t{r.size},
                          int64_t{r.owner_line}, int64_t{r.caller}, int64_t{r.caller_size}})
            (out += ' ') += std::to_string(n);
    for (const auto& gap : parsed.gaps) (out += ' ') += gap;
    return out;
}

Parsed unpack(string_view stored, size_t text_size) {
    std::vector<uint32_t> numbers;
    const char* at = stored.data();
    const char* const end = at + stored.size();
    numbers.reserve(stored.size() / 3);
    while (at != end) {
        uint32_t n = 0;
        auto [next, error] = std::from_chars(at, end, n);
        if (error != std::errc{}) break;
        numbers.push_back(n);
        at = next;
        if (at != end && *at++ != ' ') throw Error("storage_corrupt");
    }
    if (numbers.size() < 2 || numbers[0] > 1 || (numbers.size() - 2) % 8) throw Error("storage_corrupt");
    Parsed out;
    out.complete = numbers[0];
    std::istringstream words(string(at, end));
    for (string gap; words >> gap;) out.gaps.push_back(gap);
    if (out.gaps.size() != numbers[1]) throw Error("storage_corrupt");
    out.records.reserve(numbers.size() / 8);
    for (size_t i = 2; i < numbers.size(); i += 8) {
        const auto* n = &numbers[i];
        auto inside = [&](uint32_t begin, uint32_t size) { return begin <= text_size && size <= text_size - begin; };
        if (n[0] > INT_MAX || n[1] >= kinds.size() || n[2] > 1 || n[5] > INT_MAX ||
            !inside(n[3], n[4]) || !inside(n[6], n[7])) throw Error("storage_corrupt");
        out.records.push_back({static_cast<int>(n[0]), static_cast<int>(n[1]), n[2] == 1, n[3], n[4],
                               static_cast<int>(n[5]), n[6], n[7]});
    }
    return out;
}

// Reads parsed files back by content, and parses the rest. Neither step looks at any other file.
std::vector<Parsed> parse_all(Database* db, const Inventory& inv, const std::vector<string_view>& paths) {
    std::vector<Parsed> out(paths.size());
    std::vector<std::pair<size_t, string>> missing;
    size_t bytes = 0;
    std::optional<Statement> cached;
    if (db) cached.emplace(*db, "SELECT facts FROM syntax_outputs WHERE path=? AND key=?");
    for (size_t i = 0; i < paths.size(); ++i) {
        string path(paths[i]);
        const auto& text = inv.files.at(path);
        // The rules cover this file and the pinned grammars, so a change to either parses again.
        string key = "syntax-v3:" BRANCHLORE_SYNTAX_RULES ":" + string(format(path)) + ":" + inv.hashes.at(path);
        if (cached) {
            cached->bind(1, path);
            cached->bind(2, key);
            if (cached->row()) out[i] = unpack(cached->text(0), text.size());
            else missing.emplace_back(i, std::move(key));
            cached->reset();
        } else missing.emplace_back(i, std::move(key));
        if (!missing.empty() && missing.back().first == i) bytes += text.size();
    }
    auto workers = static_cast<unsigned>(std::min({size_t{worker_limit()}, missing.size(), 1 + bytes / 32768}));
    parallel(missing.size(), workers, [&](unsigned, size_t n) {
        auto path = paths[missing[n].first];
        out[missing[n].first] = parse(inv.files.at(string(path)), format(path));
    });
    if (!db) return out;
    // Only for a file that is in the index, because its entry goes when the index drops the file.
    Statement save(*db, "INSERT OR REPLACE INTO syntax_outputs SELECT ?1,?2,?3 WHERE EXISTS(SELECT 1 FROM spans WHERE path=?1)");
    for (const auto& [i, key] : missing) {
        // These say something about this machine and not only about the text.
        if (std::ranges::any_of(out[i].gaps, [](const auto& gap) {
                return gap == "grammar_unavailable" || gap == "parse_timeout";
            })) continue;
        save.bind(1, paths[i]);
        save.bind(2, key);
        save.bind(3, pack(out[i]));
        save.write();
    }
    return out;
}
#else
void syntax(Graph& graph, string_view path, string_view lang) {
    graph.gaps.insert("grammar_unavailable");
    if (lang != "c" && lang != "cpp") return;
    // Literal C/C++ fallback: searchable leads only, never claimed resolution.
    const Span* owner = nullptr;
    string_view caller;
    auto ident = [](string_view value) {
        if (value.empty() || value.size() > 192) return false;
        if (!std::isalpha(static_cast<unsigned char>(value.front())) && value.front() != '_') return false;
        return std::ranges::all_of(value, identifier);
    };
    for (auto* span : graph.files.at(path)) {
        auto trimmed = span->text.substr(0, span->text.find("//"));
        auto paren = trimmed.find('(');
        if (paren != string_view::npos) {
            auto end = paren;
            while (end > 0 && std::isspace(static_cast<unsigned char>(trimmed[end - 1]))) --end;
            auto start = end;
            while (start > 0 && identifier(trimmed[start - 1])) --start;
            auto name = trimmed.substr(start, end - start);
            bool definition = trimmed.find("void ") != string_view::npos || trimmed.find("int ") != string_view::npos ||
                              trimmed.find("bool ") != string_view::npos || trimmed.find("auto ") != string_view::npos;
            if (definition && ident(name) && trimmed.find(';') == string_view::npos) {
                graph.add(span, "defines", name, "textual");
                owner = span;
                caller = name;
            }
        }
        words(trimmed, [&](string_view word) {
            auto pos = trimmed.find(string(word) + "(");
            if (pos == string_view::npos || !ident(word)) return;
            if (word == "if" || word == "for" || word == "while" || word == "switch" || word == "return" ||
                word == "sizeof") return;
            if (!caller.empty() && word == caller && trimmed.find("void ") != string_view::npos) return;
            if (graph.add(span, "possible_call", word, "textual") && owner) {
                graph.facts.back().caller = caller;
                graph.facts.back().owner = owner;
            }
        });
    }
}
#endif

// A deliberately small, literal-only subset. Never expand variables or run CMake.
void cmake(Graph& graph, string_view path) {
    std::vector<std::pair<string, const Span*>> args;
    string command;
    for (auto* s : graph.files.at(path)) {
        string line(s->text.substr(0, s->text.find('#')));
        if (command.empty()) {
            auto pos = line.find('(');
            if (pos == string::npos) continue;
            std::istringstream(line.substr(0, pos)) >> command;
            command = lower(command);
            line.erase(0, pos + 1);
            args.clear();
        }
        auto end = line.find(')');
        std::istringstream tokens(line.substr(0, end));
        string token;
        while (tokens >> token) {
            if (token.size() > 1 && token.front() == '"' && token.back() == '"')
                token = token.substr(1, token.size() - 2);
            if (args.size() < 1024) args.emplace_back(token, s);
            else graph.gaps.insert("manifest_limit");
        }
        if (end == string::npos) continue;
        if (!args.empty() && (command == "add_executable" || command == "add_library" ||
                              command == "target_sources" || command == "add_test")) {
            bool test = command == "add_test";
            size_t pos = test && args[0].first == "NAME" ? 1 : 0;
            if (pos < args.size() && args[pos].first.find_first_of("$;\"\\") == string::npos) {
                auto* location = args[pos].second;
                auto name = graph.keep(args[pos].first);
                graph.add(location, test ? "test" : "build_target", name, "declared");
                for (++pos; pos < args.size(); ++pos) {
                    const auto& [arg, from] = args[pos];
                    if (arg.find_first_of("$;\"\\") != string::npos) continue;
                    if (auto* target = graph.relative(path, arg))
                        graph.add(from, test ? "test_input" : "build_input", name, "declared", target);
                }
            }
        }
        command.clear();
    }
    if (!command.empty()) graph.gaps.insert("manifest_partial");
}

void scripts(Graph& graph, string_view path, const string& text) {
    boost::system::error_code ec;
    auto doc = json::parse(text, ec);
    if (ec || !doc.is_object()) {
        graph.gaps.insert("invalid_manifest");
        return;
    }
    auto* scripts = doc.as_object().if_contains("scripts");
    if (!scripts || !scripts->is_object()) return;
    size_t count = 0;
    for (auto& script : scripts->as_object()) {
        if (++count > 64) {
            graph.gaps.insert("manifest_limit");
            break;
        }
        if (!script.value().is_string() || script.key().size() > 192) continue;
        auto key = json::serialize(script.key());
        auto pos = text.find(key);
        if (pos == string::npos || text.find(key, pos + key.size()) != string::npos) {
            graph.gaps.insert("manifest_partial");
            continue;
        }
        int line = 1 + std::count(text.begin(), text.begin() + pos, '\n');
        graph.add(graph.line(path, line), "script", graph.keep(script.key()), "declared");
    }
}

json::object collect(Graph& graph, const Inventory& inv, const Index& index, Database* cache) {
    Lines* lines = nullptr;
    string_view current;
    for (const auto& s : index.spans) {
        if (!lines || current != s.path) {
            current = s.path;
            lines = inv.files.contains(string(current)) ? &graph.files[current] : nullptr;
        }
        if (lines) lines->push_back(&s);
        else current = {};
    }
    size_t parsed = 0, partial = 0, remaining = most_parsed, attempts = 0;
    struct Counts { size_t eligible = 0, parsed = 0; };
    std::map<string_view, Counts> counts;
    struct Entry { string_view path, lang; const string* text; size_t parsed; };
    std::vector<Entry> entries;
    std::vector<string_view> sources;
    for (const auto& [path, text] : inv.files) {
        auto lang = format(path);
        ++counts[lang].eligible;
        if (lang == "text" || !graph.files.contains(path)) continue;
        if (text.size() > most_file || text.size() > remaining || ++attempts > most_files) {
            graph.gaps.insert("extraction_limit");
            continue;
        }
        remaining -= text.size();
        entries.push_back({path, lang, &text, sources.size()});
        if (lang != "cmake" && lang != "package") sources.push_back(path);
    }
#ifdef BRANCHLORE_TREE_SITTER
    auto parses = parse_all(cache, inv, sources);
#else
    (void)cache;
#endif
    for (const auto& entry : entries) {
        if (graph.facts.size() == fact_limit) {
            graph.gaps.insert("extraction_limit");
            break;
        }
        if (entry.lang == "cmake") cmake(graph, entry.path);
        else if (entry.lang == "package") scripts(graph, entry.path, *entry.text);
#ifdef BRANCHLORE_TREE_SITTER
        else if (apply(graph, entry.path, *entry.text, entry.lang, parses[entry.parsed])) {
            ++parsed;
            ++counts[entry.lang].parsed;
        } else ++partial;
#else
        else syntax(graph, entry.path, entry.lang);
#endif
    }
    if (inv.partial) graph.gaps.insert("inventory_partial");
    if (inv.files.size() > parsed) graph.gaps.insert("text_fallback");
    json::object formats;
    for (const auto& [name, n] : counts)
        formats[name] = json::object{{"eligible", n.eligible}, {"parsed", n.parsed}};
    // Excluded subtrees count once; partial paths can overlap indexed files.
    return {{"discovered_entries_at_least", inv.files.size() + inv.excluded},
            {"eligible", inv.files.size()}, {"excluded", inv.excluded},
            {"indexed", inv.files.size()}, {"with_spans", graph.files.size()},
            {"parsed", parsed}, {"partially_parsed", partial},
            {"text_only", inv.files.size() - parsed - partial}, {"formats", formats}};
}

}

Outline parsed_outline(string_view path, const string& text) {
    auto out = outline(path, text);
#ifdef BRANCHLORE_TREE_SITTER
    const auto lang = format(path);
    if (lang != "c" && lang != "cpp" && lang != "javascript" && lang != "python" && lang != "ruby") return out;
    if (text.size() > most_file) {
        out.gap = "extraction_limit";
        return out;
    }
    std::unique_ptr<TSTree, decltype(&ts_tree_delete)> tree(parse_tree(text, grammar(lang), out.gap), ts_tree_delete);
    if (!tree) return out;
    auto root = ts_tree_root_node(tree.get());
    if (ts_node_has_error(root)) {
        out.gap = "parse_error";
        return out;
    }
    out.definitions.clear();
    auto cursor = ts_tree_cursor_new(root);
    std::unique_ptr<TSTreeCursor, decltype(&ts_tree_cursor_delete)> held(&cursor, ts_tree_cursor_delete);
    Extents extents{out, text, {}};
    bool more = true;
    while (more && out.definitions.size() < fact_limit) {
        auto node = ts_tree_cursor_current_node(&cursor);
        if (ts_node_is_named(node)) extents.visit(node);
        if (ts_tree_cursor_goto_first_child(&cursor)) {
            extents.around.push_back(node);
            continue;
        }
        while (more && !ts_tree_cursor_goto_next_sibling(&cursor)) {
            more = ts_tree_cursor_goto_parent(&cursor);
            if (more) extents.around.pop_back();
        }
    }
    if (more) out.complete = false;
    for (auto& call : out.calls) call.owner = -1;
    out.basis = "syntactic";
    settle(text, out);
#endif
    return out;
}

std::vector<std::optional<std::vector<Call>>> syntax_calls(Database& db, const Inventory& inv,
                                                           const std::vector<string_view>& paths) {
    std::vector<std::optional<std::vector<Call>>> calls(paths.size());
#ifdef BRANCHLORE_TREE_SITTER
    std::vector<string_view> sources;
    std::vector<size_t> places;
    size_t left = most_parsed;
    for (size_t i = 0; i < paths.size() && sources.size() < most_files; ++i) {
        const auto lang = format(paths[i]);
        const auto size = inv.files.at(string(paths[i])).size();
        if (lang == "text" || lang == "cmake" || lang == "package" || size > most_file || size > left) continue;
        left -= size;
        sources.push_back(paths[i]);
        places.push_back(i);
    }
    const auto parses = parse_all(&db, inv, sources);
    for (size_t n = 0; n < sources.size(); ++n) {
        if (!parses[n].complete) continue;
        const string_view text = inv.files.at(string(sources[n]));
        auto& found = calls[places[n]].emplace();
        for (const auto& r : parses[n].records)
            if (kinds[static_cast<size_t>(r.kind)] == "possible_call")
                found.push_back({text.substr(r.begin, r.size), r.begin, 0, 0, -1, r.flag, true});
    }
#else
    (void)db;
    (void)inv;
#endif
    return calls;
}

namespace {
void link_calls(Graph& graph, const Bindings& bindings, const Index& index, const Inventory& inv) {
    // A call can only mean a definition in its own language family, so others do not make it ambiguous.
    struct Definitions { const Span* first; size_t count = 0; };
    std::map<string_view, std::unordered_map<string_view, Definitions>> languages;
    std::unordered_map<string_view, Definitions>* definitions = nullptr;
    string_view path;
    auto enter = [&](const Span* s) {
        if (s->path.data() == path.data()) return;
        path = s->path;
        definitions = &languages[family(path)];
    };
    for (const auto& f : graph.facts)
        if (f.kind == "defines") {
            enter(f.source);
            ++definitions->try_emplace(f.symbol, Definitions{f.source}).first->second.count;
        }

    using Key = std::pair<const Span*, string_view>;
    std::map<Key, const Span*> resolved;
    if (!bindings.calls.empty()) {
        if (bindings.snapshot != inv.snapshot || bindings.project != index.project ||
            bindings.producer.empty() || bindings.producer.size() > 128 ||
            !utf8(bindings.producer) || bindings.calls.size() > 4096) {
            graph.gaps.insert("bindings_rejected");
        } else {
            std::set<Key> known;
            for (const auto& f : graph.facts) if (f.kind == "defines") known.emplace(f.source, f.symbol);
            for (const auto& call : bindings.calls) {
                auto* from = graph.line(call.path, call.line);
                auto* to = graph.line(call.target, call.target_line);
                if (!from || !to || call.line <= 0 || call.target_line <= 0 ||
                    !known.contains({to, call.symbol}) ||
                    !resolved.emplace(Key{from, call.symbol}, to).second) {
                    graph.gaps.insert("bindings_rejected");
                    resolved.clear();
                    break;
                }
            }
        }
    }
    std::map<Key, size_t> references;
    if (!resolved.empty())
        for (const auto& f : graph.facts)
            if (f.kind == "possible_call") ++references[{f.source, f.symbol}];
    for (auto& f : graph.facts) {
        if (f.kind != "possible_call") continue;
        auto binding = resolved.empty() ? resolved.end() : resolved.find({f.source, f.symbol});
        if (binding != resolved.end() && references.at(binding->first) == 1) {
            f.target = binding->second;
            f.kind = "call";
            f.basis = "resolved";
            f.status = {};
            resolved.erase(binding);
            continue;
        }
        if (!f.status.empty()) continue;
        enter(f.source);
        auto it = definitions->find(f.symbol);
        if (it == definitions->end()) f.status = "unresolved";
        else if (it->second.count != 1) f.status = "ambiguous";
        else {
            f.target = it->second.first;
            f.status = "name_only";
        }
    }
    if (!resolved.empty()) graph.gaps.insert("bindings_unmatched");
}

json::object describe(const Fact& fact, const Bindings& bindings) {
    json::object out{{"kind", fact.kind}, {"basis", fact.basis},
                     {"path", fact.source->path}, {"line", fact.source->line}};
    if (!fact.symbol.empty()) out["symbol"] = fact.symbol;
    if (!fact.status.empty()) out["status"] = fact.status;
    if (fact.basis == "resolved") out["producer"] = bindings.producer;
    if (fact.target) {
        out["target"] = fact.target->path;
        out["target_line"] = fact.target->line;
    }
    return out;
}

struct Report {
    Graph& graph;
    const Bindings& bindings;
    Lines& spans;
    std::set<const Span*> seen;
    json::array links;

    Report(Graph& g, const Bindings& b, Lines& s) : graph(g), bindings(b), spans(s) { spans.clear(); }

    void cite(const Span* line) {
        if (line && seen.insert(line).second) spans.push_back(line);
    }

    void link(const Fact& f) {
        if (links.size() >= 64) {
            graph.gaps.insert("relationship_limit");
            return;
        }
        auto item = describe(f,bindings);
        if (f.owner) {
            item["caller"] = f.caller;
            item["caller_line"] = f.owner->line;
        }
        links.emplace_back(std::move(item));
        cite(f.owner);
        cite(f.source);
        cite(f.target);
    }

    json::object finish(json::object coverage, int hops, json::object data) {
        json::array gaps;
        for (const auto& gap : graph.gaps) gaps.emplace_back(gap);
        data["version"] = 1;
        data["coverage"] = std::move(coverage);
        data["max_hops"] = hops;
        data["relationships"] = std::move(links);
        data["gaps"] = std::move(gaps);
        return data;
    }
};

string trace(Report& report, const string& start, const string& end) {
    auto& graph = report.graph;
    using Node = std::pair<const Span*,string_view>;
    std::map<string_view,std::vector<const Fact*>> definitions;
    std::map<Node,std::vector<const Fact*>> outgoing;
    for (const auto& f : graph.facts) {
        if (f.kind == "defines") definitions[f.symbol].push_back(&f);
        if (f.owner) outgoing[{f.owner,f.caller}].push_back(&f);
    }
    // A path cannot cross languages, so a name defined in several counts only where the other one is too.
    if (!start.empty() && !end.empty()) {
        std::set<string_view> from, shared;
        for (auto* f : definitions[start]) from.insert(family(f->source->path));
        for (auto* f : definitions[end])
            if (auto lang = family(f->source->path); from.contains(lang)) shared.insert(lang);
        if (!shared.empty())
            for (string_view name : {start,end})
                std::erase_if(definitions[name], [&](auto* f) { return !shared.contains(family(f->source->path)); });
    }
    bool ambiguous = false, missing = false;
    for (string_view name : {start,end}) {
        if (name.empty()) continue;
        const auto& matches = definitions[name];
        if (matches.empty()) missing = true;
        if (matches.size() > 1) {
            ambiguous = true;
            for (auto* match : matches) report.link(*match);
        }
    }
    if (missing) graph.gaps.insert("definition_unavailable");
    if (ambiguous) return "ambiguous";
    if (missing) return "unknown";
    const auto& entry = *definitions.at(start).front();
    if (end.empty()) {
        report.link(entry);
        for (const auto& f : graph.facts)
            if ((f.owner == entry.source && f.caller == start) ||
                (f.target == entry.source && f.symbol == start && (f.kind == "call" || f.kind == "possible_call")))
                report.link(f);
        return "definition";
    }
    const Node root{entry.source,start}, goal{definitions.at(end).front()->source,end};
    report.cite(root.first);
    if (root == goal) return "same_definition";
    std::deque<std::pair<Node,int>> queue{{root,0}};
    std::map<Node,const Fact*> previous{{root,nullptr}};
    while (!queue.empty()) {
        auto [current,depth] = queue.front();
        queue.pop_front();
        if (depth == 6) {
            graph.gaps.insert("hop_limit");
            break;
        }
        for (auto* f : outgoing[current]) {
            if (!f->target) {
                graph.gaps.insert(f->status == "ambiguous" ? "ambiguous_calls" :
                                  f->status == "dynamic_unknown" ? "dynamic_dispatch" : "unresolved_calls");
                continue;
            }
            Node next{f->target,f->symbol};
            if (!previous.emplace(next,f).second) continue;
            if (next == goal) {
                std::vector<const Fact*> chain;
                bool candidate = false;
                for (auto* edge = f; edge; edge = previous.at({edge->owner,edge->caller})) {
                    chain.push_back(edge);
                    candidate |= edge->basis != "resolved";
                }
                for (auto it = chain.rbegin(); it != chain.rend(); ++it) report.link(**it);
                return candidate ? "candidate" : "resolved";
            }
            queue.emplace_back(next,depth + 1);
        }
    }
    graph.gaps.insert("no_supported_path");
    return "unknown";
}

void mentions(Graph& graph, const Index& index, const Inventory& inv, const std::set<string, std::less<>>& seeds,
              const std::set<string, std::less<>>& names) {
    std::unordered_set<string_view> symbols(names.begin(), names.end());
    // Most words differ from every name in length, first byte or last byte, which is cheaper than a lookup.
    std::array<uint64_t, 256> shapes{};
    auto shape = [](string_view word) {
        return uint64_t{1} << ((word.size() * 7 + static_cast<unsigned char>(word.back())) % 64);
    };
    for (auto name : symbols) if (!name.empty()) shapes[static_cast<unsigned char>(name.front())] |= shape(name);
    std::set<std::pair<const Span*, string_view>> covered;
    for (const auto& f : graph.facts)
        if (!f.symbol.empty() && symbols.contains(f.symbol)) covered.emplace(f.source, f.symbol);
    size_t remaining = 16 * 1024 * 1024;
    string_view path;
    bool known = false;
    std::vector<string_view> mentioned;
    for (const auto& span : index.spans) {
        if (span.text.size() > remaining || graph.facts.size() == fact_limit) {
            graph.gaps.insert("mention_limit");
            break;
        }
        remaining -= span.text.size();
        if (path.data() != span.path.data()) {
            path = span.path;
            mentioned.clear();
            auto file = inv.files.find(string(path));
            known = file != inv.files.end();
            if (known)
                for (const auto& seed : seeds)
                    if (seed != path && file->second.find(seed) != string::npos) mentioned.push_back(seed);
        }
        if (!known) continue;
        words(span.text, [&](string_view word) {
            if (!(shapes[static_cast<unsigned char>(word.front())] & shape(word))) return;
            auto symbol = symbols.find(word);
            if (symbol != symbols.end() && covered.emplace(&span, *symbol).second)
                graph.add(&span, "mentions", word, "textual");
        });
        for (auto seed : mentioned) {
            if (span.text.find(seed) != string_view::npos) {
                graph.add(&span, "mentions_path", {}, "textual", graph.line(seed));
                break;
            }
        }
    }
}

json::array walk_impact(Graph& graph, const std::vector<string>& changed, int max_hops);
}

json::object structure(const Inventory& inv, const Index& index, string_view view, const string& task,
                       const std::vector<string>& anchors, Lines& selected, const Bindings& bindings, Database* cache,
                       const string& to, int impact_hops, bool task_map) {
    Graph graph;
    auto coverage = collect(graph, inv, index, cache);
    link_calls(graph, bindings, index, inv);
    if (view == "path" || view == "explain") {
        Report report(graph,bindings,selected);
        auto result = trace(report,task,to);
        auto data = report.finish(std::move(coverage),to.empty() ? 1 : 6,{{"view",view},{"result",result}});
        if (cache && result == "unknown") {
            CodeMap map(inv, *cache, bindings);
            auto exact = [&](const string& name) {
                if (name.empty()) return true;
                for (const auto& file : map.files())
                    for (const auto& item : file.outline.definitions)
                        if (item.name == name) return true;
                return false;
            };
            auto attach = [&](const string& name, const char* key) {
                if (exact(name)) return;
                auto hits = fuzzy_symbols(map, name);
                if (hits.empty()) return;
                json::array rows;
                const size_t shown = std::min(hits.size(), size_t{64});
                for (size_t i = 0; i < shown; ++i) {
                    const auto& hit = hits[i];
                    rows.push_back(json::object{{"path", hit.path}, {"line", hit.line}, {"end_line", hit.end_line},
                                                {"symbol", hit.name}, {"kind", hit.kind}, {"match", "fuzzy"}});
                }
                data[key] = std::move(rows);
                if (hits.size() > shown) data[string(key) + "_omitted"] = hits.size() - shown;
                data["match"] = "fuzzy";
            };
            attach(task, "candidates");
            if (!to.empty()) attach(to, "to_candidates");
        }
        return data;
    }
    bool overview = view == "repo_map", history = view == "symbol_history";
    std::set<string, std::less<>> seeds, terms, symbols;
    words(task, [&](string_view word) { terms.insert(lower(string(word))); });
    std::array<bool, 193> lengths{};
    for (const auto& term : terms) lengths[term.size()] = true;
    auto named = [&](string_view symbol) {
        return !symbol.empty() && lengths[symbol.size()] && terms.contains(lower(string(symbol)));
    };
    for (const auto& path : anchors) {
        if (seeds.size() == 16) { graph.gaps.insert("anchor_limit"); break; }
        if (graph.line(path)) seeds.insert(path);
        else graph.gaps.insert("anchor_unavailable");
    }
    if (anchors.empty() && !overview) {
        for (auto* s : selected) {
            seeds.emplace(s->path);
            if (seeds.size() == 4) break;
        }
    }
    json::array impact;
    if (view == "impact_slice" && impact_hops > 1) {
        std::vector<string> changed(seeds.begin(), seeds.end());
        impact = walk_impact(graph, changed, impact_hops);
        for (const auto& item : impact) {
            auto path = string(item.as_object().at("path").as_string());
            if (graph.line(path)) seeds.insert(path);
        }
    }
    if (overview && task_map) {
        std::set<string, std::less<>> relevant;
        for (const auto& [path, lines] : graph.files) {
            if (terms.contains(lower(string(path))) || terms.contains(lower(fs::path(path).filename().string())) ||
                terms.contains(lower(fs::path(path).stem().string())))
                relevant.emplace(path);
            for (auto* line : lines) {
                if (relevant.contains(path)) break;
                auto text = lower(string(line->text));
                for (const auto& term : terms)
                    if (text.find(term) != string::npos) relevant.emplace(path);
            }
        }
        for (const auto& fact : graph.facts) {
            if (named(fact.symbol)) {
                relevant.emplace(fact.source->path);
                if (fact.target) relevant.emplace(fact.target->path);
            }
        }
        if (relevant.empty()) graph.gaps.insert("task_map_empty");
        seeds = std::move(relevant);
    }
    std::map<string_view, const Span*> representative;
    for (const auto& f : graph.facts) {
        if (f.kind == "defines" || f.kind == "declares" || f.kind == "build_target" ||
            f.kind == "test" || f.kind == "script") {
            representative.try_emplace(f.source->path, f.source);
            if (seeds.contains(f.source->path) || named(f.symbol)) {
                if (symbols.size() < 128) symbols.emplace(f.symbol);
                else graph.gaps.insert("symbol_limit");
            }
        }
    }
    if (!overview && (!seeds.empty() || !symbols.empty())) {
        words(task, [&](string_view word) { if (symbols.size() < 128) symbols.emplace(word); });
        mentions(graph, index, inv, seeds, symbols);
    }

    std::unordered_map<string_view, int> file_rank;
    for (size_t i = 0; i < index.lexical.size(); ++i)
        file_rank.emplace(index.lexical[i], static_cast<int>(i));
    auto rank_of = [&](string_view path) {
        auto it = file_rank.find(path);
        return it == file_rank.end() ? static_cast<int>(index.lexical.size()) : it->second;
    };
    auto relevance = [&](const Fact& f) {
        int rank = rank_of(f.source->path);
        if (f.target) rank = std::min(rank, rank_of(f.target->path));
        if (seeds.contains(f.source->path) || (f.target && seeds.contains(f.target->path)))
            rank = std::min(rank, -1);
        return rank;
    };

    struct Ranked { int priority; int relevance; const Fact* fact; };
    std::vector<Ranked> ranked;
    for (const auto& f : graph.facts) {
        bool source = seeds.contains(f.source->path);
        bool target = f.target && seeds.contains(f.target->path);
        bool asked = named(f.symbol);
        bool declaration = f.kind == "defines" || f.kind == "declares";
        if (history && !asked && !source) continue;
        if (overview && task_map && !seeds.contains(f.source->path) &&
            !(f.target && seeds.contains(f.target->path))) continue;
        if (!overview && !source && !target && !asked && !symbols.contains(f.symbol)) continue;
        int priority = f.basis == "textual" ? 5 : asked && declaration ? 0 :
                       target || f.basis == "resolved" ? 1 : declaration && source ? 2 : 3;
        ranked.push_back({priority, relevance(f), &f});
    }
    // Facts that compare equal are reported identically, so the order among them cannot show.
    constexpr size_t max_relationships = 16;
    auto last = ranked.begin() + static_cast<ptrdiff_t>(std::min(ranked.size(), max_relationships + 1));
    std::partial_sort(ranked.begin(), last, ranked.end(), [](const auto& a, const auto& b) {
        if (a.priority != b.priority) return a.priority < b.priority;
        if (a.relevance != b.relevance) return a.relevance < b.relevance;
        if (a.fact->source->path != b.fact->source->path) return a.fact->source->path < b.fact->source->path;
        if (a.fact->source->line != b.fact->source->line) return a.fact->source->line < b.fact->source->line;
        if (a.fact->kind != b.fact->kind) return a.fact->kind < b.fact->kind;
        if (a.fact->symbol != b.fact->symbol) return a.fact->symbol < b.fact->symbol;
        auto at = a.fact->target ? a.fact->target->path : string_view{};
        auto bt = b.fact->target ? b.fact->target->path : string_view{};
        if (at != bt) return at < bt;
        auto al = a.fact->target ? a.fact->target->line : 0;
        auto bl = b.fact->target ? b.fact->target->line : 0;
        if (al != bl) return al < bl;
        if (a.fact->basis != b.fact->basis) return a.fact->basis < b.fact->basis;
        return a.fact->status < b.fact->status;
    });

    Lines result;
    std::set<const Span*> seen;
    auto add = [&](const Span* s) {
        if (s && seen.insert(s).second) result.push_back(s);
    };
    auto first = [&](string_view path) {
        auto it = representative.find(path);
        return it == representative.end() ? graph.line(path) : it->second;
    };
    if (view == "find_code" && !selected.empty()) add(selected.front());
    for (const auto& path : anchors) if (seeds.contains(path)) add(first(path));
    if (overview) {
        for (const auto& [path, lines] : graph.files) {
            if (task_map && !seeds.contains(path)) continue;
            if (result.size() == 64) { graph.gaps.insert("map_limit"); break; }
            add(first(path));
        }
    }
    json::array relationships;
    size_t bytes = 0;
    for (const auto& item : ranked) {
        const auto& f = *item.fact;
        auto metadata = describe(f, bindings);
        auto size = json_size(metadata);
        if (relationships.size() >= max_relationships || bytes + size > 2100) {
            graph.gaps.insert("relationship_limit");
            break;
        }
        bytes += size;
        relationships.emplace_back(std::move(metadata));
        add(f.source);
        if (!history) add(f.target);
        if (f.status == "ambiguous") graph.gaps.insert("ambiguous_calls");
        if (f.status == "dynamic_unknown") graph.gaps.insert("dynamic_dispatch");
    }
    if (!overview) for (auto* s : selected) add(s);
    selected = std::move(result);
    json::array gaps;
    for (const auto& gap : graph.gaps) gaps.emplace_back(gap);
    json::object out{{"version", 1}, {"coverage", std::move(coverage)},
                     {"max_hops", view == "impact_slice" ? impact_hops : 1},
                     {"relationships", std::move(relationships)}, {"gaps", std::move(gaps)}};
    if (!impact.empty()) out["impact"] = std::move(impact);
    if (overview && task_map) out["task_map"] = true;
    return out;
}

json::object structure(const Inventory& inv, const Index& index, string_view view, const string& task,
                       const std::vector<string>& anchors, Lines& selected) {
    return structure(inv, index, view, task, anchors, selected, {});
}

json::object reverse_impact(const Inventory& inv, const Index& index, const std::vector<string>& changed,
                            const Bindings& bindings, Database* cache, int max_hops) {
    Graph graph;
    collect(graph, inv, index, cache);
    link_calls(graph, bindings, index, inv);
    auto impact = walk_impact(graph, changed, max_hops);
    json::array gaps;
    for (const auto& gap : graph.gaps) gaps.emplace_back(gap);
    return {{"max_hops", max_hops}, {"impact", std::move(impact)}, {"gaps", std::move(gaps)}};
}

namespace {
json::array walk_impact(Graph& graph, const std::vector<string>& changed, int max_hops) {
    std::set<string, std::less<>> seeds(changed.begin(), changed.end());
    std::unordered_map<string_view, std::vector<const Fact*>> definitions, unresolved;
    std::unordered_map<const Span*, std::vector<const Fact*>> callers;
    for (const auto& fact : graph.facts) {
        if (fact.kind == "defines") definitions[fact.symbol].push_back(&fact);
        else if (fact.owner && (fact.kind == "call" || fact.kind == "possible_call"))
            (fact.target ? callers[fact.target] : unresolved[fact.symbol]).push_back(&fact);
    }
    json::array impact;
    std::set<const Span*> seen;
    auto emit = [&](json::object item) {
        if (impact.size() >= 64) {
            graph.gaps.insert("relationship_limit");
            return false;
        }
        impact.emplace_back(std::move(item));
        return true;
    };
    using Node = std::pair<const Span*, string_view>;
    std::deque<std::pair<Node, int>> queue;
    std::set<Node> visited;
    for (const auto& fact : graph.facts) {
        if (fact.kind != "defines" || !fact.source || !seeds.contains(fact.source->path)) continue;
        if (!seen.insert(fact.source).second) continue;
        emit({{"kind", "definition"}, {"symbol", fact.symbol}, {"path", fact.source->path},
              {"line", fact.source->line}, {"hop", 0}, {"basis", "changed_definition"},
              {"status", "changed"}});
        Node node{fact.source, fact.symbol};
        if (visited.insert(node).second) queue.emplace_back(node, 0);
        const auto& same = definitions[fact.symbol];
        const auto lang = family(fact.source->path);
        const bool several = std::ranges::count_if(same, [&](auto* f) { return family(f->source->path) == lang; }) > 1;
        for (auto* other : same) {
            if (other->source == fact.source || family(other->source->path) != lang) continue;
            emit({{"kind", "definition"}, {"symbol", other->symbol}, {"path", other->source->path},
                  {"line", other->source->line}, {"hop", 0}, {"basis", "syntactic"},
                  {"status", several ? "ambiguous" : "lookalike"}});
        }
    }
    while (!queue.empty()) {
        auto [current, depth] = queue.front();
        queue.pop_front();
        if (depth == max_hops) {
            graph.gaps.insert("hop_limit");
            continue;
        }
        std::vector<const Fact*> matched;
        std::ranges::merge(callers[current.first], unresolved[current.second], std::back_inserter(matched));
        for (auto* match : matched) {
            const auto& fact = *match;
            if (family(fact.source->path) != family(current.first->path)) continue;
            json::object item{{"kind", fact.kind}, {"basis", fact.basis}, {"path", fact.source->path},
                              {"line", fact.source->line}, {"symbol", fact.symbol},
                              {"caller", fact.caller}, {"caller_line", fact.owner->line},
                              {"hop", depth + 1}};
            if (!fact.status.empty()) item["status"] = fact.status;
            else if (fact.target) {
                item["target"] = fact.target->path;
                item["target_line"] = fact.target->line;
                item["status"] = fact.basis == "resolved" ? "resolved" : "name_only";
            }
            if (fact.status == "ambiguous") graph.gaps.insert("ambiguous_calls");
            emit(std::move(item));
            Node next{fact.owner, fact.caller};
            if (visited.insert(next).second) queue.emplace_back(next, depth + 1);
        }
    }
    return impact;
}
}

namespace {
// Finds which inventory paths occur in a text, reading the text once instead of once per path.
class Paths {
    static constexpr unsigned bits = 14;
    std::vector<string_view> paths, brief;
    std::vector<uint32_t> head = std::vector<uint32_t>(1u << bits), next;
    static size_t slot(const char* p) {
        uint32_t bytes = 0;
        std::memcpy(&bytes, p, sizeof bytes);
        return bytes * 0x9e3779b1u >> (32 - bits);
    }

public:
    explicit Paths(const Inventory& inv) {
        for (const auto& [path, _] : inv.files) paths.push_back(path);
        next.resize(paths.size());
        for (uint32_t i = 0; i < paths.size(); ++i) {
            if (paths[i].size() < 4) {
                brief.push_back(paths[i]);
                continue;
            }
            auto& first = head[slot(paths[i].data())];
            next[i] = first;
            first = i + 1;
        }
    }

    // In path order, like the inventory.
    std::vector<string_view> in(string_view text) const {
        std::vector<string_view> out;
        for (auto path : brief) if (text.find(path) != string_view::npos) out.push_back(path);
        std::vector<bool> seen(paths.size());
        for (size_t pos = 0; pos + 4 <= text.size(); ++pos)
            for (auto at = head[slot(text.data() + pos)]; at; at = next[at - 1])
                if (!seen[at - 1] && text.substr(pos).starts_with(paths[at - 1])) {
                    seen[at - 1] = true;
                    out.push_back(paths[at - 1]);
                }
        std::ranges::sort(out);
        return out;
    }
};
}

json::object architecture_report(const Inventory& inv, const Index& index, const Bindings& bindings,
                                 Database* cache, const json::array& drift) {
    Graph graph;
    collect(graph, inv, index, cache);
    link_calls(graph, bindings, index, inv);
    auto prefix = [](string_view path) {
        auto slash = path.find('/');
        return slash == string_view::npos ? string_view(".") : path.substr(0, slash);
    };
    std::unordered_map<string_view, size_t> ids;
    std::vector<size_t> parent;
    for (const auto& [path, _] : inv.files) {
        ids.emplace(path, parent.size());
        parent.push_back(parent.size());
    }
    auto find = [&](size_t id) {
        while (parent[id] != id) id = parent[id] = parent[parent[id]];
        return id;
    };
    auto relates = [](const Fact& f) {
        return f.target && (f.kind == "call" || f.kind == "possible_call" || f.kind == "imports");
    };
    for (const auto& fact : graph.facts) {
        if (!relates(fact) || fact.source->path == fact.target->path) continue;
        auto a = find(ids.at(fact.source->path)), b = find(ids.at(fact.target->path));
        if (a != b) parent[b] = a;
    }
    std::vector<std::map<string_view, int>> votes(parent.size());
    std::vector<int> members(parent.size());
    for (const auto& [path, id] : ids) {
        ++votes[find(id)][prefix(path)];
        ++members[find(id)];
    }
    std::map<string, json::array, std::less<>> groups;
    std::vector<string> labels(parent.size());
    for (const auto& [path, _] : inv.files) {
        auto root = find(ids.at(path));
        auto& label = labels[root];
        if (label.empty()) {
            string_view best;
            int count = 0;
            for (const auto& [name, n] : votes[root]) if (n > count) { best = name; count = n; }
            label = members[root] > 1 && votes[root].size() > 1 ? "community:" + string(best) : string(best);
        }
        groups[label].emplace_back(path);
    }
    auto label_of = [&](string_view path) -> const string& { return labels[find(ids.at(path))]; };
    std::unordered_map<string_view, std::vector<string_view>> symbols;
    for (const auto& fact : graph.facts)
        if (fact.kind == "defines" || fact.kind == "declares")
            symbols[label_of(fact.source->path)].push_back(fact.symbol);
    json::array subsystems;
    for (auto& [name, files] : groups) {
        auto& known = symbols[name];
        std::ranges::sort(known);
        known.erase(std::unique(known.begin(), known.end()), known.end());
        json::array names;
        names.reserve(known.size());
        for (auto symbol : known) names.emplace_back(symbol);
        subsystems.emplace_back(json::object{{"name", name}, {"files", std::move(files)},
                                             {"symbols", std::move(names)}});
    }
    json::array documentation;
    json::array constraints;
    json::array violations;
    std::set<string_view> documented;
    std::optional<Paths> paths;
    for (const auto& [path, text] : inv.files) {
        auto ext = extension(path);
        if (ext != ".md" && ext != ".txt" && filename(path) != "README") continue;
        if (!paths) paths.emplace(inv);
        for (auto other : paths->in(text)) {
            if (other == path) continue;
            documented.insert(other);
            documentation.emplace_back(json::object{{"path", path}, {"target", other},
                                                    {"basis", "textual"}});
            constraints.emplace_back(json::object{{"kind", "documented_reference"}, {"path", path},
                                                  {"target", other}, {"basis", "textual"}});
        }
        for (size_t pos = 0; pos < text.size();) {
            auto slash = text.find('/', pos);
            if (slash == string::npos) break;
            auto start = slash;
            while (start > 0 && (identifier(text[start - 1]) || text[start - 1] == '/' || text[start - 1] == '.' ||
                                 text[start - 1] == '_' || text[start - 1] == '-')) --start;
            auto end = slash + 1;
            while (end < text.size() && (identifier(text[end]) || text[end] == '/' || text[end] == '.' ||
                                         text[end] == '_' || text[end] == '-')) ++end;
            auto mentioned = text.substr(start, end - start);
            if (mentioned.find('.') != string::npos && !inv.files.contains(mentioned)) {
                documentation.emplace_back(json::object{{"path", path}, {"target", mentioned},
                                                        {"basis", "textual"}, {"status", "missing"}});
                violations.emplace_back(json::object{{"kind", "missing_documented_target"},
                                                     {"path", path}, {"target", mentioned}});
            }
            pos = end;
        }
    }
    for (const auto& [name, files] : groups)
        constraints.emplace_back(json::object{{"kind", "subsystem_membership"}, {"subsystem", name},
                                              {"basis", "path_prefix"}});
    for (const auto& fact : graph.facts) {
        if (!relates(fact)) continue;
        const auto& from_label = label_of(fact.source->path);
        const auto& to_label = label_of(fact.target->path);
        const auto from_prefix = prefix(fact.source->path);
        const auto to_prefix = prefix(fact.target->path);
        // Community clustering unions call-connected files, so labels can match after a
        // prefix-crossing call. Those calls remain cross-subsystem observations.
        if (from_label == to_label && from_prefix == to_prefix) continue;
        const string from = from_label;
        const string to = to_label;
        json::object item{{"kind", "cross_subsystem"}, {"from", from}, {"to", to},
                          {"path", fact.source->path}, {"target", fact.target->path},
                          {"basis", fact.basis}};
        if (!fact.status.empty()) item["status"] = fact.status;
        constraints.emplace_back(std::move(item));
        if (!documented.contains(fact.source->path) && !documented.contains(fact.target->path))
            violations.emplace_back(json::object{{"kind", "undocumented_cross_subsystem"},
                                                 {"path", fact.source->path}, {"target", fact.target->path}});
    }
    json::array gaps;
    for (const auto& gap : graph.gaps) gaps.emplace_back(gap);
    return {{"version", 1}, {"subsystems", std::move(subsystems)},
            {"documentation", std::move(documentation)}, {"constraints", std::move(constraints)},
            {"violations", std::move(violations)}, {"drift", drift}, {"gaps", std::move(gaps)}};
}

void trim_architecture(json::object& report, size_t limit) {
    size_t size = json_size(report);
    auto cut = [&](json::object& in, string_view key, size_t keep) {
        auto& items = in.at(key).as_array();
        size_t omitted = 0;
        for (; items.size() > keep && size > limit; ++omitted) {
            size -= json_size(items.back()) + 1; // and its comma
            items.pop_back();
        }
        if (!omitted) return;
        const auto note = string(key) + "_omitted";
        size_t prior = 0;
        if (in.contains(note)) prior = in.at(note).to_number<size_t>();
        in[note] = prior + omitted;
        size = json_size(report);
    };
    auto count_violations = [&] {
        if (!report.contains("violations") || !report.at("violations").is_array()) return;
        auto& items = report.at("violations").as_array();
        if (items.empty()) return;
        bool already = true;
        for (const auto& item : items) {
            if (!item.is_object() || !item.as_object().contains("count") || item.as_object().contains("path")) {
                already = false;
                break;
            }
        }
        if (already) return;
        std::map<string, size_t> counts;
        size_t total = items.size();
        if (report.contains("violations_omitted")) total += report.at("violations_omitted").to_number<size_t>();
        for (const auto& item : items) {
            string kind = "unknown";
            if (item.is_object() && item.as_object().contains("kind") && item.as_object().at("kind").is_string())
                kind = string(item.as_object().at("kind").as_string());
            ++counts[kind];
        }
        json::array counted;
        for (const auto& [kind, count] : counts)
            counted.emplace_back(json::object{{"kind", kind}, {"count", static_cast<int64_t>(count)}});
        report["violations"] = std::move(counted);
        report["violations_omitted"] = static_cast<int64_t>(total);
        size = json_size(report);
    };
    if (size <= limit) return;
    count_violations();
    if (size <= limit) return;
    cut(report, "documentation", 0);
    if (size <= limit) return;
    cut(report, "constraints", 0);
    if (size <= limit) return;
    for (auto& item : report.at("subsystems").as_array()) {
        cut(item.as_object(), "symbols", 4);
        if (size <= limit) return;
    }
    for (auto& item : report.at("subsystems").as_array()) {
        cut(item.as_object(), "files", 4);
        if (size <= limit) return;
    }
    for (auto key : {"documentation", "constraints", "subsystems"}) cut(report, key, 1);
}
}
