#pragma once

#include "core/project.hpp"
#include <git2.h>

namespace lore {
class GitScope {
    // A path is ignored if one of them says so.
    std::vector<std::unique_ptr<git_repository, decltype(&git_repository_free)>> matchers;
    bool matches(const string& path) const;
public:
    string identity, lineage, head;
    explicit GitScope(const fs::path& root);
    bool ignored(const string& path) const;
};
// The objects of a repository, without its config, its hooks, or the objects of any other repository.
class ObjectStore {
    std::unique_ptr<git_odb, decltype(&git_odb_free)> objects{nullptr, git_odb_free};
    std::unique_ptr<git_repository, decltype(&git_repository_free)> repo{nullptr, git_repository_free};
public:
    // Throws history_unavailable for a folder that leads elsewhere.
    explicit ObjectStore(const fs::path& root);
    git_odb* odb() const { return objects.get(); }
    git_repository* repository() const { return repo.get(); }
};
json::object git_history(const fs::path&, const Inventory&, const std::vector<const Span*>&);
}
