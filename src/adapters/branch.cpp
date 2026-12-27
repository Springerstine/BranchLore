#include "adapters/branch.hpp"
#include "adapters/git.hpp"

#include <git2/sys/repository.h>
#include <algorithm>
#include <array>
#include <functional>
#include <queue>
#include <set>
#include <sstream>
#include <utility>

// Reads only `.git/HEAD`, refs, `packed-refs` and `objects`. Runs no program, and reads no Git config, so nothing in a
// repository can name a command, a filter or a remote to fetch from.
namespace lore {
namespace {
constexpr size_t most_ref = 256;
constexpr size_t most_commits = 50000;      // Read to find the common ancestor.
constexpr size_t most_recent = 256;         // Read to find when each file changed.
constexpr size_t most_entries = 500000;     // Of all trees.
constexpr size_t commit_bytes = 1 << 20, tree_bytes = 16 << 20, most_bytes = 256 << 20;

using Commit = std::unique_ptr<git_commit, decltype(&git_commit_free)>;
using Tree = std::unique_ptr<git_tree, decltype(&git_tree_free)>;

struct Less {
    bool operator()(const git_oid& a, const git_oid& b) const { return git_oid_cmp(&a, &b) < 0; }
};

string name(const git_oid& oid) { return git_oid_tostr_s(&oid); }

struct Step { char kind; size_t count; };

// Splits `main~2^` into a name and its steps. Accepts what Git allows in the name of a ref, and nothing else.
std::vector<Step> split(string& ref) {
    std::vector<Step> steps;
    const auto stop = std::min(ref.find_first_of("~^"), ref.size());
    for (size_t i = stop; i < ref.size();) {
        Step step{ref[i++], 0};
        if (step.kind != '~' && step.kind != '^') throw Error("invalid_ref");
        const size_t digits = i;
        for (; i < ref.size() && ref[i] >= '0' && ref[i] <= '9'; ++i) step.count = step.count * 10 + static_cast<size_t>(ref[i] - '0');
        if (i - digits > 5 || steps.size() == 16) throw Error("invalid_ref");
        if (i == digits) step.count = 1;
        steps.push_back(step);
    }
    ref.resize(stop);
    if (ref == "@") ref = "HEAD";
    if (ref.empty() || ref.size() > most_ref || ref.front() == '-') throw Error("invalid_ref");
    std::istringstream parts(ref + "/");
    for (string part; std::getline(parts, part, '/');)
        if (part.empty() || part.front() == '.' || part.back() == '.' || part.ends_with(".lock") ||
            part.find("..") != string::npos || part.find("@{") != string::npos) throw Error("invalid_ref");
    for (char c : ref)
        if (static_cast<unsigned char>(c) <= ' ' || c == 0x7f || string_view(":?*[\\").find(c) != string_view::npos)
            throw Error("invalid_ref");
    return steps;
}

class History {
    const fs::path& root;
    ObjectStore store;
    size_t entries = 0;
    mutable size_t bytes = 0;
    std::optional<std::map<string, string, std::less<>>> packed;

    // A commit that is absent is the end of a shallow clone, or a damaged repository.
    [[noreturn]] void absent() const { throw Error(shallow ? "shallow_history" : "history_unavailable"); }

    bool sized(const git_oid& id, git_object_t kind, size_t most) const {
        size_t size = 0;
        git_object_t found = GIT_OBJECT_INVALID;
        if (git_odb_read_header(&size, &found, store.odb(), &id) < 0) return false;
        if (found != kind) throw Error("history_unavailable");
        if (size > most || (bytes += size) > most_bytes) throw Error("history_limit");
        return true;
    }

    std::optional<string> read(const string& path) const {
        try {
            return read_local(root, fs::path(".git") / path, 4096);
        } catch (const Error&) {
            return std::nullopt;    // A folder or a link where a ref would be.
        }
    }

    // Whether Git lists commits whose parents were not fetched. The list can be long, and only matters for not being empty.
    static bool is_shallow(const fs::path& root) {
        try {
            return !read_local(root, ".git/shallow", 4096).value_or("").empty();
        } catch (const Error& error) {
            return string_view(error.what()) == "file_limit";
        }
    }

    string packed_refs() const {
        try {
            return read_local(root, ".git/packed-refs", 16 << 20).value_or("");
        } catch (const Error& error) {
            // These say what to do about a file of the project, and this is not one.
            const string_view code = error.what();
            if (code == "snapshot_changed") throw;
            throw Error(code == "file_limit" ? "history_limit" : "history_unavailable");
        }
    }

    // The value of a ref in full, following symbolic ones.
    std::optional<string> value(string ref) {
        for (int depth = 0; depth < 5; ++depth) {
            auto text = read(ref);
            if (!text) {
                if (!packed) {
                    packed.emplace();
                    std::istringstream lines(packed_refs());
                    for (string line; std::getline(lines, line);)
                        if (line.size() > 41 && line[40] == ' ') packed->insert_or_assign(line.substr(41), line.substr(0, 40));
                }
                auto entry = packed->find(ref);
                return entry == packed->end() ? std::nullopt : std::optional(entry->second);
            }
            while (text->ends_with('\n') || text->ends_with('\r')) text->pop_back();
            if (!text->starts_with("ref: ")) return text;
            ref = text->substr(5);
            auto checked = ref;
            if (!ref.starts_with("refs/") || !split(checked).empty()) return std::nullopt;
        }
        return std::nullopt;
    }

public:
    const bool shallow;

    explicit History(const fs::path& root) : root(root), store(root), shallow(is_shallow(root)) {}

    Commit commit(const git_oid& id) const {
        git_commit* raw = nullptr;
        if (!sized(id, GIT_OBJECT_COMMIT, commit_bytes) || git_commit_lookup(&raw, store.repository(), &id) < 0) absent();
        return {raw, git_commit_free};
    }

    Tree tree(const git_oid& id) {
        git_tree* raw = nullptr;
        if (!sized(id, GIT_OBJECT_TREE, tree_bytes) || git_tree_lookup(&raw, store.repository(), &id) < 0)
            throw Error("history_unavailable");
        entries += git_tree_entrycount(raw);
        Tree held(raw, git_tree_free);
        if (entries > most_entries) throw Error("history_limit");
        return held;
    }

    // Finds the commit that a ref means. Sets `ref` to its full name.
    git_oid resolve(string& ref) {
        const auto steps = split(ref);
        git_oid id{};
        const bool hex = ref.size() >= 4 && ref.size() <= 40 && ref.find_first_not_of("0123456789abcdef") == string::npos;
        std::optional<string> found;
        if (!(hex && ref.size() == 40)) {
            for (string_view prefix : {"", "refs/tags/", "refs/heads/", "refs/remotes/"}) {
                if (prefix.empty() && ref != "HEAD" && !ref.starts_with("refs/")) continue;
                const auto full = string(prefix) + ref;
                if ((found = value(full))) {
                    ref = full;
                    break;
                }
            }
        }
        if (found) {
            if (found->size() != 40 || git_oid_fromstr(&id, found->c_str()) < 0) throw Error("unknown_ref");
        } else {
            git_oid prefix{};
            if (!hex || git_oid_fromstrn(&prefix, ref.data(), ref.size()) < 0 ||
                git_odb_exists_prefix(&id, store.odb(), &prefix, ref.size()) < 0) throw Error("unknown_ref");
            ref = name(id);
        }
        for (int depth = 0;; ++depth) {
            size_t size = 0;
            git_object_t kind = GIT_OBJECT_INVALID;
            if (depth == 8 || git_odb_read_header(&size, &kind, store.odb(), &id) < 0) throw Error("unknown_ref");
            if (kind == GIT_OBJECT_COMMIT) break;
            if (kind != GIT_OBJECT_TAG || size > commit_bytes) throw Error("unknown_ref");
            git_tag* raw = nullptr;
            if (git_tag_lookup(&raw, store.repository(), &id) < 0) throw Error("unknown_ref");
            std::unique_ptr<git_tag, decltype(&git_tag_free)> tag(raw, git_tag_free);
            id = *git_tag_target_id(raw);
        }
        for (auto step : steps) {
            if (step.kind == '^' && !step.count) continue;
            for (size_t n = step.kind == '~' ? step.count : 1; n; --n) {
                const auto from = commit(id);
                const auto parent = step.kind == '~' ? 0 : static_cast<unsigned>(step.count - 1);
                if (parent >= git_commit_parentcount(from.get())) {
                    if (shallow) absent();
                    throw Error("unknown_ref");
                }
                id = *git_commit_parent_id(from.get(), parent);
            }
        }
        commit(id);
        return id;
    }

    // The commit from which both started, as Git finds it: one that both reach, and that no other such commit reaches. The
    // time in a commit is only a guide for the order, because it can be wrong.
    git_oid common(const git_oid& one, const git_oid& other) {
        if (git_oid_equal(&one, &other)) return one;
        constexpr int both = 3, stale = 4;      // Stale is everything that a common commit reaches.
        struct Seen { int marks = 0; git_time_t time = 0; bool waiting = false; };
        struct Item { git_time_t time; git_oid id; };
        auto later = [](const Item& a, const Item& b) {
            return a.time != b.time ? a.time < b.time : git_oid_cmp(&a.id, &b.id) < 0;
        };
        std::priority_queue<Item, std::vector<Item>, decltype(later)> queue(later);
        std::map<git_oid, Seen, Less> seen;
        std::set<git_oid, Less> found;
        size_t open = 0, read = 0;      // Open is how many wait that are not stale.
        bool cut = false;
        auto reach = [&](const git_oid& id, int marks) {
            auto [entry, added] = seen.try_emplace(id);
            auto& commit_seen = entry->second;
            if ((commit_seen.marks | marks) == commit_seen.marks) return;
            if (added) {
                size_t size = 0;
                git_object_t kind{};
                if (git_odb_read_header(&size, &kind, store.odb(), &id) < 0) {
                    cut = true;
                    seen.erase(entry);
                    return;
                }
                commit_seen.time = git_commit_time(commit(id).get());
            }
            if (commit_seen.waiting && !(commit_seen.marks & stale)) --open;
            commit_seen.marks |= marks;
            if (!(commit_seen.marks & stale)) ++open;
            else found.erase(id);
            if (!std::exchange(commit_seen.waiting, true)) queue.push({commit_seen.time, id});
        };
        auto step = [&] {
            const auto id = queue.top().id;
            queue.pop();
            auto& now = seen.at(id);
            now.waiting = false;
            int marks = now.marks;
            if (!(marks & stale)) {
                --open;
                if (marks == both) {
                    found.insert(id);
                    marks |= stale;
                }
            }
            const auto from = commit(id);
            for (unsigned i = 0; i < git_commit_parentcount(from.get()); ++i) reach(*git_commit_parent_id(from.get(), i), marks);
        };
        reach(one, 1);
        reach(other, 2);
        while (open) {
            if (++read > most_commits) throw Error("history_limit");
            step();
        }
        // One of several can still reach another one, if the times are wrong. In a history too long to know, the latest is
        // close enough: an older one only makes more files count as changed.
        try {
            while (found.size() > 1 && !queue.empty() && ++read <= most_commits) step();
        } catch (const Error& error) {
            if (string_view(error.what()) != "history_limit") throw;
        }
        if (!found.empty())
            return *std::ranges::max_element(found, [&](const git_oid& a, const git_oid& b) { return later({seen.at(a).time, a}, {seen.at(b).time, b}); });
        if (cut) absent();
        throw Error("unrelated_history");
    }

    // Visits every file that differs between two trees, as (path, blob in `after` or null).
    void compare(const git_oid* before, const git_oid* after, const string& folder,
                 const std::function<bool(const string&)>& wanted,
                 const std::function<void(const string&, const git_oid*)>& visit, int depth = 0) {
        if (depth > 128) throw Error("history_limit");
        Tree old{nullptr, git_tree_free}, now{nullptr, git_tree_free};
        if (before) old = tree(*before);
        if (after) now = tree(*after);
        struct Pair { const git_tree_entry *old = nullptr, *now = nullptr; };
        std::map<string_view, Pair> names;
        for (size_t i = 0; old && i < git_tree_entrycount(old.get()); ++i) {
            auto* entry = git_tree_entry_byindex(old.get(), i);
            names[git_tree_entry_name(entry)].old = entry;
        }
        for (size_t i = 0; now && i < git_tree_entrycount(now.get()); ++i) {
            auto* entry = git_tree_entry_byindex(now.get(), i);
            names[git_tree_entry_name(entry)].now = entry;
        }
        for (const auto& [part, pair] : names) {
            if (pair.old && pair.now && git_oid_equal(git_tree_entry_id(pair.old), git_tree_entry_id(pair.now))) continue;
            auto of = [](const git_tree_entry* entry, git_object_t kind) {
                return entry && git_tree_entry_type(entry) == kind ? git_tree_entry_id(entry) : nullptr;
            };
            const auto path = folder + string(part);
            auto *old_tree = of(pair.old, GIT_OBJECT_TREE), *new_tree = of(pair.now, GIT_OBJECT_TREE);
            if ((old_tree || new_tree) && wanted(path + "/")) compare(old_tree, new_tree, path + "/", wanted, visit, depth + 1);
            auto* blob = of(pair.now, GIT_OBJECT_BLOB);
            if (blob || of(pair.old, GIT_OBJECT_BLOB)) visit(path, blob);
        }
    }
};
}

double Branch::weigh(string_view path, size_t rank) const {
    const auto file = files.find(path);
    const auto place = static_cast<double>(rank + 1);
    if (file == files.end()) return place;
    return place / (file->second < 0 ? 2 : 2 + 2.0 / (1 + file->second));
}

Branch branch_changes(const fs::path& root, const Inventory& inv, const string& ref) {
    if (!inv.git) throw Error("since_requires_git");
    GitScope scope(root);
    if (scope.head.empty()) throw Error("unknown_ref");     // No commit yet.
    git_oid head{};
    if (scope.head.size() != 40 || git_oid_fromstr(&head, scope.head.c_str()) < 0) throw Error("history_unavailable");
    History history(root);
    Branch out{ref, {}, {}, {}};
    const auto commit = history.resolve(out.ref);
    const auto base = history.common(commit, head);
    out.commit = name(commit);
    out.base = name(base);

    auto wanted = [&](const string& path) {
        auto file = inv.files.lower_bound(path);
        return file != inv.files.end() && file->first.starts_with(path);
    };
    auto tree_of = [&](const git_oid& id) { return *git_commit_tree_id(history.commit(id).get()); };
    // What Git calls the text of each file here. It may have stored the text with other line ends.
    std::map<string_view, std::array<git_oid, 2>> blobs;
    auto hash = [](const string& text) {
        git_oid id{};
        if (git_odb_hash(&id, text.data(), text.size(), GIT_OBJECT_BLOB) < 0) throw Error("history_unavailable");
        return id;
    };
    auto same = [&](const string& path, const string& text, const git_oid& blob) {
        auto [known, added] = blobs.try_emplace(path);
        if (added) {
            known->second[0] = known->second[1] = hash(text);
            if (text.find("\r\n") != string::npos) {
                string plain;
                plain.reserve(text.size());
                for (size_t i = 0; i < text.size(); ++i)
                    if (text[i] != '\r' || i + 1 == text.size() || text[i + 1] != '\n') plain += text[i];
                known->second[1] = hash(plain);
            }
        }
        return git_oid_equal(&known->second[0], &blob) || git_oid_equal(&known->second[1], &blob);
    };
    // Every file as it is in `id`, compared with the one here.
    auto differing = [&](const git_oid& id) {
        std::map<string, int, std::less<>> all;
        for (const auto& [path, _] : inv.files) all[path] = -1;
        const auto tree = tree_of(id);
        history.compare(nullptr, &tree, "", wanted, [&](const string& path, const git_oid* blob) {
            auto file = inv.files.find(path);
            if (file != inv.files.end() && blob && same(file->first, file->second, *blob)) all.erase(path);
        });
        return all;
    };
    out.files = differing(base);
    if (out.files.empty()) return out;
    size_t left = out.files.size();
    if (!git_oid_equal(&head, &base)) {
        const auto uncommitted = differing(head);
        for (auto& [path, age] : out.files) if (uncommitted.contains(path)) { age = 0; --left; }
    } else {
        for (auto& [_, age] : out.files) age = 0;
        return out;
    }
    auto at = head;
    for (size_t age = 1; left && age <= most_recent && !git_oid_equal(&at, &base); ++age) {
        const auto now = history.commit(at);
        if (!git_commit_parentcount(now.get())) break;
        const auto parent = *git_commit_parent_id(now.get(), 0);
        git_oid before{};
        try {
            before = tree_of(parent);
        } catch (const Error&) {
            break;      // The history ends here. The age of what is left stays unknown.
        }
        history.compare(&before, git_commit_tree_id(now.get()), "", wanted, [&](const string& path, const git_oid*) {
            auto file = out.files.find(path);
            if (file == out.files.end() || file->second >= 0) return;
            file->second = static_cast<int>(age);
            --left;
        });
        at = parent;
    }
    return out;
}
}
