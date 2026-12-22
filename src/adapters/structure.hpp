#pragma once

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
                       const Bindings& bindings, Database* cache = nullptr, const string& to = {});
Bindings load_bindings(Database&,const Inventory&,const string& project);
}
