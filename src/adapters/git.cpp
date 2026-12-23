#include "adapters/git.hpp"

#include <git2/index.h>
#include <git2/sys/repository.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <memory>
#include <set>
#include <sstream>
#include <string>

namespace lore {
namespace {
struct Library {
    Library() {
        if (git_libgit2_init() < 0) throw Error("git_unavailable");
    }
    ~Library() { git_libgit2_shutdown(); }
};

struct Fd {
    int fd;
    explicit Fd(int fd) : fd(fd) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { if (fd >= 0) close(fd); }
};

struct TempIndex {
    string dir, path;
    TempIndex() {
        char shm[] = "/dev/shm/branchlore-index-XXXXXX";
        char tmp[] = "/tmp/branchlore-index-XXXXXX";
        char* made = mkdtemp(shm);
        if (!made) made = mkdtemp(tmp);
        if (!made) throw Error("invalid_git_index");
        dir = made;
        path = dir + "/index";
    }
    TempIndex(const TempIndex&) = delete;
    TempIndex& operator=(const TempIndex&) = delete;
    ~TempIndex() {
        if (!path.empty()) unlink(path.c_str());
        if (!dir.empty()) rmdir(dir.c_str());
    }
};

string read_verified(int fd, size_t size) {
    string data(size, '\0');
    size_t offset = 0;
    int retries = 0;
    while (offset < size) {
        auto n = read(fd, data.data() + offset, size - offset);
        if (n < 0 && errno == EINTR) {
            if (++retries > 64) throw Error("invalid_git_index");
            continue;
        }
        if (n <= 0) throw Error("invalid_git_index");
        offset += static_cast<size_t>(n);
        retries = 0;
    }
    return data;
}

void write_private(const string& path, const string& data) {
    Fd out(open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (out.fd < 0) throw Error("invalid_git_index");
    size_t offset = 0;
    int retries = 0;
    while (offset < data.size()) {
        auto n = write(out.fd, data.data() + offset, data.size() - offset);
        if (n < 0 && errno == EINTR) {
            if (++retries > 64) throw Error("invalid_git_index");
            continue;
        }
        if (n <= 0) throw Error("invalid_git_index");
        offset += static_cast<size_t>(n);
        retries = 0;
    }
}

bool same_stat(const FileStat& a, const struct stat& st) {
    return a.dev == static_cast<uint64_t>(st.st_dev) && a.ino == static_cast<uint64_t>(st.st_ino) &&
           a.size == static_cast<uint64_t>(st.st_size) && a.mtime_sec == st.st_mtim.tv_sec &&
           a.mtime_nsec == st.st_mtim.tv_nsec && a.ctime_sec == st.st_ctim.tv_sec &&
           a.ctime_nsec == st.st_ctim.tv_nsec;
}

bool older_than(const struct stat& st, int64_t sec, int64_t nsec) {
    return st.st_mtim.tv_sec < sec || (st.st_mtim.tv_sec == sec && st.st_mtim.tv_nsec < nsec);
}

string git_identity(const fs::path& root, string& lineage, string& revision, const StatCache* cache,
                    FileStat* index_stat, bool* have_index, string* staged_digest) {
    auto type = fs::symlink_status(root / ".git").type();
    if (type == fs::file_type::not_found) return {};
    if (type != fs::file_type::directory) throw Error("unsupported_git_layout");
    auto head = read_local(root, ".git/HEAD", 4096);
    if (!head || head->empty()) throw Error("invalid_git_head");
    string oid = *head;
    if (head->starts_with("ref: ")) {
        auto ref = head->substr(5);
        if (ref.ends_with('\n')) ref.pop_back();
        if (!ref.starts_with("refs/heads/") || ref.find('\0') != string::npos)
            throw Error("invalid_git_head");
        auto loose = read_local(root, fs::path(".git") / ref, 4096);
        oid = loose.value_or("");
        if (!loose) {
            auto packed = read_local(root, ".git/packed-refs", 16 << 20);
            std::istringstream lines(packed.value_or(""));
            string line;
            while (std::getline(lines, line)) {
                if (line.ends_with(" " + ref)) oid = line.substr(0, line.find(' '));
            }
        }
    }
    if (oid.ends_with('\n')) oid.pop_back();
    if ((!oid.empty() && oid.size() != 40 && oid.size() != 64) ||
        oid.find_first_not_of("0123456789abcdef") != string::npos) throw Error("invalid_git_head");
    revision = oid;
    lineage = digest(*head + ":" + oid);
    // Hash staged paths, modes and blob ids. Raw index bytes also store stat
    // cache fields, so `git status` can rewrite the file without any tracked
    // content change and previously made a long index run fail snapshot_changed.
    string staged = "index-v3:";
    // Open .git/index with O_NOFOLLOW and validate the fd. Bytes are then
    // copied from that fd into a private file so libgit2 never reopens the
    // original path and a symlink swap cannot redirect the read.
    Fd root_fd(open(root.c_str(), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY));
    if (root_fd.fd < 0) throw Error("invalid_git_index");
    Fd git_fd(openat(root_fd.fd, ".git", O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY));
    if (git_fd.fd < 0) throw Error("invalid_git_index");
    Fd index_fd(openat(git_fd.fd, "index", O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    if (index_fd.fd < 0) {
        if (errno != ENOENT) throw Error("invalid_git_index");
    } else {
        struct stat st{};
        if (fstat(index_fd.fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size < 0 ||
            static_cast<unsigned long long>(st.st_size) > (64ull << 20))
            throw Error("invalid_git_index");
        if (index_stat) {
            index_stat->dev = static_cast<uint64_t>(st.st_dev);
            index_stat->ino = static_cast<uint64_t>(st.st_ino);
            index_stat->size = static_cast<uint64_t>(st.st_size);
            index_stat->mtime_sec = st.st_mtim.tv_sec;
            index_stat->mtime_nsec = st.st_mtim.tv_nsec;
            index_stat->ctime_sec = st.st_ctim.tv_sec;
            index_stat->ctime_nsec = st.st_ctim.tv_nsec;
        }
        if (have_index) *have_index = true;
        if (cache && cache->have_index && cache->indexed_at_sec && same_stat(cache->index, st) &&
            older_than(st, cache->indexed_at_sec, cache->indexed_at_nsec) && !cache->staged_digest.empty()) {
            // HEAD is still read above. Reuse the staged digest only when the index
            // stat matches and the index mtime is strictly older than the cache time.
            lineage = digest(*head + ":" + revision);
            if (staged_digest) *staged_digest = cache->staged_digest;
            return digest(lineage + ":" + cache->staged_digest);
        }
        auto bytes = read_verified(index_fd.fd, static_cast<size_t>(st.st_size));
        TempIndex copy;
        write_private(copy.path, bytes);
        git_index* raw = nullptr;
        if (git_index_open(&raw, copy.path.c_str()) != 0) throw Error("invalid_git_index");
        std::unique_ptr<git_index, decltype(&git_index_free)> index(raw, git_index_free);
        for (size_t i = 0, n = git_index_entrycount(index.get()); i < n; ++i) {
            const auto* entry = git_index_get_byindex(index.get(), i);
            if (!entry || !entry->path) throw Error("invalid_git_index");
            string path = entry->path;
            staged += std::to_string(path.size());
            staged += ':';
            staged += path;
            staged += ':';
            staged += std::to_string(GIT_INDEX_ENTRY_STAGE(entry));
            staged += ':';
            staged += std::to_string(entry->mode);
            staged += ':';
            staged += git_oid_tostr_s(&entry->id);
            staged += ';';
        }
    }
    auto staged_hash = digest(staged);
    if (staged_digest) *staged_digest = staged_hash;
    return digest(lineage + ":" + staged_hash);
}
}

GitScope::GitScope(const fs::path& root, const StatCache* cache) {
    static Library library;
    identity = git_identity(root, lineage, head, cache, &index_stat, &have_index, &staged_digest);
    // Borrow Git's ignore matcher, not its discovery, target config or worktree redirects.
    git_repository* raw = nullptr;
    if (git_repository_new(&raw) < 0) throw Error("git_unavailable");
    repo.reset(raw);
    git_config* config = nullptr;
    if (git_config_new(&config) < 0) throw Error("git_unavailable");
    std::unique_ptr<git_config, decltype(&git_config_free)> empty(config, git_config_free);
    if (git_repository_set_config(raw, config) < 0 || git_repository_set_workdir(raw, root.c_str(), 0) < 0)
        throw Error("git_unavailable");
    if (!identity.empty()) {
        auto excludes = read_local(root, ".git/info/exclude", 1 << 20);
        if (excludes && (excludes->find('\0') != string::npos ||
                         git_ignore_add_rule(raw, excludes->c_str()) < 0))
            throw Error("invalid_ignore");
    }
}

bool GitScope::ignored(const string& path) const {
    int result = 0;
    if (git_ignore_path_is_ignored(&result, repo.get(), path.c_str()) < 0)
        throw Error("git_ignore_failed");
    return result != 0;
}

json::object git_history(const fs::path& root, const Inventory& inv, const std::vector<const Span*>& selected) {
    GitScope scope(root);
    auto directory = root / ".git/objects";
    json::object unknown{{"complete",false},{"reason","local_history_unavailable"}};
    if (scope.head.size() != 40 || fs::symlink_status(directory).type() != fs::file_type::directory)
        return unknown;
    // Do not follow alternates, Git config, or a redirected object database.
    size_t count = 0;
    for (const auto& entry : fs::recursive_directory_iterator(directory)) {
        if (++count > 100000 || entry.is_symlink() || entry.path().filename() == "alternates" ||
            (!entry.is_directory() && !entry.is_regular_file())) return unknown;
    }
    git_odb* raw = nullptr;
    if (git_odb_open(&raw,directory.c_str()) < 0) return unknown;
    std::unique_ptr<git_odb,decltype(&git_odb_free)> odb(raw,git_odb_free);
    git_repository* wrapped = nullptr;
    if (git_repository_wrap_odb(&wrapped,raw) < 0) return unknown;
    std::unique_ptr<git_repository,decltype(&git_repository_free)> repository(wrapped,git_repository_free);
    git_oid oid{};
    if (git_oid_fromstr(&oid,scope.head.c_str()) < 0) return unknown;
    std::set<string> paths;
    for (auto* s : selected) {
        if (paths.size() == 8) break;
        if (inv.files.contains(s->path)) paths.insert(s->path);
    }
    std::map<string,string> last;
    string previous;
    json::array revisions;
    bool complete = false;
    for (size_t depth = 0; depth < 32 && revisions.size() < 8; ++depth) {
        git_commit* commit = nullptr;
        if (git_commit_lookup(&commit,wrapped,&oid) < 0) return unknown;
        std::unique_ptr<git_commit,decltype(&git_commit_free)> held(commit,git_commit_free);
        git_tree* tree = nullptr;
        if (git_commit_tree(&tree,commit) < 0) return unknown;
        std::unique_ptr<git_tree,decltype(&git_tree_free)> held_tree(tree,git_tree_free);
        json::array changed;
        for (const auto& path : paths) {
            git_tree_entry* entry = nullptr;
            int rc = git_tree_entry_bypath(&entry,tree,path.c_str());
            if (rc != 0 && rc != GIT_ENOTFOUND) return unknown;
            std::unique_ptr<git_tree_entry,decltype(&git_tree_entry_free)> held_entry(entry,git_tree_entry_free);
            string value = entry ? git_oid_tostr_s(git_tree_entry_id(entry)) : "";
            if (!previous.empty() && last.at(path) != value) changed.emplace_back(path);
            last[path] = value;
        }
        if (!changed.empty()) revisions.emplace_back(json::object{{"commit",previous},{"paths",changed}});
        previous = git_oid_tostr_s(&oid);
        if (!git_commit_parentcount(commit)) {
            json::array created;
            for (const auto& [path,value] : last) if (!value.empty()) created.emplace_back(path);
            if (!created.empty()) revisions.emplace_back(json::object{{"commit",previous},{"paths",created}});
            complete = true;
            break;
        }
        oid = *git_commit_parent_id(commit,0);
    }
    return {{"kind","observed"},{"relation","first_parent_path_changes"},
            {"complete",complete},{"revisions",revisions}};
}
}
