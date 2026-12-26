#pragma once
#include "core/project.hpp"

namespace lore {
// What differs between the current files and the commit where a branch started.
struct Branch {
    string ref, commit, base;   // The full name of the ref, its commit, and the common ancestor with HEAD.
    // Indexed files that differ from the base, with the age of their last change: 0 for one that is not committed,
    // or n when the nth commit back from HEAD made it. -1 when it is older than what was read.
    std::map<string, int, std::less<>> files;
    // The place of a file in a ranking, less for one that changed, and least for the latest changes.
    double weigh(string_view path, size_t rank) const;
};
// Throws an error that names the problem if there is no Git repository, no such ref or not enough history.
Branch branch_changes(const fs::path& root, const Inventory&, const string& ref);
}
