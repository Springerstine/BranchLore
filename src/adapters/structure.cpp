#include "adapters/structure.hpp"
#include "adapters/sqlite.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>

#ifdef BRANCHLORE_TREE_SITTER
#include <tree_sitter/api.h>
extern "C" {
const TSLanguage* tree_sitter_c();
const TSLanguage* tree_sitter_cpp();
const TSLanguage* tree_sitter_ruby();
const TSLanguage* tree_sitter_javascript();
}
#endif

namespace lore {
namespace {
using Lines = std::vector<const Span*>;
using Files = std::map<string, Lines>;
constexpr size_t fact_limit = 65536;

struct Fact {
    const Span* source;
    string kind;
    string symbol;
    string basis;
    const Span* target = nullptr;
    string status;
    string caller;
    const Span* owner = nullptr;
};

struct Graph {
    Files files;
    std::vector<Fact> facts;
    std::set<string> gaps;

    const Span* line(const string& path, int number = 0) const {
        auto file = files.find(path);
        if (file == files.end()) return nullptr;
        const auto& lines = file->second;
        auto it = std::lower_bound(lines.begin(), lines.end(), number,
            [](auto* s, int n) { return s->line < n; });
        return it != lines.end() && (!number || (*it)->line == number) ? *it : nullptr;
    }

    void add(const Span* s, string_view kind, string_view name, string_view basis,
             const Span* target = nullptr, string_view status = {}) {
        if (!s || name.size() > 192 || facts.size() == fact_limit) {
            gaps.insert("extraction_limit");
            return;
        }
        facts.push_back({s, string(kind), string(name), string(basis), target, string(status), {}});
    }

    const Span* relative(const string& from, string_view name) const {
        if (name.empty() || name.size() > 2048 || name.front() == '/') return nullptr;
        // Lexical normalization only: no filesystem access, including for ../ imports.
        return line((fs::path(from).parent_path() / name).lexically_normal().generic_string());
    }
};

string format(const string& path) {
    auto file = fs::path(path);
    auto ext = file.extension().string();
    if (ext == ".c") return "c";
    if (ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".C" ||
        ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx") return "cpp";
    if (ext == ".rb") return "ruby";
    if (ext == ".js" || ext == ".mjs" || ext == ".cjs" || ext == ".jsx") return "javascript";
    if (file.filename() == "CMakeLists.txt") return "cmake";
    if (file.filename() == "package.json") return "package";
    return "text";
}

bool identifier(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$' ||
           static_cast<unsigned char>(c) >= 128;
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

TSNode declarator(TSNode node) {
    for (int i = 0; i < 12; ++i) {
        if (type(node) == "identifier" || type(node) == "field_identifier" ||
            type(node) == "type_identifier") return node;
        node = field(node, type(node) == "qualified_identifier" ? "name" : "declarator");
        if (ts_node_is_null(node)) break;
    }
    return {};
}

void extract(Graph& graph, const string& path, string_view text, string_view lang, TSNode node) {
    auto value = [&](TSNode n) -> string_view {
        if (ts_node_is_null(n)) return {};
        auto start = ts_node_start_byte(n);
        return text.substr(start, ts_node_end_byte(n) - start);
    };
    auto location = [&](TSNode n) { return graph.line(path, ts_node_start_point(n).row + 1); };
    auto kind = type(node);
    TSNode name{}, source{};
    string_view relation = "defines";
    bool dynamic = false, relative = false;
    if (kind == "function_definition" || kind == "type_definition") {
        name = declarator(node);
    } else if (kind == "function_declarator") {
        auto parent = type(ts_node_parent(node));
        if (parent != "declaration" && parent != "field_declaration") return;
        name = declarator(node);
        relation = "declares";
    } else if (kind == "class_specifier" || kind == "struct_specifier" || kind == "enum_specifier") {
        name = field(node, "name");
        if (ts_node_is_null(field(node, "body"))) relation = "declares";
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
            relation = "possible_call";
            dynamic = lang == "ruby" || type(name) != "identifier";
            if (type(name) == "member_expression") name = field(name, "property");
            else if (type(name) == "field_expression") name = field(name, "field");
            else if (type(name) == "qualified_identifier") name = field(name, "name");
        }
    } else {
        return;
    }
    if (!ts_node_is_null(source)) {
        auto literal = value(source);
        const Span* target = nullptr;
        string_view status = "unresolved";
        if ((type(source) == "string_literal" || type(source) == "string") &&
            literal.size() > 2 && literal.size() <= 2048 &&
            literal.find('\\') == string_view::npos && literal.find("#{") == string_view::npos) {
            auto ref = literal.substr(1, literal.size() - 2);
            if (relative || (lang == "javascript" && (ref.starts_with("./") || ref.starts_with("../")))) {
                target = graph.relative(path, ref);
                if (target) status = "literal_path";
                else if (lang == "ruby" || lang == "javascript") {
                    target = graph.relative(path, string(ref) + (lang == "ruby" ? ".rb" : ".js"));
                    if (target) status = "extension_candidate";
                }
            }
        }
        graph.add(location(source), "imports", {}, "syntactic", target, status);
    } else if (!ts_node_is_null(name)) {
        auto symbol = value(name);
        if (symbol.empty() || !std::ranges::all_of(symbol, identifier)) {
            graph.gaps.insert("unsupported_symbol");
            return;
        }
        auto before = graph.facts.size();
        graph.add(location(name), relation, symbol, "syntactic", nullptr, dynamic ? "dynamic_unknown" : "");
        if (relation != "possible_call" || before == graph.facts.size()) return;
        // Use syntax ancestry, not the preceding definition (which may be a sibling).
        auto parent = ts_node_parent(node);
        for (int depth = 0; depth < 64 && !ts_node_is_null(parent); ++depth, parent = ts_node_parent(parent)) {
            auto t = type(parent);
            if (t == "lambda_expression" || t == "lambda") return;
            TSNode owner{};
            if (t == "function_definition") owner = declarator(parent);
            else if (t == "method" || t == "singleton_method" || t == "method_definition" ||
                     t == "function_declaration" || t == "generator_function_declaration")
                owner = field(parent, "name");
            else if (t == "arrow_function" || t == "function_expression" || t == "generator_function") {
                auto variable = ts_node_parent(parent);
                if (type(variable) != "variable_declarator") return;
                owner = field(variable, "name");
            } else continue;
            auto id = value(owner);
            if (!id.empty() && id.size() <= 192 && std::ranges::all_of(id, identifier)) {
                graph.facts.back().caller = id;
                graph.facts.back().owner = location(owner);
            }
            return;
        }
    }
}
#endif

bool syntax(Graph& graph, const string& path, const string& text, string_view lang) {
#ifdef BRANCHLORE_TREE_SITTER
    auto* language = lang == "c" ? tree_sitter_c() : lang == "cpp" ? tree_sitter_cpp() :
                     lang == "ruby" ? tree_sitter_ruby() : tree_sitter_javascript();
    std::unique_ptr<TSParser, decltype(&ts_parser_delete)> parser(ts_parser_new(), ts_parser_delete);
    if (!parser || !ts_parser_set_language(parser.get(), language)) {
        graph.gaps.insert("grammar_unavailable");
        return false;
    }
    TSInput input{};
    input.payload = const_cast<string*>(&text);
    input.read = [](void* data, uint32_t offset, TSPoint, uint32_t* bytes) -> const char* {
        const auto& s = *static_cast<const string*>(data);
        *bytes = offset < s.size() ? static_cast<uint32_t>(s.size() - offset) : 0;
        return *bytes ? s.data() + offset : nullptr;
    };
    unsigned remaining = 50000;
    TSParseOptions options{&remaining, [](TSParseState* state) {
        return --*static_cast<unsigned*>(state->payload) == 0;
    }};
    std::unique_ptr<TSTree, decltype(&ts_tree_delete)> tree(
        ts_parser_parse_with_options(parser.get(), nullptr, input, options), ts_tree_delete);
    if (!tree) {
        graph.gaps.insert("parse_limit");
        return false;
    }
    auto root = ts_tree_root_node(tree.get());
    if (ts_node_has_error(root)) {
        graph.gaps.insert("parse_error");
        return false;
    }
    auto cursor = ts_tree_cursor_new(root);
    do {
        auto node = ts_tree_cursor_current_node(&cursor);
        if (ts_node_is_named(node)) extract(graph, path, text, lang, node);
        if (ts_tree_cursor_goto_first_child(&cursor)) continue;
        while (!ts_tree_cursor_goto_next_sibling(&cursor)) {
            if (!ts_tree_cursor_goto_parent(&cursor)) {
                ts_tree_cursor_delete(&cursor);
                return true;
            }
        }
    } while (graph.facts.size() < fact_limit);
    ts_tree_cursor_delete(&cursor);
    graph.gaps.insert("extraction_limit");
    return false;
#else
    graph.gaps.insert("grammar_unavailable");
    if (lang != "c" && lang != "cpp") return false;
    // Literal C/C++ fallback: searchable leads only, never claimed resolution.
    const Span* owner = nullptr;
    string caller;
    std::istringstream input(text);
    string line;
    int number = 0;
    auto ident = [](string_view value) {
        if (value.empty() || value.size() > 192) return false;
        if (!std::isalpha(static_cast<unsigned char>(value.front())) && value.front() != '_') return false;
        return std::ranges::all_of(value, identifier);
    };
    while (std::getline(input, line)) {
        ++number;
        auto* span = graph.line(path, number);
        if (!span) continue;
        string trimmed = line;
        auto hash = trimmed.find("//");
        if (hash != string::npos) trimmed.resize(hash);
        auto paren = trimmed.find('(');
        if (paren != string::npos) {
            auto end = paren;
            while (end > 0 && std::isspace(static_cast<unsigned char>(trimmed[end - 1]))) --end;
            auto start = end;
            while (start > 0 && identifier(trimmed[start - 1])) --start;
            auto name = trimmed.substr(start, end - start);
            bool definition = trimmed.find("void ") != string::npos || trimmed.find("int ") != string::npos ||
                              trimmed.find("bool ") != string::npos || trimmed.find("auto ") != string::npos;
            if (definition && ident(name) && trimmed.find(';') == string::npos) {
                graph.add(span, "defines", name, "textual");
                owner = span;
                caller = name;
            }
        }
        words(trimmed, [&](string_view word) {
            auto pos = trimmed.find(string(word) + "(");
            if (pos == string::npos || !ident(word)) return;
            if (word == "if" || word == "for" || word == "while" || word == "switch" || word == "return" ||
                word == "sizeof") return;
            if (!caller.empty() && word == caller && trimmed.find("void ") != string::npos) return;
            auto before = graph.facts.size();
            graph.add(span, "possible_call", word, "textual");
            if (before != graph.facts.size() && owner) {
                graph.facts.back().caller = caller;
                graph.facts.back().owner = owner;
            }
        });
    }
    return false;
#endif
}

// A deliberately small, literal-only subset. Never expand variables or run CMake.
void cmake(Graph& graph, const string& path) {
    std::vector<std::pair<string, const Span*>> args;
    string command;
    for (auto* s : graph.files.at(path)) {
        string line = s->text.substr(0, s->text.find('#'));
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
                const auto& [name, location] = args[pos];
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

void scripts(Graph& graph, const string& path, const string& text) {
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
        graph.add(graph.line(path, line), "script", script.key(), "declared");
    }
}

bool cached_syntax(Database* db, Graph& graph, const string& path, const string& text, const string& lang) {
#ifdef BRANCHLORE_TREE_SITTER
    if (db) {
        const string key = digest("syntax-v2:" + lang + ":" + text);
        Statement cached(*db, "SELECT facts FROM syntax_outputs WHERE path=? AND key=?");
        cached.bind(1,path);
        cached.bind(2,key);
        if (cached.row()) {
            auto data = object_from(cached.text(0));
            for (const auto& item : data.at("facts").as_array()) {
                const auto& fact = item.as_array();
                auto line = graph.line(path,static_cast<int>(fact.at(0).as_int64()));
                if (!line) throw Error("storage_corrupt");
                auto before = graph.facts.size();
                graph.add(line,string(fact.at(1).as_string()),string(fact.at(2).as_string()),
                          "syntactic",nullptr,string(fact.at(3).as_string()));
                if (before != graph.facts.size() && fact.size() == 6) {
                    graph.facts.back().caller = string(fact.at(4).as_string());
                    graph.facts.back().owner = graph.line(path,static_cast<int>(fact.at(5).as_int64()));
                }
            }
            return true;
        }
        auto start = graph.facts.size();
        auto gaps = std::move(graph.gaps);
        graph.gaps.clear();
        bool parsed = syntax(graph,path,text,lang);
        bool cacheable = parsed && graph.gaps.empty();
        graph.gaps.insert(gaps.begin(),gaps.end());
        if (!cacheable) return parsed;
        json::array facts;
        for (size_t n = start; n < graph.facts.size(); ++n) {
            const auto& f = graph.facts[n];
            // Imports depend on directory membership, including files that did not exist yet.
            if (f.kind == "imports" || f.target) return true;
            json::array row{f.source->line,f.kind,f.symbol,f.status};
            if (f.owner) {
                row.emplace_back(f.caller);
                row.emplace_back(f.owner->line);
            }
            facts.emplace_back(std::move(row));
        }
        Statement save(*db,"INSERT OR REPLACE INTO syntax_outputs VALUES(?,?,?)");
        save.bind(1,path);
        save.bind(2,key);
        save.bind(3,json::serialize(json::object{{"facts",facts}}));
        save.write();
        return true;
    }
#else
    (void)db;
#endif
    return syntax(graph,path,text,lang);
}

json::object collect(Graph& graph, const Inventory& inv, const Index& index, Database* cache) {
    for (const auto& s : index.spans)
        if (inv.files.contains(s.path)) graph.files[s.path].push_back(&s);
    size_t parsed = 0, partial = 0, remaining = 32 * 1024 * 1024, attempts = 0;
    struct Counts { size_t eligible = 0, parsed = 0; };
    std::map<string, Counts> counts;
    for (const auto& [path, text] : inv.files) {
        auto lang = format(path);
        auto& count = counts[lang];
        ++count.eligible;
        if (lang == "text" || !graph.files.contains(path)) continue;
        if (text.size() > 1024 * 1024 || text.size() > remaining ||
            ++attempts > 2048 || graph.facts.size() == fact_limit) {
            graph.gaps.insert("extraction_limit");
            continue;
        }
        remaining -= text.size();
        if (lang == "cmake") cmake(graph, path);
        else if (lang == "package") scripts(graph, path, text);
        else if (cached_syntax(cache,graph,path,text,lang)) {
            ++parsed;
            ++count.parsed;
        } else {
#ifdef BRANCHLORE_TREE_SITTER
            ++partial;
#endif
        }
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

void link_calls(Graph& graph, const Bindings& bindings, const Index& index, const Inventory& inv) {
    std::map<string, Lines> definitions;
    for (const auto& f : graph.facts)
        if (f.kind == "defines") definitions[f.symbol].push_back(f.source);

    using Key = std::pair<const Span*, string>;
    std::map<Key, const Span*> resolved;
    if (!bindings.calls.empty()) {
        if (bindings.snapshot != inv.snapshot || bindings.project != index.project ||
            bindings.producer.empty() || bindings.producer.size() > 128 ||
            !utf8(bindings.producer) || bindings.calls.size() > 4096) {
            graph.gaps.insert("bindings_rejected");
        } else {
            for (const auto& call : bindings.calls) {
                auto* from = graph.line(call.path, call.line);
                auto* to = graph.line(call.target, call.target_line);
                auto it = definitions.find(call.symbol);
                if (!from || !to || call.line <= 0 || call.target_line <= 0 ||
                    it == definitions.end() || std::ranges::find(it->second, to) == it->second.end() ||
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
        auto binding = resolved.find({f.source, f.symbol});
        if (binding != resolved.end() && references.at(binding->first) == 1) {
            f.target = binding->second;
            f.kind = "call";
            f.basis = "resolved";
            f.status = {};
            resolved.erase(binding);
            continue;
        }
        if (!f.status.empty()) continue;
        auto it = definitions.find(f.symbol);
        if (it == definitions.end()) f.status = "unresolved";
        else if (it->second.size() != 1) f.status = "ambiguous";
        else if ((format(f.source->path) == "javascript") !=
                 (format(it->second.front()->path) == "javascript") ||
                 format(it->second.front()->path) == "ruby") f.status = "unresolved";
        else {
            f.target = it->second.front();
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
    using Node = std::pair<const Span*,string>;
    std::map<string,std::vector<const Fact*>> definitions;
    std::map<Node,std::vector<const Fact*>> outgoing;
    for (const auto& f : graph.facts) {
        if (f.kind == "defines") definitions[f.symbol].push_back(&f);
        if (f.owner) outgoing[{f.owner,f.caller}].push_back(&f);
    }
    bool ambiguous = false, missing = false;
    for (const auto& name : {start,end}) {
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

void mentions(Graph& graph, const Index& index, const std::set<string>& seeds,
              const std::set<string>& symbols) {
    std::set<std::pair<const Span*, string>> covered;
    for (const auto& f : graph.facts)
        if (!f.symbol.empty()) covered.emplace(f.source, f.symbol);
    size_t remaining = 16 * 1024 * 1024;
    for (const auto& span : index.spans) {
        if (span.text.size() > remaining || graph.facts.size() == fact_limit) {
            graph.gaps.insert("mention_limit");
            break;
        }
        remaining -= span.text.size();
        if (!graph.files.contains(span.path)) continue;
        words(span.text, [&](string_view word) {
            if (symbols.contains(string(word)) && covered.emplace(&span, string(word)).second)
                graph.add(&span, "mentions", word, "textual");
        });
        for (const auto& path : seeds) {
            if (span.path != path && span.text.find(path) != string::npos) {
                graph.add(&span, "mentions_path", {}, "textual", graph.line(path));
                break;
            }
        }
    }
}
}

json::object reverse_impact(const Inventory& inv, const Index& index, const std::vector<string>& changed,
                            const Bindings& bindings, Database* cache, int max_hops);

json::object structure(const Inventory& inv, const Index& index, string_view view, const string& task,
                       const std::vector<string>& anchors, Lines& selected, const Bindings& bindings, Database* cache,
                       const string& to, int impact_hops, bool task_map) {
    Graph graph;
    auto coverage = collect(graph, inv, index, cache);
    link_calls(graph, bindings, index, inv);
    if (view == "path" || view == "explain") {
        Report report(graph,bindings,selected);
        auto result = trace(report,task,to);
        return report.finish(std::move(coverage),to.empty() ? 1 : 6,{{"view",view},{"result",result}});
    }
    bool overview = view == "repo_map", history = view == "symbol_history";
    std::set<string> seeds, terms, symbols;
    words(task, [&](string_view word) { terms.insert(lower(string(word))); });
    for (const auto& path : anchors) {
        if (seeds.size() == 16) { graph.gaps.insert("anchor_limit"); break; }
        if (graph.line(path)) seeds.insert(path);
        else graph.gaps.insert("anchor_unavailable");
    }
    if (anchors.empty() && !overview) {
        for (auto* s : selected) {
            seeds.insert(s->path);
            if (seeds.size() == 4) break;
        }
    }
    json::array impact;
    if (view == "impact_slice" && impact_hops > 1) {
        std::vector<string> changed(seeds.begin(), seeds.end());
        auto walked = reverse_impact(inv, index, changed, bindings, cache, impact_hops);
        impact = walked.at("impact").as_array();
        for (const auto& item : impact) {
            auto path = string(item.as_object().at("path").as_string());
            if (graph.line(path)) seeds.insert(path);
        }
        for (const auto& gap : walked.at("gaps").as_array())
            graph.gaps.insert(string(gap.as_string()));
    }
    if (overview && task_map) {
        std::set<string> relevant;
        for (const auto& [path, lines] : graph.files) {
            if (terms.contains(lower(path)) || terms.contains(lower(fs::path(path).filename().string())) ||
                terms.contains(lower(fs::path(path).stem().string())))
                relevant.insert(path);
            for (auto* line : lines)
                for (const auto& term : terms)
                    if (lower(line->text).find(term) != string::npos) relevant.insert(path);
        }
        for (const auto& fact : graph.facts) {
            if (!fact.symbol.empty() && terms.contains(lower(fact.symbol))) {
                relevant.insert(fact.source->path);
                if (fact.target) relevant.insert(fact.target->path);
            }
        }
        if (relevant.empty()) graph.gaps.insert("task_map_empty");
        seeds = std::move(relevant);
    }
    std::map<string, const Span*> representative;
    for (const auto& f : graph.facts) {
        if (f.kind == "defines" || f.kind == "declares" || f.kind == "build_target" ||
            f.kind == "test" || f.kind == "script") {
            representative.try_emplace(f.source->path, f.source);
            if (seeds.contains(f.source->path) || terms.contains(lower(f.symbol))) {
                if (symbols.size() < 128) symbols.insert(f.symbol);
                else graph.gaps.insert("symbol_limit");
            }
        }
    }
    if (!overview && (!seeds.empty() || !symbols.empty())) {
        words(task, [&](string_view word) { if (symbols.size() < 128) symbols.emplace(word); });
        mentions(graph, index, seeds, symbols);
    }

    std::map<string, int> file_rank;
    for (size_t i = 0; i < index.lexical.size(); ++i)
        file_rank.emplace(index.lexical[i], static_cast<int>(i));
    auto rank_of = [&](const string& path) {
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
        bool named = !f.symbol.empty() && terms.contains(lower(f.symbol));
        bool declaration = f.kind == "defines" || f.kind == "declares";
        if (history && !named && !source) continue;
        if (overview && task_map && !seeds.contains(f.source->path) &&
            !(f.target && seeds.contains(f.target->path))) continue;
        if (!overview && !source && !target && !named && !symbols.contains(f.symbol)) continue;
        int priority = f.basis == "textual" ? 5 : named && declaration ? 0 :
                       target || f.basis == "resolved" ? 1 : declaration && source ? 2 : 3;
        ranked.push_back({priority, relevance(f), &f});
    }
    std::sort(ranked.begin(), ranked.end(), [](auto a, auto b) {
        if (a.priority != b.priority) return a.priority < b.priority;
        if (a.relevance != b.relevance) return a.relevance < b.relevance;
        if (a.fact->source->path != b.fact->source->path) return a.fact->source->path < b.fact->source->path;
        if (a.fact->source->line != b.fact->source->line) return a.fact->source->line < b.fact->source->line;
        if (a.fact->kind != b.fact->kind) return a.fact->kind < b.fact->kind;
        if (a.fact->symbol != b.fact->symbol) return a.fact->symbol < b.fact->symbol;
        auto at = a.fact->target ? a.fact->target->path : string{};
        auto bt = b.fact->target ? b.fact->target->path : string{};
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
    auto first = [&](const string& path) {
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
        auto size = json::serialize(metadata).size();
        if (relationships.size() >= 16 || bytes + size > 2100) {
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
    std::set<string> seeds(changed.begin(), changed.end());
    std::map<string, std::vector<const Fact*>> definitions;
    std::map<const Span*, const Fact*> defined;
    for (const auto& fact : graph.facts) {
        if (fact.kind != "defines" || !fact.source) continue;
        definitions[fact.symbol].push_back(&fact);
        defined[fact.source] = &fact;
    }
    json::array impact;
    std::set<std::pair<string, int>> seen;
    auto emit = [&](json::object item) {
        if (impact.size() >= 64) {
            graph.gaps.insert("relationship_limit");
            return false;
        }
        impact.emplace_back(std::move(item));
        return true;
    };
    using Node = std::pair<const Span*, string>;
    std::deque<std::pair<Node, int>> queue;
    std::set<Node> visited;
    for (const auto& fact : graph.facts) {
        if (fact.kind != "defines" || !fact.source || !seeds.contains(fact.source->path)) continue;
        if (!seen.emplace(fact.source->path + ":" + std::to_string(fact.source->line), 0).second) continue;
        emit({{"kind", "definition"}, {"symbol", fact.symbol}, {"path", fact.source->path},
              {"line", fact.source->line}, {"hop", 0}, {"basis", "changed_definition"},
              {"status", "changed"}});
        Node node{fact.source, fact.symbol};
        if (visited.insert(node).second) queue.emplace_back(node, 0);
        for (auto* other : definitions[fact.symbol]) {
            if (other->source == fact.source) continue;
            emit({{"kind", "definition"}, {"symbol", other->symbol}, {"path", other->source->path},
                  {"line", other->source->line}, {"hop", 0}, {"basis", "syntactic"},
                  {"status", definitions[fact.symbol].size() > 1 ? "ambiguous" : "lookalike"}});
        }
    }
    while (!queue.empty()) {
        auto [current, depth] = queue.front();
        queue.pop_front();
        if (depth == max_hops) {
            graph.gaps.insert("hop_limit");
            continue;
        }
        for (const auto& fact : graph.facts) {
            if (fact.kind != "call" && fact.kind != "possible_call") continue;
            bool matched = fact.target == current.first;
            if (!matched && !fact.target && fact.symbol == current.second) matched = true;
            if (!matched || !fact.owner) continue;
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
    json::array gaps;
    for (const auto& gap : graph.gaps) gaps.emplace_back(gap);
    return {{"max_hops", max_hops}, {"impact", std::move(impact)}, {"gaps", std::move(gaps)}};
}

json::object architecture_report(const Inventory& inv, const Index& index, const Bindings& bindings,
                                 Database* cache, const json::array& drift) {
    Graph graph;
    collect(graph, inv, index, cache);
    link_calls(graph, bindings, index, inv);
    auto prefix = [](const string& path) {
        auto slash = path.find('/');
        return slash == string::npos ? string(".") : path.substr(0, slash);
    };
    std::map<string, string> parent;
    for (const auto& [path, _] : inv.files) parent[path] = path;
    auto find = [&](string path) {
        while (parent[path] != path) path = parent[path] = parent[parent[path]];
        return path;
    };
    auto unite = [&](string a, string b) {
        a = find(std::move(a));
        b = find(std::move(b));
        if (a != b) parent[b] = a;
    };
    for (const auto& fact : graph.facts) {
        if (!fact.source || !fact.target) continue;
        if (fact.kind == "call" || fact.kind == "possible_call" || fact.kind == "imports")
            unite(fact.source->path, fact.target->path);
    }
    std::map<string, json::array> groups;
    std::map<string, std::set<string>> symbols;
    std::map<string, string> labels;
    for (const auto& [path, _] : inv.files) {
        auto root = find(path);
        if (!labels.contains(root)) {
            std::map<string, int> votes;
            size_t members = 0;
            for (const auto& [file, __] : inv.files)
                if (find(file) == root) { ++votes[prefix(file)]; ++members; }
            string best = prefix(path);
            int count = 0;
            for (const auto& [name, n] : votes)
                if (n > count || (n == count && name < best)) { best = name; count = n; }
            labels[root] = members > 1 && votes.size() > 1 ? "community:" + best : best;
        }
        groups[labels[root]].emplace_back(path);
    }
    for (const auto& fact : graph.facts)
        if ((fact.kind == "defines" || fact.kind == "declares") && fact.source)
            symbols[labels[find(fact.source->path)]].insert(fact.symbol);
    json::array subsystems;
    for (auto& [name, files] : groups) {
        json::array names;
        for (const auto& symbol : symbols[name]) names.emplace_back(symbol);
        subsystems.emplace_back(json::object{{"name", name}, {"files", std::move(files)},
                                             {"symbols", std::move(names)}});
    }
    json::array documentation;
    json::array constraints;
    for (const auto& [path, text] : inv.files) {
        auto ext = fs::path(path).extension().string();
        if (ext != ".md" && ext != ".txt" && fs::path(path).filename() != "README") continue;
        for (const auto& [other, _] : inv.files) {
            if (other != path && text.find(other) != string::npos) {
                documentation.emplace_back(json::object{{"path", path}, {"target", other},
                                                        {"basis", "textual"}});
                constraints.emplace_back(json::object{{"kind", "documented_reference"}, {"path", path},
                                                      {"target", other}, {"basis", "textual"}});
            }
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
            if (mentioned.find('.') != string::npos && !inv.files.contains(mentioned) && mentioned != path)
                documentation.emplace_back(json::object{{"path", path}, {"target", mentioned},
                                                        {"basis", "textual"}, {"status", "missing"}});
            pos = end;
        }
    }
    for (const auto& [name, files] : groups)
        constraints.emplace_back(json::object{{"kind", "subsystem_membership"}, {"subsystem", name},
                                              {"basis", "path_prefix"}});
    for (const auto& fact : graph.facts) {
        if (!fact.target || (fact.kind != "call" && fact.kind != "possible_call" && fact.kind != "imports"))
            continue;
        auto from = labels[find(fact.source->path)], to = labels[find(fact.target->path)];
        if (from == to) continue;
        json::object item{{"kind", "cross_subsystem"}, {"from", from}, {"to", to},
                          {"path", fact.source->path}, {"target", fact.target->path},
                          {"basis", fact.basis}};
        if (!fact.status.empty()) item["status"] = fact.status;
        constraints.emplace_back(std::move(item));
    }
    json::array violations;
    std::set<std::pair<string, string>> documented;
    for (const auto& item : documentation) {
        auto path = string(item.as_object().at("path").as_string());
        auto target = string(item.as_object().at("target").as_string());
        documented.emplace(path, target);
        if (!inv.files.contains(target))
            violations.emplace_back(json::object{{"kind", "missing_documented_target"},
                                                 {"path", path}, {"target", target}});
    }
    for (const auto& item : constraints) {
        if (string(item.as_object().at("kind").as_string()) != "cross_subsystem") continue;
        auto path = string(item.as_object().at("path").as_string());
        auto target = string(item.as_object().at("target").as_string());
        bool mentioned = false;
        for (const auto& [doc, other] : documented)
            if (other == path || other == target) mentioned = true;
        if (!mentioned)
            violations.emplace_back(json::object{{"kind", "undocumented_cross_subsystem"},
                                                 {"path", path}, {"target", target}});
    }
    json::array gaps;
    for (const auto& gap : graph.gaps) gaps.emplace_back(gap);
    return {{"version", 1}, {"subsystems", std::move(subsystems)},
            {"documentation", std::move(documentation)}, {"constraints", std::move(constraints)},
            {"violations", std::move(violations)}, {"drift", drift}, {"gaps", std::move(gaps)}};
}

void trim_architecture(json::object& report, size_t limit) {
    auto size = [&] { return json::serialize(report).size(); };
    auto shrink = [&](const char* key) {
        auto& items = report.at(key).as_array();
        size_t omitted = report.contains(string(key) + "_omitted")
            ? static_cast<size_t>(report.at(string(key) + "_omitted").as_int64()) : 0;
        while (items.size() > 1 && size() > limit) {
            items.pop_back();
            ++omitted;
        }
        if (omitted) report[string(key) + "_omitted"] = omitted;
    };
    if (size() <= limit) return;
    for (auto& item : report.at("subsystems").as_array()) {
        auto& obj = item.as_object();
        auto& names = obj.at("symbols").as_array();
        size_t omitted = 0;
        while (names.size() > 4 && size() > limit) {
            names.pop_back();
            ++omitted;
        }
        if (omitted) obj["symbols_omitted"] = omitted;
        auto& files = obj.at("files").as_array();
        omitted = 0;
        while (files.size() > 4 && size() > limit) {
            files.pop_back();
            ++omitted;
        }
        if (omitted) obj["files_omitted"] = omitted;
        if (size() <= limit) return;
    }
    shrink("documentation");
    shrink("constraints");
    shrink("violations");
    shrink("subsystems");
}
}
