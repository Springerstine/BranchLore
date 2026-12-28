#pragma once

#include "adapters/outline.hpp"
#include "core/project.hpp"

namespace lore {
json::object structure(const Inventory&, const Index&, string_view view, const string& task,
                       const std::vector<string>& anchors, std::vector<const Span*>& selected);

// Only an operator-approved producer may supply bindings, never checkout contents.
struct Bindings {
    string project, snapshot, producer;
    struct Call {
        string path, symbol, target;
        int line, target_line;
    };
    std::vector<Call> calls;
};
json::object structure(const Inventory&, const Index&, string_view view, const string& task,
                       const std::vector<string>& anchors, std::vector<const Span*>& selected,
                       const Bindings& bindings, Database* cache = nullptr, const string& to = {},
                       int impact_hops = 1, bool task_map = false);
json::object reverse_impact(const Inventory&, const Index&, const std::vector<string>& changed,
                            const Bindings& bindings, Database* cache = nullptr, int max_hops = 6);
// Architecture report contract: adapters/arch_report.hpp. Signatures stay here so
// existing callers keep one include.
void trim_architecture(json::object&, size_t limit);
json::object architecture_report(const Inventory&, const Index&, const Bindings& bindings,
                                 Database* cache, const json::array& drift);
// The calls that a parser finds in each of these files, from the stored parses where there are any. Empty for a file
// that this build cannot parse in full.
std::vector<std::optional<std::vector<Call>>> syntax_calls(Database&, const Inventory&, const std::vector<string_view>& paths);
Bindings load_bindings(Database&,const Inventory&,const string& project);
}
