// Direct checks of architecture_report and trim_architecture against the frozen Wave 0 shape.
#include "adapters/arch_report.hpp"
#include "core/project.hpp"

#include <array>
#include <iostream>
#include <set>
#include <string>

using namespace lore;

namespace {
int failed = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::cerr << "FAILED: " << what << '\n';
        ++failed;
    } else {
        std::cout << "ok: " << what << '\n';
    }
}

size_t digits(size_t n) {
    size_t d = 1;
    while (n >= 10) {
        n /= 10;
        ++d;
    }
    return d;
}
}

namespace lore {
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
}

namespace {
void index_inventory(Inventory& inv, Index& index) {
    for (const auto& [path, text] : inv.files) {
        each_line(text, [&](int number, string_view line) {
            index.spans.push_back(Span{path, line, {}, number, {}, &text});
        });
    }
}

bool has_kind(const json::array& items, string_view kind) {
    for (const auto& item : items)
        if (item.as_object().contains("kind") && item.as_object().at("kind").as_string() == kind) return true;
    return false;
}
}

int main() {
    Inventory inv;
    inv.snapshot = "test";
    inv.files["pipeline/read_store.cpp"] = "void read_store() {\n  int value = 1;\n}\n";
    inv.files["docs/pipeline.md"] = "pipeline/read_store.cpp stores the reviewed pipeline value.\n";
    inv.files["cluster/a.cpp"] = "void cluster_a() {\n  cluster_b();\n}\n";
    inv.files["other/b.cpp"] = "void cluster_b() {}\n";
    inv.files["docs/missing.md"] = "See missing/gone.cpp for the removed helper.\n";
    Index index;
    index.project = "test";
    index_inventory(inv, index);

    json::array drift;
    drift.emplace_back(json::object{{"path", "pipeline/read_store.cpp"}, {"kind", "file_changed"}});
    auto report = architecture_report(inv, index, {}, nullptr, drift);

    check(report.at("version").as_int64() == 1, "architecture_report version is 1");
    for (auto key : {"subsystems", "documentation", "constraints", "violations", "drift", "gaps"})
        check(report.contains(key), key);
    check(!report.at("subsystems").as_array().empty(), "subsystems are present");
    for (const auto& item : report.at("subsystems").as_array()) {
        const auto& subsystem = item.as_object();
        check(subsystem.contains("name") && subsystem.contains("files") && subsystem.contains("symbols"),
              "subsystem has name, files and symbols");
    }
    bool documented = false;
    for (const auto& item : report.at("documentation").as_array()) {
        const auto& doc = item.as_object();
        check(doc.contains("path") && doc.contains("target") && doc.contains("basis"),
              "documentation has path, target and basis");
        if (doc.at("path").as_string() == "docs/pipeline.md" &&
            doc.at("target").as_string() == "pipeline/read_store.cpp")
            documented = true;
    }
    check(documented, "documentation records the textual path mention");
    check(has_kind(report.at("constraints").as_array(), "documented_reference"), "documented_reference");
    check(has_kind(report.at("constraints").as_array(), "subsystem_membership"), "subsystem_membership");
    check(has_kind(report.at("constraints").as_array(), "cross_subsystem"), "cross_subsystem");
    std::set<std::string> subsystem_names;
    for (const auto& item : report.at("subsystems").as_array())
        subsystem_names.insert(std::string(item.as_object().at("name").as_string()));
    bool endpoints_exist = true;
    for (const auto& item : report.at("constraints").as_array()) {
        const auto& constraint = item.as_object();
        if (!constraint.contains("kind") || constraint.at("kind").as_string() != "cross_subsystem") continue;
        endpoints_exist = endpoints_exist && subsystem_names.contains(std::string(constraint.at("from").as_string())) &&
                          subsystem_names.contains(std::string(constraint.at("to").as_string()));
    }
    check(endpoints_exist, "cross_subsystem endpoints name subsystems in the report");
    check(has_kind(report.at("violations").as_array(), "missing_documented_target"), "missing_documented_target");
    check(has_kind(report.at("violations").as_array(), "undocumented_cross_subsystem"),
          "undocumented_cross_subsystem");
    check(report.at("drift").as_array().size() == 1 &&
              report.at("drift").as_array()[0].as_object().at("kind").as_string() == "file_changed",
          "drift keeps the supplied path and kind");

    json::object bulky = report;
    auto& docs = bulky.at("documentation").as_array();
    auto& constraints = bulky.at("constraints").as_array();
    auto& violations = bulky.at("violations").as_array();
    while (docs.size() < 8)
        docs.emplace_back(json::object{{"path", "docs/pipeline.md"}, {"target", "pipeline/read_store.cpp"},
                                       {"basis", "textual"}, {"n", static_cast<int>(docs.size())}});
    while (constraints.size() < 8)
        constraints.emplace_back(json::object{{"kind", "documented_reference"}, {"n", static_cast<int>(constraints.size())}});
    while (violations.size() < 6)
        violations.emplace_back(json::object{{"kind", "missing_documented_target"}, {"n", static_cast<int>(violations.size())}});
    const json::array docs_before = docs;
    const json::array constraints_before = constraints;
    const json::array violations_before = violations;
    const size_t before = json_size(bulky);
    trim_architecture(bulky, 64);
    check(json_size(bulky) <= before, "trim_architecture does not grow the object");
    check(bulky.contains("documentation_omitted") || bulky.contains("constraints_omitted") ||
              bulky.contains("violations_omitted") || bulky.contains("subsystems_omitted") ||
              json_size(bulky) <= 64,
          "trim_architecture records omitted counts or already fits");
    auto prefix_of = [](const json::array& kept, const json::array& full) {
        if (kept.size() > full.size()) return false;
        for (size_t i = 0; i < kept.size(); ++i)
            if (kept[i] != full[i]) return false;
        return true;
    };
    check(prefix_of(bulky.at("documentation").as_array(), docs_before), "documentation is trimmed from the end");
    check(prefix_of(bulky.at("constraints").as_array(), constraints_before), "constraints are trimmed from the end");
    const auto& kept_violations = bulky.at("violations").as_array();
    bool counted = !kept_violations.empty();
    size_t counted_total = 0;
    for (const auto& item : kept_violations) {
        if (!item.is_object() || !item.as_object().contains("count") || item.as_object().contains("path")) {
            counted = false;
            break;
        }
        counted_total += item.as_object().at("count").to_number<size_t>();
    }
    if (counted) {
        check(counted_total == violations_before.size(), "counted violations keep the original total");
        check(bulky.contains("violations_omitted") &&
                  bulky.at("violations_omitted").to_number<size_t>() == violations_before.size(),
              "violations_omitted matches the counted total");
    } else {
        check(prefix_of(kept_violations, violations_before), "violations are trimmed from the end");
        if (bulky.contains("violations_omitted"))
            check(bulky.at("violations_omitted").to_number<size_t>() ==
                      violations_before.size() - kept_violations.size(),
                  "violations_omitted matches the dropped tail");
    }
    if (bulky.contains("documentation_omitted"))
        check(bulky.at("documentation_omitted").to_number<size_t>() ==
                  docs_before.size() - bulky.at("documentation").as_array().size(),
              "documentation_omitted matches the dropped tail");
    if (bulky.contains("constraints_omitted"))
        check(bulky.at("constraints_omitted").to_number<size_t>() ==
                  constraints_before.size() - bulky.at("constraints").as_array().size(),
              "constraints_omitted matches the dropped tail");

    json::object fits = report;
    const auto copy = fits;
    trim_architecture(fits, json_size(fits) + 8);
    check(fits == copy, "trim_architecture leaves a report that already fits");
    return failed ? 1 : 0;
}
