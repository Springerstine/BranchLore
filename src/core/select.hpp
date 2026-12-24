#pragma once
#include "core/project.hpp"

namespace lore {
struct Request {
    int64_t budget = 0;
    int around = 0;
    string task, match, focus, prefix, to;
    string view = "find_code";
    std::vector<string> terms, handles, anchors;
    bool explore = false;
};

// Ranks the lines that answer the request, best first. Lines come from index.spans when it is
// loaded, and otherwise straight from the inventory.
std::vector<const Span*> select(Index&, const Request&, const Inventory&, const std::vector<float>& query,
                                json::array& errors, const string& retrieval);
}
