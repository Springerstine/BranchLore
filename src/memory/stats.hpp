#pragma once
#include "core/project.hpp"

#include <mutex>

// Counts how many bytes answers have, and how many the files that they quote. Only counts are stored, in a database
// file of its own, so that a problem with it cannot affect an answer.
namespace lore {
// The full size of the files that one answer quotes, each counted once, and of the first one alone.
struct Quoted { int64_t all = 0, first = 0; };

// Runs a query like run() and also measures what it quotes.
json::object run(const Project&, string_view op, const json::object& args, Quoted&);

// Whether an operation counts as a query, and not as work on the index or the decisions.
bool answers(string_view operation);

class Usage {
    fs::path file;
    bool mcp;
    std::mutex mutex;
    int64_t session = 0;
public:
    Usage(const Project&, bool mcp);
    // Adds one answer after it was sent. Never throws and never waits. `operation` must be a name from the contract.
    void add(string_view operation, size_t served, bool error, Quoted) noexcept;
};

json::object usage_report(const Project&);
void forget_usage(const Project&) noexcept;
Quoted measure(const Inventory&, const json::object& packet);
}
