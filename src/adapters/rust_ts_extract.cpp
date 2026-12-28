#include "adapters/rust_ts_extract.hpp"

#include <algorithm>
#include <cctype>
#include <memory>
#include <string>
#include <vector>

#ifdef BRANCHLORE_TREE_SITTER
#include "adapters/parser_heap.hpp"
#include "adapters/posix.hpp"
#include <tree_sitter/api.h>
#include <time.h>
extern "C" {
const TSLanguage* tree_sitter_rust();
const TSLanguage* tree_sitter_typescript();
const TSLanguage* tree_sitter_tsx();
}
#endif

namespace lore {
namespace {

string_view extension_of(string_view path) {
    const auto file = path.substr(path.rfind('/') + 1);
    const auto dot = file.rfind('.');
    if (dot == string_view::npos || !dot) return {};
    return file.substr(dot);
}

#ifdef BRANCHLORE_TREE_SITTER
double cpu_seconds() {
    timespec now{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return static_cast<double>(now.tv_sec) + static_cast<double>(now.tv_nsec) / 1e9;
}

TSNode field(TSNode node, string_view name) {
    return ts_node_is_null(node) ? TSNode{} :
        ts_node_child_by_field_name(node, name.data(), static_cast<uint32_t>(name.size()));
}

string_view node_type(TSNode node) {
    return ts_node_is_null(node) ? string_view{} : ts_node_type(node);
}

bool identifier_text(string_view spelling) {
    if (spelling.empty() || spelling.size() > 192) return false;
    return std::ranges::all_of(spelling, [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '$' || c >= 128;
    });
}

string_view spelling(string_view text, TSNode node) {
    if (ts_node_is_null(node)) return {};
    const auto start = ts_node_start_byte(node);
    const auto end = ts_node_end_byte(node);
    if (start > end || end > text.size()) return {};
    return text.substr(start, end - start);
}

TSNode named_type(TSNode node) {
    for (int i = 0; i < 12 && !ts_node_is_null(node); ++i) {
        const auto kind = node_type(node);
        if (kind == "identifier" || kind == "type_identifier" || kind == "property_identifier" ||
            kind == "field_identifier")
            return node;
        if (kind == "generic_type" || kind == "scoped_type_identifier" || kind == "scoped_identifier" ||
            kind == "qualified_type") {
            auto inner = field(node, "type");
            if (ts_node_is_null(inner)) inner = field(node, "name");
            if (ts_node_is_null(inner)) inner = field(node, "path");
            node = inner;
            continue;
        }
        auto inner = field(node, "name");
        if (ts_node_is_null(inner) || node_type(inner) == "computed_property_name") return {};
        node = inner;
    }
    return {};
}

const TSLanguage* grammar_of(string_view format) {
    if (format == "rust") return tree_sitter_rust();
    if (format == "tsx") return tree_sitter_tsx();
    if (format == "typescript") return tree_sitter_typescript();
    return nullptr;
}

TSTree* parse_tree(const string& text, const TSLanguage* language, const char*& gap) {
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
        gap = "parse_limit";
        return nullptr;
    }
    auto* parser = ts_parser_new();
    TSTree* tree = nullptr;
    if (!language || !ts_parser_set_language(parser, language)) {
        gap = "grammar_unavailable";
    } else {
        TSInput input{};
        input.payload = const_cast<string*>(&text);
        input.read = [](void* data, uint32_t offset, TSPoint, uint32_t* bytes) -> const char* {
            const auto& s = *static_cast<const string*>(data);
            *bytes = offset < s.size() ? static_cast<uint32_t>(std::min<size_t>(s.size() - offset, 256)) : 0;
            parser_heap().spend(*bytes);
            return *bytes ? s.data() + offset : nullptr;
        };
        struct Progress {
            unsigned steps = static_cast<unsigned>(rust_ts_parse_steps);
            bool error = false, late = false;
            double end = cpu_seconds() + rust_ts_parse_cpu_seconds;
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

struct Walk {
    Outline& out;
    string_view text;
    string_view format;
    std::vector<TSNode> around;

    bool add(TSNode node, TSNode name, string_view kind, bool body) {
        name = named_type(name);
        const auto id = spelling(text, name);
        if (!identifier_text(id)) return false;
        if (out.definitions.size() == rust_ts_fact_limit) {
            out.complete = false;
            out.gap = "extraction_limit";
            return false;
        }
        size_t begin = ts_node_start_byte(node);
        for (auto prev = ts_node_prev_named_sibling(node); !ts_node_is_null(prev); prev = ts_node_prev_named_sibling(prev)) {
            const auto t = node_type(prev);
            if (t != "attribute_item" && t != "inner_attribute_item" && t != "decorator") break;
            begin = ts_node_start_byte(prev);
        }
        for (size_t up = 0; up < around.size(); ++up) {
            const auto outer = around[around.size() - 1 - up];
            const auto t = node_type(outer);
            const bool list = t == "lexical_declaration" || t == "variable_declaration";
            if (t != "export_statement" && t != "ambient_declaration" && t != "decorator" &&
                !(list && ts_node_named_child_count(outer) == 1))
                break;
            begin = std::min(begin, static_cast<size_t>(ts_node_start_byte(outer)));
            node = outer;
        }
        out.definitions.push_back({id, kind, {}, begin, ts_node_end_byte(node), ts_node_start_byte(name), body});
        return true;
    }

    bool exported() const {
        for (auto node : around)
            if (node_type(node) == "export_statement") return true;
        return false;
    }

    bool function_value(TSNode value) const {
        const auto kind = node_type(value);
        return kind == "arrow_function" || kind == "function_expression" || kind == "generator_function" ||
               kind == "function";
    }

    void visit(TSNode node) {
        const auto t = node_type(node);
        if (format == "rust") {
            if (t == "function_item" || t == "function_signature_item")
                add(node, field(node, "name"), "function", t == "function_item");
            else if (t == "struct_item" || t == "union_item") add(node, field(node, "name"), "struct", true);
            else if (t == "enum_item") add(node, field(node, "name"), "enum", true);
            else if (t == "trait_item") add(node, field(node, "name"), "trait", true);
            else if (t == "impl_item") add(node, field(node, "type"), "impl", true);
            else if (t == "mod_item") add(node, field(node, "name"), "module", !ts_node_is_null(field(node, "body")));
            else if (t == "type_item") add(node, field(node, "name"), "type", true);
            else if (t == "const_item" || t == "static_item") add(node, field(node, "name"), "variable", true);
            else if (t == "macro_definition") add(node, field(node, "name"), "function", true);
            return;
        }
        if (t == "function_declaration" || t == "generator_function_declaration" || t == "function_signature")
            add(node, field(node, "name"), "function", t != "function_signature");
        else if (t == "class_declaration" || t == "abstract_class_declaration")
            add(node, field(node, "name"), "class", true);
        else if (t == "interface_declaration") add(node, field(node, "name"), "interface", true);
        else if (t == "type_alias_declaration") add(node, field(node, "name"), "type", true);
        else if (t == "enum_declaration") add(node, field(node, "name"), "enum", true);
        else if (t == "method_definition" || t == "method_signature" || t == "abstract_method_signature")
            add(node, field(node, "name"), "function", t == "method_definition");
        else if (t == "internal_module" || t == "module")
            add(node, field(node, "name"), "module", true);
        else if (t == "variable_declarator") {
            if (function_value(field(node, "value")))
                add(node, field(node, "name"), "function", true);
            else
                add(node, field(node, "name"), "variable", true);
        } else if ((t == "public_field_definition" || t == "field_definition") &&
                   function_value(field(node, "value")))
            add(node, field(node, "name"), "function", true);
    }
};
#endif

}  // namespace

string_view rust_ts_format(string_view path) {
    auto ext = string(extension_of(path));
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == ".rs") return "rust";
    if (ext == ".tsx") return "tsx";
    if (ext == ".ts" || ext == ".mts" || ext == ".cts") return "typescript";
    return {};
}

bool rust_ts_path(string_view path) { return !rust_ts_format(path).empty(); }

void rust_ts_extract(string_view path, const string& text, Outline& out) {
    const auto format = rust_ts_format(path);
    if (format.empty()) return;
    if (text.size() > rust_ts_most_file) {
        out.gap = "extraction_limit";
        return;
    }
#ifdef BRANCHLORE_TREE_SITTER
    const char* gap = nullptr;
    std::unique_ptr<TSTree, decltype(&ts_tree_delete)> tree(parse_tree(text, grammar_of(format), gap), ts_tree_delete);
    if (!tree) {
        out.gap = gap ? gap : "parse_error";
        return;
    }
    auto root = ts_tree_root_node(tree.get());
    if (ts_node_has_error(root)) {
        out.gap = "parse_error";
        return;
    }
    out.definitions.clear();
    out.gap = nullptr;
    auto cursor = ts_tree_cursor_new(root);
    std::unique_ptr<TSTreeCursor, decltype(&ts_tree_cursor_delete)> held(&cursor, ts_tree_cursor_delete);
    Walk walk{out, text, format, {}};
    bool more = true;
    while (more && out.definitions.size() < rust_ts_fact_limit) {
        auto node = ts_tree_cursor_current_node(&cursor);
        if (ts_node_is_named(node)) walk.visit(node);
        if (ts_tree_cursor_goto_first_child(&cursor)) {
            walk.around.push_back(node);
            continue;
        }
        while (more && !ts_tree_cursor_goto_next_sibling(&cursor)) {
            more = ts_tree_cursor_goto_parent(&cursor);
            if (more) walk.around.pop_back();
        }
    }
    if (more) {
        out.complete = false;
        if (!out.gap) out.gap = "extraction_limit";
    }
    for (auto& call : out.calls) call.owner = -1;
    out.basis = "syntactic";
    settle(text, out);
#else
    (void)out;
    out.gap = "grammar_unavailable";
#endif
}

}  // namespace lore
