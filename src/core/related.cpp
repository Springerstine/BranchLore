#include "core/related.hpp"
#include "adapters/outline.hpp"

#include <algorithm>

namespace lore {
using json::array;
using json::object;

namespace {
constexpr size_t most_related = 64;

string_view file_name(string_view path) {
    const auto slash = path.rfind('/');
    return path.substr(slash == string_view::npos ? 0 : slash + 1);
}

string_view stem_of(string_view path) {
    auto name = file_name(path);
    const auto dot = name.rfind('.');
    return dot == string_view::npos || !dot ? name : name.substr(0, dot);
}

bool component(string_view path, string_view part) {
    size_t at = 0;
    while (at < path.size()) {
        const auto slash = path.find('/', at);
        const auto piece = path.substr(at, slash == string_view::npos ? path.size() - at : slash - at);
        if (piece == part) return true;
        if (slash == string_view::npos) break;
        at = slash + 1;
    }
    return false;
}

string folded(string_view text) { return lower(string(text)); }

bool ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

bool has_ident(string_view text, string_view name) {
    if (name.empty() || text.size() < name.size()) return false;
    for (size_t i = 0; i + name.size() <= text.size(); ++i) {
        if (text.substr(i, name.size()) != name) continue;
        if (i && ident_char(text[i - 1])) continue;
        if (i + name.size() < text.size() && ident_char(text[i + name.size()])) continue;
        return true;
    }
    return false;
}

bool has_path(string_view text, string_view path) {
    if (path.empty() || text.size() < path.size()) return false;
    for (size_t i = 0; i + path.size() <= text.size(); ++i) {
        if (text.substr(i, path.size()) != path) continue;
        if (i && ident_char(text[i - 1])) continue;
        if (i + path.size() < text.size() && ident_char(text[i + path.size()])) continue;
        return true;
    }
    return false;
}

string_view trim_line(string_view line) {
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
    if (line.ends_with('\r')) line.remove_suffix(1);
    return line;
}

bool import_line(string_view line) {
    line = trim_line(line);
    for (string_view word : {"import ", "from ", "use ", "using ", "require", "#include", "#import", "export "})
        if (line.starts_with(word)) return true;
    return line.find("require(") != string_view::npos || line.find("import(") != string_view::npos;
}

bool names_module(string_view line, string_view path) {
    if (path.empty()) return false;
    const auto stem = stem_of(path);
    if (has_path(line, path)) return true;
    if (has_ident(line, stem)) return true;
    string dotted(path);
    for (char& c : dotted) if (c == '/') c = '.';
    if (dotted.size() > 3) {
        const auto cut = dotted.rfind('.');
        if (cut != string::npos) dotted.resize(cut);
        if (has_path(line, dotted) || has_ident(line, dotted)) return true;
    }
    return false;
}

void each_source_line(string_view text, auto visit) {
    for (int number = 1; !text.empty(); ++number) {
        auto end = text.find('\n');
        visit(number, text.substr(0, end));
        if (end == string_view::npos) break;
        text.remove_prefix(end + 1);
    }
}
}

bool test_path(string_view path) {
    const auto name = folded(file_name(path));
    if (name.starts_with("test_") || name.starts_with("test.")) return true;
    if (name.find("_test.") != string::npos || name.find("_spec.") != string::npos) return true;
    if (name.ends_with("test.py") || name.ends_with("test.go") || name.ends_with("test.rs")) return true;
    if (name.find("test.") != string::npos && (name.find("Test.") != string::npos || name.starts_with("test")))
        return true;
    const auto folded_name = name;
    if (folded_name.size() > 8 && (folded_name.find("test.") != string::npos || folded_name.find("spec.") != string::npos)) {
        if (folded_name.ends_with("test.java") || folded_name.ends_with("tests.java") ||
            folded_name.ends_with("test.cs") || folded_name.ends_with("spec.js") ||
            folded_name.ends_with("spec.ts") || folded_name.ends_with("test.js") ||
            folded_name.ends_with("test.ts") || folded_name.ends_with("test.kt"))
            return true;
    }
    return component(path, "tests") || component(path, "test") || component(path, "__tests__") ||
           component(path, "spec") || component(path, "specs");
}

array related_tests(const Inventory& inv, string_view path, string_view symbol, size_t& total) {
    array items;
    total = 0;
    const auto stem = path.empty() ? string_view{} : stem_of(path);
    const string named = folded(symbol);
    for (const auto& [other, text] : inv.files) {
        if ((!path.empty() && other == path) || !test_path(other)) continue;
        string why;
        const auto file = folded(file_name(other));
        if (!named.empty() && (file.find("test_" + named) != string::npos || file.find(named + "_test") != string::npos ||
                               file.find(named + "test") != string::npos || file.find("test" + named) != string::npos))
            why = "test_name";
        if (why.empty() && !path.empty()) {
            bool imported = false;
            each_source_line(text, [&](int, string_view line) {
                if (!imported && import_line(line) && names_module(line, path)) imported = true;
            });
            if (imported) why = "test_import";
        }
        if (why.empty() && ((!stem.empty() && has_ident(text, stem)) || (!symbol.empty() && has_ident(text, symbol))))
            why = "test_path";
        if (why.empty() && !stem.empty() && test_path(other) &&
            (component(other, stem) || file.find(folded(stem)) != string::npos))
            why = "test_path";
        if (why.empty()) continue;
        if (++total > most_related) continue;
        object row{{"path", other}, {"certainty", "inferred"}, {"why", why}};
        if (!symbol.empty()) {
            const auto outline = parsed_outline(other, text);
            for (const auto& item : outline.definitions) {
                const auto name = folded(item.name);
                if (name.find(named) != string::npos || name.starts_with("test")) {
                    row["symbol"] = string(item.name);
                    row["start_line"] = item.first;
                    row["end_line"] = item.last;
                    break;
                }
            }
        }
        items.push_back(std::move(row));
    }
    return items;
}

array related_importers(const Inventory& inv, string_view path, size_t& total) {
    array items;
    total = 0;
    if (path.empty()) return items;
    for (const auto& [other, text] : inv.files) {
        if (other == path) continue;
        int found = 0;
        bool exact = false;
        each_source_line(text, [&](int line, string_view raw) {
            if (found) return;
            if (!import_line(raw) || !names_module(raw, path)) return;
            found = line;
            exact = has_path(raw, path);
        });
        if (!found) continue;
        if (++total > most_related) continue;
        items.push_back(object{{"path", other}, {"line", found},
                               {"certainty", exact ? "certain" : "inferred"},
                               {"why", exact ? "import_path" : "import_name"}});
    }
    return items;
}

void attach_related(object& packet, const Inventory& inv, string_view path, string_view symbol,
                    const object& args, int64_t budget) {
    bool tests = false, importers = false;
    if (auto* parts = args.if_contains("include")) {
        for (const auto& part : parts->as_array()) {
            tests |= part.as_string() == "tests";
            importers |= part.as_string() == "importers";
        }
    }
    size_t test_total = 0;
    auto test_items = related_tests(inv, path, symbol, test_total);
    if (tests) {
        reserve(packet, "tests", test_total);
        fill(packet, "tests", std::move(test_items), test_total, budget);
    } else if (test_total) {
        array paths;
        for (const auto& item : test_items) paths.emplace_back(string(item.as_object().at("path").as_string()));
        reserve(packet, "tests", paths.size());
        fill(packet, "tests", std::move(paths), test_total, budget);
    }
    if (importers && !path.empty()) {
        size_t total = 0;
        auto items = related_importers(inv, path, total);
        reserve(packet, "importers", total);
        fill(packet, "importers", std::move(items), total, budget);
    }
}
}
