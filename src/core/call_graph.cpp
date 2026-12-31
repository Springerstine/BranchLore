#include "core/call_graph.hpp"
#include "adapters/outline.hpp"
#include "adapters/sqlite.hpp"
#include "core/code_map.hpp"
#include "core/contract.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#ifdef BRANCHLORE_TREE_SITTER
#include "adapters/parser_heap.hpp"
#include <tree_sitter/api.h>
#include <ctime>
extern "C" {
const TSLanguage* tree_sitter_c();
const TSLanguage* tree_sitter_cpp();
const TSLanguage* tree_sitter_python();
const TSLanguage* tree_sitter_javascript();
const TSLanguage* tree_sitter_rust();
const TSLanguage* tree_sitter_typescript();
const TSLanguage* tree_sitter_tsx();
}
#endif

namespace lore {
namespace {

constexpr const char* graph_rules = "call-graph-v5";
constexpr size_t most_edges = 4096;
constexpr size_t most_mentions = 64;
constexpr size_t most_file_defs = 4096;
constexpr size_t most_file_sites = 8192;
constexpr size_t most_file_imports = 1024;
constexpr size_t most_repo_defs = 65536;
constexpr size_t most_repo_sites = 131072;
constexpr size_t most_repo_imports = 32768;

struct Def {
    string path, name, kind, owner, signature;
    int line = 0, end_line = 0;
};

struct Site {
    string path, caller, callee, receiver, text;
    int line = 0;
};

struct Import {
    string path, local, module;
};

struct Edge {
    string caller_path, caller, callee_path, callee, confidence, text;
    int call_line = 0, callee_line = 0;
};

bool ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$';
}

bool digit(char c) { return c >= '0' && c <= '9'; }

bool bad_codepoint(uint32_t cp) {
    if (cp < 0x20 || cp == 0x7f || (cp >= 0x80 && cp <= 0x9f)) return true;
    if (cp == 0x061c || cp == 0x200e || cp == 0x200f) return true;
    if (cp >= 0x202a && cp <= 0x202e) return true;
    if (cp >= 0x2066 && cp <= 0x2069) return true;
    return false;
}

bool next_codepoint(string_view text, size_t& i, uint32_t& cp) {
    if (i >= text.size()) return false;
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c < 0x80) {
        cp = c;
        ++i;
        return true;
    }
    int need = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : -1;
    if (need < 0 || i + static_cast<size_t>(need) >= text.size()) return false;
    cp = c & (0x7f >> need);
    for (int n = 0; n < need; ++n) {
        const unsigned char next = static_cast<unsigned char>(text[i + 1 + n]);
        if ((next & 0xc0) != 0x80) return false;
        cp = (cp << 6) | (next & 0x3f);
    }
    i += static_cast<size_t>(need) + 1;
    return true;
}

bool identifier(string_view name) {
    if (name.empty() || name.size() > 192) return false;
    if (digit(name[0])) return false;
    size_t i = 0;
    bool first = true;
    while (i < name.size()) {
        uint32_t cp = 0;
        if (!next_codepoint(name, i, cp) || bad_codepoint(cp)) return false;
        if (cp < 128) {
            if (!(ident_char(static_cast<char>(cp)) || (!first && digit(static_cast<char>(cp))))) return false;
        }
        first = false;
    }
    return true;
}

string clean_text_impl(string_view text, size_t cap = call_graph_most_text) {
    string out;
    size_t i = 0;
    while (i < text.size() && out.size() < cap) {
        const size_t start = i;
        uint32_t cp = 0;
        if (!next_codepoint(text, i, cp)) {
            ++i;
            continue;
        }
        if (bad_codepoint(cp)) continue;
        if (out.size() + (i - start) > cap) break;
        out.append(text.substr(start, i - start));
    }
    return out;
}

string_view extension(string_view path) {
    const auto file = path.substr(path.rfind('/') + 1);
    const auto dot = file.rfind('.');
    return dot == string_view::npos || !dot ? string_view{} : file.substr(dot);
}

string lower_ext(string_view path) {
    string ext(extension(path));
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

bool asm_path(string_view path) {
    const auto ext = lower_ext(path);
    return ext == ".s" || ext == ".asm" || ext == ".S";
}

bool linker_path(string_view path) {
    const auto ext = lower_ext(path);
    const auto file = path.substr(path.rfind('/') + 1);
    return ext == ".ld" || ext == ".lds" || file == "linker.ld" || file.ends_with(".x");
}

// Return owned strings. A string_view into a temporary, or a view that
// family_of hands back, dangles. On Linux the dangling bytes often fail
// the language match, so resolve_edges stores no edges.
string graph_language(string_view path) {
    if (asm_path(path) || lower_ext(path) == ".s") return "asm";
    if (linker_path(path)) return "linker";
    const auto lang = source_language(path);
    if (!lang.empty()) return string(lang);
    return {};
}

string family_of(string_view language) {
    if (language == "cpp" || language == "c") return "c";
    if (language == "javascript") return "javascript";
    return string(language);
}

string trim_copy(string_view line) {
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
    return string(line);
}

string line_at(string_view text, int line) {
    if (line < 1) return {};
    int current = 1;
    size_t begin = 0;
    for (size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == '\n') {
            if (current == line) return trim_copy(text.substr(begin, i - begin));
            ++current;
            begin = i + 1;
        }
    }
    return {};
}

string_view last_ident(string_view text) {
    while (!text.empty() && !ident_char(text.back()) && static_cast<unsigned char>(text.back()) < 128) text.remove_suffix(1);
    size_t end = text.size();
    while (end && (ident_char(text[end - 1]) || static_cast<unsigned char>(text[end - 1]) >= 128)) --end;
    return text.substr(end);
}

string module_stem(string_view path) {
    auto slash = path.rfind('/');
    auto name = path.substr(slash == string_view::npos ? 0 : slash + 1);
    name = name.substr(0, name.find('.'));
    if (slash != string_view::npos && (name == "mod" || name == "index" || name == "__init__")) {
        path = path.substr(0, slash);
        slash = path.rfind('/');
        name = path.substr(slash == string_view::npos ? 0 : slash + 1);
    }
    return string(name);
}

#ifdef BRANCHLORE_TREE_SITTER
double cpu_seconds() {
    timespec now{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return static_cast<double>(now.tv_sec) + static_cast<double>(now.tv_nsec) / 1e9;
}

const TSLanguage* grammar_for(string_view path) {
    const auto ext = lower_ext(path);
    if (ext == ".c") return tree_sitter_c();
    if (ext == ".h" || ext == ".cc" || ext == ".cpp" || ext == ".cxx" || ext == ".hh" || ext == ".hpp" || ext == ".hxx")
        return tree_sitter_cpp();
    if (ext == ".py" || ext == ".pyi") return tree_sitter_python();
    if (ext == ".js" || ext == ".jsx" || ext == ".mjs" || ext == ".cjs") return tree_sitter_javascript();
    if (ext == ".rs") return tree_sitter_rust();
    if (ext == ".tsx") return tree_sitter_tsx();
    if (ext == ".ts" || ext == ".mts" || ext == ".cts") return tree_sitter_typescript();
    return nullptr;
}

TSNode field(TSNode node, const char* name) {
    return ts_node_is_null(node) ? TSNode{} : ts_node_child_by_field_name(node, name, static_cast<uint32_t>(std::char_traits<char>::length(name)));
}

string_view node_type(TSNode node) {
    return ts_node_is_null(node) ? string_view{} : ts_node_type(node);
}

string_view spelling(string_view text, TSNode node) {
    if (ts_node_is_null(node)) return {};
    const auto start = ts_node_start_byte(node);
    const auto end = ts_node_end_byte(node);
    if (start > end || end > text.size()) return {};
    return text.substr(start, end - start);
}

TSTree* parse_tree(const string& text, const TSLanguage* language) {
    static const bool counted = [] {
        ts_set_allocator([](size_t n) { return parser_heap().take(nullptr, n); },
                         [](size_t n, size_t each) { return parser_heap().zeroed(n, each); },
                         [](void* old, size_t n) { return parser_heap().take(old, n); }, Heap::release);
        return true;
    }();
    (void)counted;
    std::jmp_buf escape;
    parser_heap().left = (16u << 20) + 512 * uint64_t{text.size()};
    parser_heap().escape = &escape;
    if (setjmp(escape)) {
        parser_heap().escape = nullptr;
        parser_heap().clear();
        return nullptr;
    }
    auto* parser = ts_parser_new();
    TSTree* tree = nullptr;
    if (language && ts_parser_set_language(parser, language)) {
        TSInput input{};
        input.payload = const_cast<string*>(&text);
        input.read = [](void* data, uint32_t offset, TSPoint, uint32_t* bytes) -> const char* {
            const auto& s = *static_cast<const string*>(data);
            *bytes = offset < s.size() ? static_cast<uint32_t>(std::min<size_t>(s.size() - offset, 256)) : 0;
            parser_heap().spend(*bytes);
            return *bytes ? s.data() + offset : nullptr;
        };
        struct Progress {
            unsigned steps = 20000;
            bool late = false;
            double end = cpu_seconds() + call_graph_parse_cpu_seconds;
        } progress;
        TSParseOptions options{&progress, [](TSParseState* state) {
            auto& p = *static_cast<Progress*>(state->payload);
            p.late = cpu_seconds() > p.end;
            return p.late || --p.steps == 0;
        }};
        tree = ts_parser_parse_with_options(parser, nullptr, input, options);
        if (tree && ts_node_has_error(ts_tree_root_node(tree))) {
            ts_tree_delete(tree);
            tree = nullptr;
        }
    }
    ts_parser_delete(parser);
    parser_heap().escape = nullptr;
    return tree;
}

string_view function_name(string_view text, TSNode node) {
    if (ts_node_is_null(node)) return {};
    auto named = field(node, "name");
    if (!ts_node_is_null(named)) {
        auto id = last_ident(spelling(text, named));
        if (identifier(id)) return id;
    }
    TSNode walk = node;
    for (int i = 0; i < 8 && !ts_node_is_null(walk); ++i) {
        const auto kind = node_type(walk);
        if (kind == "identifier" || kind == "field_identifier" || kind == "destructor_name")
            return spelling(text, walk);
        auto next = field(walk, "declarator");
        if (ts_node_is_null(next)) next = field(walk, "name");
        if (ts_node_is_null(next)) break;
        walk = next;
    }
    return {};
}

string_view callee_name(string_view text, TSNode node) {
    for (int i = 0; i < 8 && !ts_node_is_null(node); ++i) {
        const auto kind = node_type(node);
        if (kind == "identifier" || kind == "field_identifier" || kind == "property_identifier" ||
            kind == "type_identifier" || kind == "shorthand_property_identifier")
            return spelling(text, node);
        auto next = field(node, "name");
        if (ts_node_is_null(next)) next = field(node, "field");
        if (ts_node_is_null(next)) next = field(node, "property");
        if (ts_node_is_null(next)) next = field(node, "attribute");
        if (ts_node_is_null(next)) next = field(node, "function");
        if (ts_node_is_null(next) && ts_node_named_child_count(node))
            next = ts_node_named_child(node, ts_node_named_child_count(node) - 1);
        node = next;
    }
    return last_ident(spelling(text, node));
}

string_view receiver_of(string_view text, TSNode function) {
    const auto kind = node_type(function);
    TSNode object{};
    if (kind == "field_expression" || kind == "member_expression" || kind == "attribute")
        object = field(function, kind == "attribute" ? "object" : kind == "member_expression" ? "object" : "value");
    if (kind == "scoped_identifier" || kind == "qualified_identifier")
        object = field(function, "path");
    if (ts_node_is_null(object) && (kind == "field_expression" || kind == "scoped_identifier"))
        object = ts_node_named_child(function, 0);
    auto name = last_ident(spelling(text, object));
    return identifier(name) ? name : string_view{};
}

bool function_node(string_view kind) {
    return kind == "function_definition" || kind == "function_declaration" || kind == "function_item" ||
           kind == "function_signature_item" || kind == "method_definition" || kind == "generator_function_declaration" ||
           kind == "constructor_declaration";
}

bool extract_tree(string_view path, const string& text, TSTree* tree, std::vector<Def>& defs, std::vector<Site>& sites,
                  std::vector<Import>& imports) {
    const string_view source = text;
    auto cursor = ts_tree_cursor_new(ts_tree_root_node(tree));
    std::vector<string> owners{""};
    size_t nodes = 0;
    int depth = 0;
    bool more = true;
    bool capped = false;
    while (more) {
        if (++nodes > call_graph_most_nodes || depth > call_graph_most_depth) {
            capped = true;
            break;
        }
        auto node = ts_tree_cursor_current_node(&cursor);
        const auto kind = node_type(node);
        if (ts_node_is_named(node)) {
            if (function_node(kind) || kind == "method_definition") {
                auto name = function_name(source, node);
                if (!identifier(name)) {
                    auto name_node = field(node, "name");
                    if (ts_node_is_null(name_node)) name_node = field(node, "declarator");
                    name = function_name(source, ts_node_is_null(name_node) ? node : name_node);
                }
                if (identifier(name) && defs.size() < most_file_defs) {
                    const int line = static_cast<int>(ts_node_start_point(node).row) + 1;
                    defs.push_back({string(path), clean_text(name, 192), "function", owners.back(),
                                    clean_text(line_at(source, line), call_graph_most_text),
                                    line, static_cast<int>(ts_node_end_point(node).row) + 1});
                    owners.push_back(string(name));
                } else owners.push_back(owners.back());
            } else if (kind == "impl_item") {
                auto name = callee_name(source, field(node, "type"));
                owners.push_back(identifier(name) ? string(name) : owners.back());
            } else if (kind == "class_definition" || kind == "class_declaration" || kind == "struct_item") {
                auto name = callee_name(source, field(node, "name"));
                owners.push_back(identifier(name) ? string(name) : owners.back());
            }
            if (kind == "call_expression" || kind == "call" || kind == "macro_invocation") {
                TSNode function = field(node, "function");
                if (ts_node_is_null(function)) function = field(node, "macro");
                if (ts_node_is_null(function) && ts_node_named_child_count(node)) function = ts_node_named_child(node, 0);
                auto name = callee_name(source, function);
                if (kind == "macro_invocation") {
                    auto spelled = spelling(source, function);
                    if (spelled.ends_with('!')) spelled.remove_suffix(1);
                    name = last_ident(spelled);
                }
                if (identifier(name) && sites.size() < most_file_sites) {
                    const int line = static_cast<int>(ts_node_start_point(node).row) + 1;
                    sites.push_back({string(path), owners.back(), clean_text(name, 192), string(receiver_of(source, function)),
                                     clean_text(line_at(source, line)), line});
                }
            }
            if (kind == "import_statement" || kind == "import_from_statement" || kind == "use_declaration" ||
                kind == "preproc_include" || kind == "import_declaration") {
                const auto spelled = spelling(source, node);
                string module;
                if (auto q = spelled.find('"'); q != string_view::npos) {
                    auto end = spelled.find('"', q + 1);
                    if (end != string_view::npos) module = string(spelled.substr(q + 1, end - q - 1));
                } else if (auto q = spelled.find('\''); q != string_view::npos) {
                    auto end = spelled.find('\'', q + 1);
                    if (end != string_view::npos) module = string(spelled.substr(q + 1, end - q - 1));
                }
                std::vector<string> names;
                for (size_t i = 0; i < spelled.size();) {
                    while (i < spelled.size() && !ident_char(spelled[i])) ++i;
                    size_t j = i;
                    while (j < spelled.size() && ident_char(spelled[j])) ++j;
                    if (j > i) {
                        auto word = spelled.substr(i, j - i);
                        if (word != "import" && word != "from" && word != "use" && word != "as" && word != "include" &&
                            word != "pub" && word != "crate" && word != "super" && word != "self" && identifier(word))
                            names.push_back(string(word));
                    }
                    i = j ? j : i + 1;
                }
                module = clean_text(module, 256);
                if (module.empty() && !names.empty()) module = names.back();
                for (const auto& name : names)
                    if (name != module && imports.size() < most_file_imports)
                        imports.push_back({string(path), name, module});
                if (!module.empty() && imports.size() < most_file_imports)
                    imports.push_back({string(path), module_stem(module), module});
            }
            // Inline asm and linker-style `sym name` inside any parsed file.
            if (kind == "identifier" || kind == "shorthand_field_identifier") {
                auto name = spelling(source, node);
                const auto start = ts_node_start_byte(node);
                if (identifier(name) && start >= 4 && source.substr(start - 4, 4) == "sym " && sites.size() < most_file_sites) {
                    const int line = static_cast<int>(ts_node_start_point(node).row) + 1;
                    sites.push_back({string(path), owners.back(), clean_text(name, 192), {}, clean_text(line_at(source, line)), line});
                }
            }
        }
        if (ts_tree_cursor_goto_first_child(&cursor)) {
            ++depth;
            continue;
        }
        while (more && !ts_tree_cursor_goto_next_sibling(&cursor)) {
            more = ts_tree_cursor_goto_parent(&cursor);
            if (more) --depth;
            if (more && owners.size() > 1) {
                auto parent = ts_tree_cursor_current_node(&cursor);
                const auto pk = node_type(parent);
                if (function_node(pk) || pk == "impl_item" || pk == "class_definition" || pk == "class_declaration" ||
                    pk == "struct_item" || pk == "method_definition")
                    owners.pop_back();
            }
        }
    }
    ts_tree_cursor_delete(&cursor);
    return !capped;
}
#endif

bool extract_textual(string_view path, const string& text, std::vector<Def>& defs, std::vector<Site>& sites,
                     std::vector<Import>& imports) {
    if (source_language(path).empty()) return true;
    const auto outline = lore::outline(path, text);
    for (const auto& item : outline.definitions) {
        if (item.kind != "function" && item.kind != "trait" && item.kind != "impl") continue;
        if (!identifier(item.name)) continue;
        if (defs.size() >= most_file_defs) return false;
        defs.push_back({string(path), clean_text(item.name, 192), string(item.kind), string(item.owner),
                        clean_text(line_at(text, item.line ? item.line : item.first)), item.line ? item.line : item.first, item.last});
    }
    for (const auto& call : outline.calls) {
        if (!identifier(call.name)) continue;
        if (sites.size() >= most_file_sites) return false;
        string caller;
        if (call.owner >= 0 && static_cast<size_t>(call.owner) < outline.definitions.size())
            caller = string(outline.definitions[static_cast<size_t>(call.owner)].name);
        sites.push_back({string(path), caller, clean_text(call.name, 192), {}, clean_text(line_at(text, call.line)), call.line});
    }
    std::istringstream in(text);
    string line;
    while (std::getline(in, line)) {
        auto trimmed = trim_copy(line);
        if (!(trimmed.starts_with("import ") || trimmed.starts_with("from ") || trimmed.starts_with("use ") ||
              trimmed.starts_with("#include") || trimmed.find(" from ") != string::npos))
            continue;
        string module;
        for (size_t i = 0; i < trimmed.size();) {
            while (i < trimmed.size() && !ident_char(trimmed[i]) && trimmed[i] != '.' && trimmed[i] != '/') ++i;
            size_t j = i;
            while (j < trimmed.size() && (ident_char(trimmed[j]) || trimmed[j] == '.' || trimmed[j] == '/')) ++j;
            if (j > i) module = clean_text(string_view(trimmed).substr(i, j - i), 256);
            i = j ? j : i + 1;
        }
        if (module.empty()) continue;
        if (imports.size() >= most_file_imports) return false;
        imports.push_back({string(path), module_stem(module), module});
    }
    return true;
}

bool extract_asm(string_view path, const string& text, std::vector<Def>& defs, std::vector<Site>& sites) {
    string current;
    int number = 0;
    std::istringstream in(text);
    string line;
    while (std::getline(in, line)) {
        ++number;
        auto trimmed = trim_copy(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') continue;
        bool capped = false;
        auto take_label = [&](string_view label) {
            if (!identifier(label)) return;
            if (defs.size() >= most_file_defs) {
                capped = true;
                return;
            }
            defs.push_back({string(path), clean_text(label, 192), "function", {}, clean_text(trimmed), number, number});
            current = string(label);
        };
        if (trimmed.starts_with(".globl ") || trimmed.starts_with(".global ") || trimmed.starts_with(".GLOBAL ")) {
            take_label(last_ident(trimmed));
            if (capped) return false;
            continue;
        }
        if (trimmed.ends_with(':') && trimmed.find(' ') == string::npos) {
            take_label(trimmed.substr(0, trimmed.size() - 1));
            if (capped) return false;
            continue;
        }
        for (string_view op : {"call ", "bl ", "jal ", "b ", "jmp ", "bsr "}) {
            if (auto at = trimmed.find(op); at != string::npos) {
                auto name = last_ident(string_view(trimmed).substr(at + op.size()));
                if (!identifier(name)) continue;
                if (sites.size() >= most_file_sites) {
                    capped = true;
                    continue;
                }
                sites.push_back({string(path), current, clean_text(name, 192), {}, clean_text(trimmed), number});
            }
        }
        if (auto at = trimmed.find("sym "); at != string::npos) {
            auto name = last_ident(string_view(trimmed).substr(at + 4));
            if (identifier(name)) {
                if (sites.size() >= most_file_sites) capped = true;
                else sites.push_back({string(path), current, clean_text(name, 192), {}, clean_text(trimmed), number});
            }
        }
        if (capped) return false;
    }
    return true;
}

bool extract_linker(string_view path, const string& text, std::vector<Def>& defs, std::vector<Site>& sites) {
    int number = 0;
    std::istringstream in(text);
    string line;
    while (std::getline(in, line)) {
        ++number;
        auto trimmed = trim_copy(line);
        if (auto at = trimmed.find("ENTRY("); at != string::npos) {
            auto rest = string_view(trimmed).substr(at + 6);
            auto name = last_ident(rest.substr(0, rest.find(')')));
            if (!identifier(name)) continue;
            if (defs.size() >= most_file_defs || sites.size() >= most_file_sites) return false;
            defs.push_back({string(path), "ENTRY", "function", {}, clean_text(trimmed), number, number});
            sites.push_back({string(path), "ENTRY", clean_text(name, 192), {}, clean_text(trimmed), number});
        }
    }
    return true;
}

// Returns false when this file is skipped. Callers discard the staging vectors.
bool extract_file(string_view path, const string& text, std::vector<Def>& defs, std::vector<Site>& sites,
                  std::vector<Import>& imports) {
    if (text.size() > call_graph_most_file) return false;
    // Files above the parse cap stay on the existing query-time walk.
    if (text.size() > call_graph_parse_file) return false;
    if (asm_path(path) || lower_ext(path) == ".s") return extract_asm(path, text, defs, sites);
    if (linker_path(path)) return extract_linker(path, text, defs, sites);
#ifdef BRANCHLORE_TREE_SITTER
    if (const TSLanguage* grammar = grammar_for(path)) {
        std::unique_ptr<TSTree, decltype(&ts_tree_delete)> tree(parse_tree(text, grammar), ts_tree_delete);
        if (!tree) return false;  // Timeout, error or cap: skip the file. No textual fallback.
        if (!extract_tree(path, text, tree.get(), defs, sites, imports)) return false;
        // Keep textual calls the parser can miss, such as `new Type`.
        std::vector<Def> extra_defs;
        std::vector<Site> extra_sites;
        std::vector<Import> extra_imports;
        if (!extract_textual(path, text, extra_defs, extra_sites, extra_imports)) return false;
        std::set<std::pair<int, string>> seen;
        for (const auto& site : sites) seen.insert({site.line, site.callee});
        for (auto& site : extra_sites) {
            if (!seen.insert({site.line, site.callee}).second) continue;
            if (sites.size() >= most_file_sites) return false;
            sites.push_back(std::move(site));
        }
        std::set<std::pair<string, string>> imported;
        for (const auto& item : imports) imported.insert({item.local, item.module});
        for (auto& item : extra_imports) {
            if (!imported.insert({item.local, item.module}).second) continue;
            if (imports.size() >= most_file_imports) return false;
            imports.push_back(std::move(item));
        }
        return true;
    }
#endif
    if (!extract_textual(path, text, defs, sites, imports)) return false;
    // `sym name` in Rust/C even on the textual path.
    int number = 0;
    std::istringstream in(text);
    string line;
    string owner;
    while (std::getline(in, line)) {
        ++number;
        if (auto at = line.find("sym "); at != string::npos) {
            auto name = last_ident(string_view(line).substr(at + 4));
            if (!identifier(name)) continue;
            if (sites.size() >= most_file_sites) return false;
            sites.push_back({string(path), owner, clean_text(name, 192), {}, clean_text(line), number});
        }
    }
    return true;
}

string resolve_module_path(const Inventory& inv, string_view from, string_view module) {
    string cleaned(module);
    for (char& c : cleaned)
        if (c == ':' || c == '.') c = '/';
    while (cleaned.starts_with("./")) cleaned.erase(0, 2);
    const auto slash = from.rfind('/');
    const string dir = slash == string_view::npos ? string{} : string(from.substr(0, slash + 1));
    const string candidates[] = {
        cleaned, cleaned + ".rs", cleaned + ".ts", cleaned + ".py", cleaned + ".js",
        dir + cleaned, dir + cleaned + ".ts", dir + cleaned + ".js", dir + cleaned + ".py",
        cleaned + "/mod.rs", cleaned + "/index.ts", cleaned + "/__init__.py",
        dir + cleaned + "/index.ts",
    };
    for (const auto& candidate : candidates)
        if (inv.files.contains(candidate)) return candidate;
    // Match by module stem.
    const auto stem = module_stem(module);
    for (const auto& [path, _] : inv.files)
        if (module_stem(path) == stem) return path;
    return {};
}

void resolve_edges(const Inventory& inv, const std::vector<Def>& defs, const std::vector<Site>& sites,
                   const std::vector<Import>& imports, std::vector<Edge>& edges) {
    std::unordered_map<string, std::vector<const Def*>> by_name;
    for (const auto& def : defs) by_name[def.name].push_back(&def);
    std::map<std::pair<string, string>, string> imported;  // (path, local) -> module path
    for (const auto& item : imports) {
        auto target = resolve_module_path(inv, item.path, item.module);
        if (!target.empty()) imported[{item.path, item.local}] = target;
        imported[{item.path, module_stem(item.module)}] = target.empty() ? item.module : target;
    }

    for (const auto& site : sites) {
        auto found = by_name.find(site.callee);
        if (found == by_name.end()) continue;
        std::vector<const Def*> candidates;
        const auto from_lang = family_of(graph_language(site.path));
        for (auto* def : found->second) {
            const auto to_lang = family_of(graph_language(def->path));
            if (!from_lang.empty() && !to_lang.empty() && from_lang != to_lang && from_lang != "asm" && to_lang != "asm" &&
                from_lang != "linker" && to_lang != "linker")
                continue;
            candidates.push_back(def);
        }
        if (candidates.empty()) continue;

        auto pick_exact = [&](auto pred) -> const Def* {
            const Def* hit = nullptr;
            for (auto* def : candidates) {
                if (!pred(def)) continue;
                if (hit) return nullptr;
                hit = def;
            }
            return hit;
        };

        const Def* chosen = nullptr;
        string confidence = "name-only";
        if (!site.receiver.empty()) {
            chosen = pick_exact([&](const Def* def) {
                return def->owner == site.receiver || module_stem(def->path) == site.receiver;
            });
            if (chosen) confidence = "exact";
        }
        if (!chosen) {
            if (auto it = imported.find({site.path, site.callee}); it != imported.end()) {
                chosen = pick_exact([&](const Def* def) { return def->path == it->second; });
                if (chosen) confidence = "exact";
            }
        }
        if (!chosen) {
            chosen = pick_exact([&](const Def* def) { return def->path == site.path; });
            if (chosen) confidence = "exact";
        }
        if (!chosen && candidates.size() == 1) {
            chosen = candidates[0];
            confidence = imported.contains({site.path, site.callee}) ? "exact" : "name-only";
        }
        auto emit = [&](const Def* def, string_view conf) {
            if (edges.size() >= most_edges * 8) return;
            edges.push_back({site.path, site.caller, def->path, def->name, string(conf), site.text, site.line, def->line});
        };
        if (chosen) emit(chosen, confidence);
        else
            for (auto* def : candidates) emit(def, "name-only");
    }
}

void create_tables(Database& db) {
    db.exec("CREATE TABLE IF NOT EXISTS call_graph_meta(k TEXT PRIMARY KEY, v TEXT);"
            "CREATE TABLE IF NOT EXISTS call_graph_defs(path TEXT, name TEXT, kind TEXT, owner TEXT, signature TEXT,"
            " line INTEGER, end_line INTEGER);"
            "CREATE TABLE IF NOT EXISTS call_graph_sites(path TEXT, caller TEXT, callee TEXT, receiver TEXT, text TEXT,"
            " line INTEGER);"
            "CREATE TABLE IF NOT EXISTS call_graph_edges(caller_path TEXT, caller TEXT, callee_path TEXT, callee TEXT,"
            " confidence TEXT, text TEXT, call_line INTEGER, callee_line INTEGER);"
            "CREATE INDEX IF NOT EXISTS call_graph_edges_callee ON call_graph_edges(callee);"
            "CREATE INDEX IF NOT EXISTS call_graph_edges_caller ON call_graph_edges(caller);");
}

string meta_value(Database& db, string_view key) {
    Statement row(db, "SELECT v FROM call_graph_meta WHERE k=?");
    row.bind(1, key);
    return row.row() ? row.text(0) : string{};
}

string module_symbol(string_view path, string_view name) {
    if (!path.ends_with(".rs") || name.empty()) return string(name);
    const auto slash = path.rfind('/');
    auto stem = slash == string_view::npos ? path : path.substr(slash + 1);
    if (stem.ends_with(".rs")) stem.remove_suffix(3);
    if (stem == "lib" || stem == "main" || stem == "mod" || stem == name) return string(name);
    return string(stem) + "::" + string(name);
}

json::object edge_row(const Edge& edge, bool callers) {
    const string raw = callers ? (edge.caller.empty() ? edge.callee : edge.caller) : edge.callee;
    const string symbol = clean_text(raw, 192);
    const string qualified = clean_text(module_symbol(callers ? edge.caller_path : edge.callee_path, raw), 192);
    json::object row{{"path", callers ? edge.caller_path : edge.callee_path},
                     {"line", callers ? edge.call_line : edge.callee_line},
                     {"symbol", symbol},
                     {"call_line", edge.call_line},
                     {"confidence", edge.confidence},
                     {"certainty", "inferred"},
                     {"reason", edge.confidence == "exact" ? "exact" : "name_only"}};
    if (qualified != symbol) row["qualified"] = qualified;
    if (auto text = clean_text(edge.text); !text.empty()) row["text"] = std::move(text);
    return row;
}

std::vector<Edge> load_edges(Database& db) {
    std::vector<Edge> edges;
    Statement rows(db, "SELECT caller_path,caller,callee_path,callee,confidence,text,call_line,callee_line FROM call_graph_edges");
    while (rows.row()) {
        edges.push_back({rows.text(0), rows.text(1), rows.text(2), rows.text(3), rows.text(4), rows.text(5),
                         rows.number(6), rows.number(7)});
    }
    return edges;
}

std::vector<Def> load_defs(Database& db, string_view name, string_view path) {
    std::vector<Def> defs;
    Statement rows(db, path.empty() ? "SELECT path,name,kind,owner,signature,line,end_line FROM call_graph_defs WHERE name=?"
                                    : "SELECT path,name,kind,owner,signature,line,end_line FROM call_graph_defs WHERE name=? AND path=?");
    rows.bind(1, name);
    if (!path.empty()) rows.bind(2, path);
    while (rows.row())
        defs.push_back({rows.text(0), rows.text(1), rows.text(2), rows.text(3), rows.text(4), rows.number(5), rows.number(6)});
    return defs;
}

void rank_rows(json::array& rows) {
    std::stable_sort(rows.begin(), rows.end(), [](const json::value& a, const json::value& b) {
        const auto& left = a.as_object();
        const auto& right = b.as_object();
        const bool left_exact = left.contains("confidence") && left.at("confidence").as_string() == "exact";
        const bool right_exact = right.contains("confidence") && right.at("confidence").as_string() == "exact";
        if (left_exact != right_exact) return left_exact;
        const int left_hop = left.contains("hop") ? static_cast<int>(left.at("hop").as_int64()) : 1;
        const int right_hop = right.contains("hop") ? static_cast<int>(right.at("hop").as_int64()) : 1;
        return left_hop < right_hop;
    });
}

void merge_rows(json::array& into, const json::array& extra) {
    std::set<std::tuple<string, int, string>> seen;
    for (const auto& item : into) {
        const auto& row = item.as_object();
        seen.insert({row.contains("path") ? string(row.at("path").as_string()) : string{},
                     row.contains("call_line") ? static_cast<int>(row.at("call_line").as_int64())
                                               : row.contains("line") ? static_cast<int>(row.at("line").as_int64()) : 0,
                     row.contains("symbol") ? string(row.at("symbol").as_string()) : string{}});
    }
    for (const auto& item : extra) {
        const auto& row = item.as_object();
        auto key = std::tuple{row.contains("path") ? string(row.at("path").as_string()) : string{},
                              row.contains("call_line") ? static_cast<int>(row.at("call_line").as_int64())
                                                        : row.contains("line") ? static_cast<int>(row.at("line").as_int64()) : 0,
                              row.contains("symbol") ? string(row.at("symbol").as_string()) : string{}};
        if (seen.insert(key).second) into.push_back(item);
    }
}

void enrich_existing(json::array& rows, const json::array& graph_rows) {
    for (auto& item : rows) {
        auto& row = item.as_object();
        const string path = row.contains("path") ? string(row.at("path").as_string()) : string{};
        const int line = row.contains("call_line") ? static_cast<int>(row.at("call_line").as_int64())
                         : row.contains("line") ? static_cast<int>(row.at("line").as_int64()) : 0;
        const json::object* matched = nullptr;
        for (const auto& extra : graph_rows) {
            const auto& g = extra.as_object();
            if (g.contains("path") && string(g.at("path").as_string()) == path &&
                ((g.contains("call_line") && static_cast<int>(g.at("call_line").as_int64()) == line) ||
                 (g.contains("line") && static_cast<int>(g.at("line").as_int64()) == line))) {
                matched = &g;
                break;
            }
        }
        // Copy source text only. A text match must not overwrite confidence.
        if (matched && !row.contains("text") && matched->contains("text"))
            row["text"] = clean_text(matched->at("text").as_string());
        if (!row.contains("confidence")) {
            if (matched && matched->contains("confidence")) row["confidence"] = matched->at("confidence");
            else row["confidence"] = row.contains("certainty") && row.at("certainty").as_string() == "certain" ? "exact" : "name-only";
        }
    }
}

bool fits_budget(const json::object& packet, int64_t budget) {
    return static_cast<int64_t>(json_size(packet)) + 1 <= budget;
}

void note_omitted(json::object& packet, string_view key, size_t dropped) {
    if (!dropped) return;
    const string name = string(key) + "_omitted";
    int64_t prior = 0;
    if (packet.contains(name)) {
        const auto& value = packet.at(name);
        prior = value.is_int64() ? value.as_int64() : static_cast<int64_t>(value.to_number<uint64_t>());
    }
    packet[name] = prior + static_cast<int64_t>(dropped);
    packet["complete"] = false;
}

int clamp_hops(int hops) {
    if (hops < 1) return 1;
    if (hops > max_hops) return max_hops;
    return hops;
}

size_t cap_rows(json::array& rows) {
    if (rows.size() <= call_graph_most_rows) return 0;
    const size_t dropped = rows.size() - call_graph_most_rows;
    rows.resize(call_graph_most_rows);
    return dropped;
}

int row_hop(const json::object& row) {
    if (!row.contains("hop")) return 1;
    const auto& value = row.at("hop");
    return static_cast<int>(value.is_int64() ? value.as_int64() : value.to_number<int64_t>());
}

// Stop as soon as the packet fits. Order: indirect text, mentions after the
// first 6, those 6 cut to path:line, indirect rows, confidence on direct rows,
// the first 6 mentions, direct row text, then direct rows. Signature leaves
// last. Direct text stays after confidence because it carries the call line.
// New rows leave before existing rows. Every removed row is counted.
// callers stays a list, including [].
void fit_graph_packet(json::object& packet, int64_t budget, size_t keep_callers, size_t keep_callees) {
    auto over = [&] { return !fits_budget(packet, budget); };
    if (!over()) return;

    auto drop_indirect_text = [&] {
        for (string_view key : {"callers", "callees"}) {
            if (!packet.contains(key) || !packet.at(key).is_array()) continue;
            for (auto& item : packet.at(key).as_array()) {
                if (!over()) return;
                if (!item.is_object()) continue;
                auto& row = item.as_object();
                if (row_hop(row) > 1) row.erase("text");
            }
        }
    };
    drop_indirect_text();
    if (!over()) return;

    auto drop_mentions_after = [&](size_t keep) {
        if (!packet.contains("mentions") || !packet.at("mentions").is_array()) return;
        size_t dropped = 0;
        while (packet.contains("mentions") && packet.at("mentions").as_array().size() > keep && over()) {
            packet.at("mentions").as_array().pop_back();
            ++dropped;
        }
        // note_omitted inserts keys and can move the object storage. Do not keep a
        // reference to the mentions array across that call.
        note_omitted(packet, "mentions", dropped);
        if (packet.contains("mentions") && packet.at("mentions").as_array().empty()) packet.erase("mentions");
    };
    drop_mentions_after(6);
    if (!over()) return;

    if (packet.contains("mentions") && packet.at("mentions").is_array()) {
        for (auto& item : packet.at("mentions").as_array()) {
            if (!item.is_object()) continue;
            auto& row = item.as_object();
            json::object slim;
            if (row.contains("path")) slim["path"] = row.at("path");
            if (row.contains("line")) slim["line"] = row.at("line");
            row = std::move(slim);
            if (!over()) return;
        }
    }
    if (!over()) return;

    auto drop_indirect_rows = [&](string_view key, size_t keep, bool newer_only) {
        if (!packet.contains(key) || !packet.at(key).is_array()) return;
        size_t dropped = 0;
        for (size_t n = packet.at(key).as_array().size(); n-- > 0 && over();) {
            auto& rows = packet.at(key).as_array();
            const size_t i = n;
            if (newer_only && i < keep) continue;
            if (!newer_only && i >= keep) continue;
            if (!rows[i].is_object() || row_hop(rows[i].as_object()) <= 1) continue;
            rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(i));
            ++dropped;
        }
        note_omitted(packet, key, dropped);
    };
    drop_indirect_rows("callers", keep_callers, true);
    drop_indirect_rows("callees", keep_callees, true);
    if (!over()) return;
    drop_indirect_rows("callers", keep_callers, false);
    drop_indirect_rows("callees", keep_callees, false);
    if (!over()) return;

    auto drop_direct_field = [&](string_view field) {
        for (string_view key : {"callers", "callees"}) {
            if (!packet.contains(key) || !packet.at(key).is_array()) continue;
            for (auto& item : packet.at(key).as_array()) {
                if (!over()) return;
                if (!item.is_object()) continue;
                auto& row = item.as_object();
                if (row_hop(row) > 1) continue;
                row.erase(string(field));
            }
        }
    };
    drop_direct_field("confidence");
    if (!over()) return;

    drop_mentions_after(0);
    if (!over()) return;

    drop_direct_field("text");
    if (!over()) return;

    auto drop_new_rows = [&](string_view key, size_t keep) {
        if (!packet.contains(key) || !packet.at(key).is_array()) return;
        size_t dropped = 0;
        while (packet.contains(key) && packet.at(key).as_array().size() > keep && over()) {
            packet.at(key).as_array().pop_back();
            ++dropped;
        }
        note_omitted(packet, key, dropped);
    };
    drop_new_rows("callers", keep_callers);
    drop_new_rows("callees", keep_callees);
    if (!over()) return;

    auto drop_existing_rows = [&](string_view key) {
        if (!packet.contains(key) || !packet.at(key).is_array()) return;
        size_t dropped = 0;
        while (packet.contains(key) && !packet.at(key).as_array().empty() && over()) {
            packet.at(key).as_array().pop_back();
            ++dropped;
        }
        note_omitted(packet, key, dropped);
    };
    drop_existing_rows("callers");
    drop_existing_rows("callees");
    if (!packet.contains("callers")) packet["callers"] = json::array{};
    if (!over()) return;

    if (packet.contains("signature")) packet.erase("signature");
    // The skip flag stays through the trim above. Drop it only when the packet
    // still cannot fit, so a hard budget can still return an answer.
    if (over() && packet.contains("call_graph_limit")) packet.erase("call_graph_limit");
}

}  // namespace

string clean_text(string_view text, size_t cap) { return clean_text_impl(text, cap); }

void ensure_call_graph(Database& db, const Inventory& inv) {
    create_tables(db);
    const string snapshot = inv.snapshot;
    if (meta_value(db, "snapshot") == snapshot && meta_value(db, "rules") == graph_rules) return;

    std::vector<Def> defs;
    std::vector<Site> sites;
    std::vector<Import> imports;
    bool limited = false;
    for (const auto& [path, text] : inv.files) {
        if (graph_language(path).empty() && !asm_path(path) && !linker_path(path)) continue;
        std::vector<Def> file_defs;
        std::vector<Site> file_sites;
        std::vector<Import> file_imports;
        bool kept = false;
        try {
            kept = extract_file(path, text, file_defs, file_sites, file_imports);
        } catch (...) {
            kept = false;
        }
        if (!kept) {
            limited = true;
            continue;
        }
        if (defs.size() + file_defs.size() > most_repo_defs || sites.size() + file_sites.size() > most_repo_sites ||
            imports.size() + file_imports.size() > most_repo_imports) {
            limited = true;
            continue;
        }
        defs.insert(defs.end(), file_defs.begin(), file_defs.end());
        sites.insert(sites.end(), file_sites.begin(), file_sites.end());
        imports.insert(imports.end(), file_imports.begin(), file_imports.end());
    }
    std::vector<Edge> edges;
    resolve_edges(inv, defs, sites, imports, edges);

    db.exec("DELETE FROM call_graph_defs; DELETE FROM call_graph_sites; DELETE FROM call_graph_edges; DELETE FROM call_graph_meta;");
    {
        Statement insert(db, "INSERT INTO call_graph_defs VALUES(?,?,?,?,?,?,?)");
        for (const auto& def : defs) {
            insert.bind(1, def.path);
            insert.bind(2, clean_text(def.name, 192));
            insert.bind(3, def.kind);
            insert.bind(4, def.owner);
            insert.bind(5, clean_text(def.signature));
            insert.bind(6, def.line);
            insert.bind(7, def.end_line);
            insert.write();
        }
    }
    {
        Statement insert(db, "INSERT INTO call_graph_sites VALUES(?,?,?,?,?,?)");
        for (const auto& site : sites) {
            insert.bind(1, site.path);
            insert.bind(2, site.caller);
            insert.bind(3, site.callee);
            insert.bind(4, site.receiver);
            insert.bind(5, clean_text(site.text));
            insert.bind(6, site.line);
            insert.write();
        }
    }
    {
        Statement insert(db, "INSERT INTO call_graph_edges VALUES(?,?,?,?,?,?,?,?)");
        for (const auto& edge : edges) {
            insert.bind(1, edge.caller_path);
            insert.bind(2, edge.caller);
            insert.bind(3, edge.callee_path);
            insert.bind(4, edge.callee);
            insert.bind(5, edge.confidence);
            insert.bind(6, clean_text(edge.text));
            insert.bind(7, edge.call_line);
            insert.bind(8, edge.callee_line);
            insert.write();
        }
    }
    {
        Statement insert(db, "INSERT INTO call_graph_meta VALUES(?,?)");
        insert.bind(1, "snapshot");
        insert.bind(2, snapshot);
        insert.write();
        insert.bind(1, "rules");
        insert.bind(2, graph_rules);
        insert.write();
        insert.bind(1, "limited");
        insert.bind(2, limited ? "1" : "0");
        insert.write();
    }
}

void clear_call_graph(Database& db) {
    create_tables(db);
    db.exec("DELETE FROM call_graph_defs; DELETE FROM call_graph_sites; DELETE FROM call_graph_edges; DELETE FROM call_graph_meta;");
}

void drop_call_graph_path(Database& db, string_view path) {
    create_tables(db);
    {
        Statement del(db, "DELETE FROM call_graph_defs WHERE path=?");
        del.bind(1, path);
        del.write();
    }
    {
        Statement del(db, "DELETE FROM call_graph_sites WHERE path=?");
        del.bind(1, path);
        del.write();
    }
    {
        Statement del(db, "DELETE FROM call_graph_edges WHERE caller_path=? OR callee_path=?");
        del.bind(1, path);
        del.bind(2, path);
        del.write();
    }
}

bool call_graph_limited(Database& db) {
    create_tables(db);
    return meta_value(db, "limited") == "1";
}

json::array graph_callers(Database& db, const Inventory& inv, string_view symbol, string_view path, int hops) {
    ensure_call_graph(db, inv);
    hops = clamp_hops(hops);
    json::array rows;
    auto edges = load_edges(db);
    std::unordered_set<string> frontier{string(symbol)};
    std::unordered_set<string> seen;
    for (int hop = 1; hop <= hops; ++hop) {
        std::unordered_set<string> next;
        for (const auto& edge : edges) {
            if (!frontier.contains(edge.callee)) continue;
            if (!path.empty() && hop == 1 && edge.callee_path != path) continue;
            auto key = edge.caller_path + ":" + std::to_string(edge.call_line) + ":" + edge.caller;
            if (!seen.insert(key).second) continue;
            auto row = edge_row(edge, true);
            row["hop"] = hop;
            rows.push_back(std::move(row));
            if (!edge.caller.empty()) next.insert(edge.caller);
        }
        frontier.swap(next);
        if (frontier.empty()) break;
    }
    rank_rows(rows);
    return rows;
}

json::array graph_callees(Database& db, const Inventory& inv, string_view symbol, string_view path, int hops) {
    ensure_call_graph(db, inv);
    hops = clamp_hops(hops);
    json::array rows;
    auto edges = load_edges(db);
    std::unordered_set<string> frontier{string(symbol)};
    std::unordered_set<string> seen;
    for (int hop = 1; hop <= hops; ++hop) {
        std::unordered_set<string> next;
        for (const auto& edge : edges) {
            if (!frontier.contains(edge.caller)) continue;
            if (!path.empty() && hop == 1 && edge.caller_path != path) continue;
            auto key = edge.callee_path + ":" + std::to_string(edge.callee_line) + ":" + edge.callee;
            if (!seen.insert(key).second) continue;
            auto row = edge_row(edge, false);
            row["hop"] = hop;
            rows.push_back(std::move(row));
            next.insert(edge.callee);
        }
        frontier.swap(next);
        if (frontier.empty()) break;
    }
    rank_rows(rows);
    return rows;
}

string graph_signature(Database& db, const Inventory& inv, string_view symbol, string_view path) {
    ensure_call_graph(db, inv);
    auto defs = load_defs(db, symbol, path);
    if (defs.empty() && !path.empty()) defs = load_defs(db, symbol, {});
    if (!defs.empty()) {
        if (!defs[0].signature.empty() && defs[0].signature.find(symbol) != string::npos) return clean_text(defs[0].signature);
        auto found = inv.files.find(defs[0].path);
        if (found != inv.files.end()) {
            auto line = line_at(found->second, defs[0].line);
            if (!line.empty()) return clean_text(line);
        }
        if (!defs[0].signature.empty()) return clean_text(defs[0].signature);
    }
    if (!path.empty()) {
        auto found = inv.files.find(string(path));
        if (found != inv.files.end()) {
            std::istringstream in(found->second);
            string line;
            while (std::getline(in, line)) {
                if (line.find(string(symbol)) != string::npos && (line.find('(') != string::npos || line.find("fn ") != string::npos ||
                    line.find("def ") != string::npos || line.find("function ") != string::npos))
                    return clean_text(trim_copy(line));
            }
        }
    }
    return {};
}

int mention_rank(string_view file) {
    const auto lower_path = lower(string(file));
    if (lower_path.ends_with(".md") || lower_path.find("docs/") != string::npos) return 3;
    if (lower_path.find("src/") != string::npos || lower_path.find("kernel/") != string::npos ||
        lower_path.find("app/") != string::npos)
        return 0;
    if (lower_path.find("test") != string::npos) return 1;
    return 2;
}

void unique_mention_paths(json::array& rows) {
    std::unordered_set<string> seen;
    json::array kept;
    for (auto& item : rows) {
        const auto path = string(item.as_object().at("path").as_string());
        if (seen.insert(path).second) kept.push_back(std::move(item));
    }
    rows.swap(kept);
}

void collect_mentions(const Inventory& inv, string_view symbol, string_view path, json::array& rows,
                      std::set<std::tuple<string, int>>& seen, size_t& scanned) {
    if (symbol.empty() || symbol.size() > 256) return;
    for (const auto& [file, text] : inv.files) {
        if (!path.empty() && file == path) continue;
        if (text.size() > call_graph_parse_file || scanned + text.size() > 8 * 1024 * 1024) continue;
        scanned += text.size();
        if (text.find(symbol) == string::npos) continue;
        int number = 0;
        std::istringstream in(text);
        string line;
        while (std::getline(in, line)) {
            ++number;
            auto at = line.find(symbol);
            if (at == string::npos) continue;
            if (at && ident_char(line[at - 1])) continue;
            if (at + symbol.size() < line.size() && ident_char(line[at + symbol.size()])) continue;
            if (!seen.insert({file, number}).second) continue;
            json::object row{{"path", file}, {"line", number}, {"text", clean_text(trim_copy(line))}, {"confidence", "name-only"},
                             {"certainty", "inferred"}, {"reason", "name_only"}};
            rows.push_back(std::move(row));
            if (rows.size() >= most_mentions) return;
        }
    }
}

json::array graph_mentions(Database& db, const Inventory& inv, string_view symbol, string_view path) {
    ensure_call_graph(db, inv);
    json::array rows;
    std::set<std::tuple<string, int>> seen;
    size_t scanned = 0;
    collect_mentions(inv, symbol, path, rows, seen, scanned);
    unique_mention_paths(rows);
    std::stable_sort(rows.begin(), rows.end(), [](const json::value& a, const json::value& b) {
        return mention_rank(a.as_object().at("path").as_string()) < mention_rank(b.as_object().at("path").as_string());
    });
    return rows;
}

void attach_graph_impact(json::object& packet, Database& db, const Inventory& inv, string_view symbol, string_view path,
                         int hops, int64_t budget) {
    ensure_call_graph(db, inv);
    hops = clamp_hops(hops);
    const string file = packet.contains("path") ? string(packet.at("path").as_string()) : string(path);
    if (!packet.contains("callers")) packet["callers"] = json::array{};
    if (!packet.contains("callees")) packet["callees"] = json::array{};
    const size_t keep_callers = packet.at("callers").as_array().size();
    const size_t keep_callees = packet.at("callees").as_array().size();

    if (auto signature = graph_signature(db, inv, symbol, file); !signature.empty()) packet["signature"] = signature;

    auto callers = graph_callers(db, inv, symbol, file, hops);
    auto callees = graph_callees(db, inv, symbol, file, hops);
    // Count the graph cap only when that list will supply the packet. A nonempty
    // query-time list is only enriched, and impact already counted its own cap.
    const size_t callers_dropped = cap_rows(callers);
    const size_t callees_dropped = cap_rows(callees);

    enrich_existing(packet.at("callers").as_array(), callers);
    enrich_existing(packet.at("callees").as_array(), callees);
    auto fill_text = [&](json::array& rows) {
        for (auto& item : rows) {
            auto& row = item.as_object();
            if (row.contains("text") || !row.contains("path")) continue;
            auto found = inv.files.find(string(row.at("path").as_string()));
            if (found == inv.files.end()) continue;
            const int line = row.contains("call_line") ? static_cast<int>(row.at("call_line").as_int64())
                             : row.contains("line") ? static_cast<int>(row.at("line").as_int64()) : 0;
            if (auto text = clean_text(line_at(found->second, line)); !text.empty()) row["text"] = text;
        }
    };
    fill_text(packet.at("callers").as_array());
    fill_text(packet.at("callees").as_array());
    // Fill from the stored graph when the query-time walk found nothing. Extra rows
    // would change existing impact lists that tests pin. Keep the query-time order.
    if (packet.at("callers").as_array().empty()) {
        note_omitted(packet, "callers", callers_dropped);
        merge_rows(packet.at("callers").as_array(), callers);
        rank_rows(packet.at("callers").as_array());
        note_omitted(packet, "callers", cap_rows(packet.at("callers").as_array()));
    }
    if (packet.at("callees").as_array().empty()) {
        note_omitted(packet, "callees", callees_dropped);
        merge_rows(packet.at("callees").as_array(), callees);
        rank_rows(packet.at("callees").as_array());
        note_omitted(packet, "callees", cap_rows(packet.at("callees").as_array()));
    }

    auto mentions = graph_mentions(db, inv, symbol, file);
    std::set<std::tuple<string, int>> seen;
    for (const auto& item : mentions) {
        const auto& row = item.as_object();
        seen.insert({string(row.at("path").as_string()), static_cast<int>(row.at("line").as_int64())});
    }
    size_t scanned = 0;
    if (hops >= 2) {
        std::unordered_set<string> callee_names;
        for (const auto& item : packet.at("callees").as_array()) {
            const auto& row = item.as_object();
            const int hop = row.contains("hop") ? static_cast<int>(row.at("hop").as_int64()) : 1;
            if (hop == 1 && row.contains("symbol")) callee_names.insert(string(row.at("symbol").as_string()));
        }
        for (const auto& name : callee_names) {
            if (name == symbol) continue;
            collect_mentions(inv, name, file, mentions, seen, scanned);
            if (mentions.size() >= most_mentions) break;
        }
        unique_mention_paths(mentions);
        std::stable_sort(mentions.begin(), mentions.end(), [](const json::value& a, const json::value& b) {
            return mention_rank(a.as_object().at("path").as_string()) < mention_rank(b.as_object().at("path").as_string());
        });
    }
    if (!mentions.empty()) packet["mentions"] = std::move(mentions);
    if (call_graph_limited(db)) packet["call_graph_limit"] = true;

    fit_graph_packet(packet, budget, keep_callers, keep_callees);
}

void attach_graph_context(json::object& packet, Database& db, const Inventory& inv, string_view symbol, string_view path,
                          int64_t budget, const json::array* loaded_callers, bool full) {
    if (symbol.empty()) return;
    ensure_call_graph(db, inv);
    if (!packet.contains("callers")) packet["callers"] = json::array{};
    const size_t keep_callers = packet.at("callers").as_array().size();
    const size_t keep_callees = packet.contains("callees") ? packet.at("callees").as_array().size() : 0;
    auto callers = loaded_callers ? *loaded_callers : graph_callers(db, inv, symbol, path, 1);
    note_omitted(packet, "callers", cap_rows(callers));
    enrich_existing(packet.at("callers").as_array(), callers);
    // New graph callers stay after the callers already in the packet, so trim
    // can drop those new rows before the existing ones.
    merge_rows(packet.at("callers").as_array(), callers);
    note_omitted(packet, "callers", cap_rows(packet.at("callers").as_array()));
    if (full) {
        auto callees = graph_callees(db, inv, symbol, path, 1);
        note_omitted(packet, "callees", cap_rows(callees));
        if (!callees.empty()) {
            packet["callees"] = std::move(callees);
            rank_rows(packet.at("callees").as_array());
            note_omitted(packet, "callees", cap_rows(packet.at("callees").as_array()));
        }
    }
    if (auto signature = graph_signature(db, inv, symbol, path); !signature.empty()) {
        if (packet.contains("definitions") && !packet.at("definitions").as_array().empty()) {
            auto& first = packet.at("definitions").as_array()[0].as_object();
            if (!first.contains("signature")) first["signature"] = signature;
        }
    }
    if (call_graph_limited(db)) packet["call_graph_limit"] = true;
    fit_graph_packet(packet, budget, keep_callers, full ? keep_callees : 0);
}

void attach_graph_search(json::object& packet, Database& db, const Inventory& inv, string_view task, int64_t budget) {
    ensure_call_graph(db, inv);
    // Compact search stays unchanged: this helper is unused by the compact path.
    (void)packet;
    (void)task;
    (void)budget;
}

}  // namespace lore
