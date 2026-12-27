#pragma once

#include "core/project.hpp"
#include <git2.h>

namespace lore {
using Repository = std::unique_ptr<git_repository, decltype(&git_repository_free)>;
using Settings = std::unique_ptr<git_config, decltype(&git_config_free)>;
class GitScope {
    // The rules of one file, for the paths below its folder. The last rule that matches a path decides.
    struct File {
        string folder;
        Repository excludes;    // Ignores a path only if that rule excludes it.
        Repository includes;    // Ignores a path unless that rule includes it again. Null if none does.
        bool safe;              // Whether View::all can be asked although it reads this file.
    };
    // A path is ignored if either way of reading the rules says so.
    struct View {
        Settings config;
        Repository all;             // Reads the files itself, but puts .git/info/exclude before .gitignore.
        std::vector<File> files;    // In the order of Git: the user's own file, .git/info/exclude, then .gitignore from the root down.
    };
    // A path is ignored if one of them says so.
    std::vector<View> views;
    fs::path root;
    string own;             // The rules of the user's own file.
    string stamp;           // The configuration and ignore file that chose those rules.
    bool hide_all = false;  // Set when configuration cannot be read safely or includes another file.
    bool have_git = false;
#ifdef _WIN32
    // Empty directory used as the work tree of per-file matchers. libgit2 otherwise
    // rejects a relative path longer than MAX_PATH when the matcher has no work tree.
    string rule_workdir;
#endif
public:
    string identity, lineage, head;
    explicit GitScope(const fs::path& root);
    ~GitScope();
    // Adds the .gitignore of a folder, written as "a/b/". The folders above it come first.
    void enter(const string& folder, const string& rules);
    // Whether Git ignores a path in the last folder that was entered, or below it.
    bool ignored(const string& path, bool directory) const;
    // Throws snapshot_changed if the user's ignore file or the settings that chose it are not the same as before.
    void check_unchanged() const;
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
