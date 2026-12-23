#pragma once

#include "core/project.hpp"
#include <git2.h>

namespace lore {
class GitScope {
    std::unique_ptr<git_repository, decltype(&git_repository_free)> repo{nullptr, git_repository_free};
public:
    string identity, lineage, head, staged_digest;
    FileStat index_stat;
    bool have_index = false;
    explicit GitScope(const fs::path& root, const StatCache* cache = nullptr);
    bool ignored(const string& path) const;
};
json::object git_history(const fs::path&, const Inventory&, const std::vector<const Span*>&);
}
