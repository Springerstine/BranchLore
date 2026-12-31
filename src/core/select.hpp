#pragma once
#include "adapters/branch.hpp"
#include "core/project.hpp"

namespace lore {
struct Request {
    int64_t budget = 0;
    int around = 0;
    string task, match, focus, prefix, to;
    string view = "find_code";
    std::vector<string> terms, handles, anchors;
    bool explore = false;
    string since;               // A Git ref, or empty.
    bool records = true;        // Whether to add design documents that name what was found.
    bool only_changed = false;  // Leave out files that did not change since then.
    bool compact = false;       // Compact search. Entry-word queries then cap cited files.
    bool search_page = false;   // Keep capped rows after the first page so more can return them.
    string more;                // Search continuation handle, or empty.
};

// What a packet can still hold: its free bytes, and what citing a line costs besides its path and text.
struct Room { size_t bytes, row; };

// Ranks the lines that answer the request, best first. Lines come from index.spans when it is
// loaded, and otherwise straight from the inventory.
std::vector<const Span*> select(Index&, const Request&, const Inventory&, const std::vector<float>& query,
                               json::array& errors, const string& retrieval, Room room,
                               const Branch* branch = nullptr, size_t* capped = nullptr);
}
