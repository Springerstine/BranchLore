#include "adapters/git.hpp"
#include "core/contract.hpp"

#include <git2/index.h>
#include <git2/sys/repository.h>
#include "adapters/posix.hpp"
#ifndef _WIN32
#include <pwd.h>
#endif
#ifdef __APPLE__
#include <iconv.h>
#endif
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace lore {
namespace {
struct Library {
    Library() {
        // GitScope reads ignore files and the two ignore settings itself.
        if (git_libgit2_init() < 0 || git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, GIT_CONFIG_LEVEL_XDG, "") < 0) throw Error("git_unavailable");
    }
    ~Library() { git_libgit2_shutdown(); }
};

void start_library() { static Library library; }

struct Fd {
    int fd;
    explicit Fd(int fd) : fd(fd) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { if (fd >= 0) lore_close(fd); }
};

struct TempFile {
    string dir, path;
    TempFile() {
#ifdef _WIN32
        auto pattern = utf8_path(fs::temp_directory_path() / "branchlore-index-XXXXXX");
        std::vector<char> templ(pattern.begin(), pattern.end());
        templ.push_back('\0');
        char* made = lore_mkdtemp(templ.data());
        if (!made) throw Error("invalid_git_index");
        dir = made;
        path = dir + "\\index";
#else
        char shm[] = "/dev/shm/branchlore-index-XXXXXX";
        char tmp[] = "/tmp/branchlore-index-XXXXXX";
        char* made = lore_mkdtemp(shm);
        if (!made) made = lore_mkdtemp(tmp);
        if (!made) throw Error("invalid_git_index");
        dir = made;
        path = dir + "/index";
#endif
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
    ~TempFile() {
        if (!path.empty()) lore_unlink(path.c_str());
        if (!dir.empty()) lore_rmdir(dir.c_str());
    }
};

string read_verified(int fd, size_t size, const char* error = "invalid_git_index") {
    string data(size, '\0');
    size_t offset = 0;
    int retries = 0;
    while (offset < size) {
        auto n = lore_read(fd, data.data() + offset, size - offset);
        if (n < 0 && errno == EINTR) {
            if (++retries > 64) throw Error(error);
            continue;
        }
        if (n <= 0) throw Error(error);
        offset += static_cast<size_t>(n);
        retries = 0;
    }
    return data;
}

void write_private(const string& path, const string& data) {
    Fd out(lore_open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (out.fd < 0) throw Error("invalid_git_index");
    size_t offset = 0;
    int retries = 0;
    while (offset < data.size()) {
        auto n = lore_write(out.fd, data.data() + offset, data.size() - offset);
        if (n < 0 && errno == EINTR) {
            if (++retries > 64) throw Error("invalid_git_index");
            continue;
        }
        if (n <= 0) throw Error("invalid_git_index");
        offset += static_cast<size_t>(n);
        retries = 0;
    }
}

string git_identity(const fs::path& root, string& lineage, string& revision) {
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
    Fd root_fd(lore_open(utf8_path(root).c_str(), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY));
    if (root_fd.fd < 0) throw Error("invalid_git_index");
    Fd git_fd(lore_openat(root_fd.fd, ".git", O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY));
    if (git_fd.fd < 0) throw Error("invalid_git_index");
    Fd index_fd(lore_openat(git_fd.fd, "index", O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    if (index_fd.fd < 0) {
        if (errno != ENOENT) throw Error("invalid_git_index");
    } else {
        struct stat st{};
        if (lore_fstat(index_fd.fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size < 0 ||
            static_cast<unsigned long long>(st.st_size) > (64ull << 20))
            throw Error("invalid_git_index");
        auto bytes = read_verified(index_fd.fd, static_cast<size_t>(st.st_size));
        TempFile copy;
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
    return digest(lineage + ":" + digest(staged));
}

// Reads a Git config file into {"section.key": last value}. Keys are lower case. Git includes are not followed. False if
// the text is not a config file.
bool read_settings(string_view text, std::map<string, string>& out) {
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    string section;
    size_t i = 0;
    auto more = [&] { return i < text.size() && text[i] != '\n'; };
    auto skip_line = [&] { while (more()) ++i; };
    auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    auto named = [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-'; };
    while (i < text.size()) {
        const char c = text[i];
        if (c == '\n' || blank(c)) { ++i; continue; }
        if (c == '#' || c == ';') { skip_line(); continue; }
        if (c == '[') {
            section.clear();
            bool quoted = false;
            for (++i; more() && (quoted || text[i] != ']'); ++i) {
                if (text[i] == '"') quoted = !quoted;
                if (quoted && text[i] == '\\') ++i;
                if (more()) section += text[i];
            }
            if (!more()) return false;
            ++i;
            section = lower(section);
            continue;
        }
        const auto start = i;
        while (more() && named(text[i])) ++i;
        if (i == start) return false;
        const auto key = section + "." + lower(string(text.substr(start, i - start)));
        while (more() && blank(text[i])) ++i;
        if (!more() || text[i] == '#' || text[i] == ';') {
            out[key] = "true";
            continue;
        }
        if (text[i++] != '=') return false;
        string value;
        bool quoted = false;
        for (; more(); ++i) {
            if (!quoted && (text[i] == '#' || text[i] == ';')) { skip_line(); break; }
            if (text[i] == '"') { quoted = !quoted; continue; }
            if (text[i] == '\\') {
                if (++i < text.size() && text[i] == '\r') ++i;
                if (i == text.size()) return false;
                if (text[i] == '\n') continue;
            }
            value += text[i];
        }
        if (quoted) return false;
        const auto first = value.find_first_not_of(" \t\r");
        out[key] = first == string::npos ? "" : string(value.substr(first, value.find_last_not_of(" \t\r") - first + 1));
    }
    return true;
}

bool setting_on(const std::map<string, string>& settings, const char* key) {
    const auto found = settings.find(key);
    if (found == settings.end()) return false;
    const auto value = lower(found->second);
    return !(value.empty() || value == "false" || value == "no" || value == "off" || value == "0");
}

bool has_include(const std::map<string, string>& settings) {
    const auto include = settings.lower_bound("include");
    return include != settings.end() && include->first.starts_with("include");
}

// A file outside the project. Missing is distinct from one that cannot be read safely.
enum class Outside { missing, bad, ok };

#ifdef _WIN32
// Git for Windows reads GIT_CONFIG_GLOBAL=nul and NUL as an empty config. The null
// device is not a regular file, and opening it through the adapter does not yield one.
bool windows_null_device(const string& path) {
    string name = path;
    for (char& c : name) {
        if (c == '/') c = '\\';
        else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return name == "nul" || name == "\\\\.\\nul" || name == "\\\\?\\nul";
}
#endif

Outside read_outside(const string& path, string& out, size_t limit) {
#ifdef _WIN32
    if (windows_null_device(path)) {
        out.clear();
        return Outside::ok;
    }
#endif
    Fd file(lore_open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
    if (file.fd < 0 && (errno == ENOENT || errno == ENOTDIR)) return Outside::missing;
    struct stat st{};
    if (file.fd < 0 || lore_fstat(file.fd, &st) != 0) return Outside::bad;
    if (!S_ISREG(st.st_mode)) {
        // Git reads an empty stand-in such as /dev/null as an empty file.
        char extra;
        return lore_read(file.fd, &extra, 1) == 0 ? (out.clear(), Outside::ok) : Outside::bad;
    }
    if (st.st_size < 0 || static_cast<unsigned long long>(st.st_size) > limit) return Outside::bad;
    try {
        out = read_verified(file.fd, static_cast<size_t>(st.st_size), "snapshot_changed");
    } catch (const Error&) {
        return Outside::bad;
    }
    return out.find('\0') != string::npos ? Outside::bad : Outside::ok;
}

string xdg_folder() {
    const char* folder = std::getenv("XDG_CONFIG_HOME");
    const char* home = home_directory();
    if (folder && *folder) return folder;
    return home ? string(home) + "/.config" : string();
}

string default_ignore_path() {
    const auto folder = xdg_folder();
    return folder.empty() ? string() : folder + "/git/ignore";
}

// Git's configuration cascade, as text. Includes and unreadable files leave `unknown` set, so the caller can fail closed.
struct GitSettings {
    std::map<string, string> values;
    bool unknown = false;
};

void take_config(GitSettings& into, const string& path, bool local, const fs::path& root) {
    string text;
    if (local) {
        try {
            const auto got = read_local(root, path, 1 << 20);
            if (!got) return;
            text = *got;
        } catch (const Error&) {
            into.unknown = true;
            return;
        }
    } else {
        const auto got = read_outside(path, text, 1 << 20);
        if (got == Outside::missing) return;
        if (got == Outside::bad) {
            into.unknown = true;
            return;
        }
    }
    if (!read_settings(text, into.values) || has_include(into.values)) into.unknown = true;
}

void take_pair(GitSettings& into, const char* key, const char* value) {
    if (!key || !value) {
        into.unknown = true;
        return;
    }
    into.values[lower(string(key))] = value;
}

bool config_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

// Git's sq_dequote_step: one single-quoted token, with '\'' and '\!' outside the quotes.
bool sq_dequote_step(string_view text, size_t& i, string& out) {
    if (i >= text.size() || text[i] != '\'') return false;
    out.clear();
    for (;;) {
        if (++i >= text.size()) return false;
        if (text[i] != '\'') {
            out += text[i];
            continue;
        }
        if (++i >= text.size()) return true;
        if (text[i] == '\\' && i + 2 < text.size() && (text[i + 1] == '\'' || text[i + 1] == '!') && text[i + 2] == '\'') {
            out += text[i + 1];
            i += 2;
            continue;
        }
        return true;
    }
}

bool parse_config_key(string key, string& out) {
    const auto dot = key.rfind('.');
    if (dot == string::npos || dot == 0 || dot + 1 == key.size()) return false;
    auto keychar = [](unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-'; };
    bool dotted = false;
    for (size_t i = 0; i < key.size(); ++i) {
        const unsigned char c = key[i];
        if (c == '.') dotted = true;
        if (!dotted || i > dot) {
            if (!keychar(c) || (i == dot + 1 && !((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')))) return false;
        } else if (c == '\n') return false;
    }
    out = lower(std::move(key));
    return true;
}

// Old-style 'key=value' or 'key', as Git's git_config_parse_parameter.
bool take_old_parameter(GitSettings& into, string text) {
    const auto eq = text.find('=');
    string key = eq == string::npos ? text : text.substr(0, eq);
    const char* value = eq == string::npos ? nullptr : text.c_str() + eq + 1;
    const auto first = key.find_first_not_of(" \t\r");
    if (first == string::npos) return false;
    key = key.substr(first, key.find_last_not_of(" \t\r") - first + 1);
    string name;
    if (!parse_config_key(std::move(key), name)) return false;
    take_pair(into, name.c_str(), value ? value : "true");
    if (name.starts_with("include")) into.unknown = true;
    return true;
}

// GIT_CONFIG_PARAMETERS, both 'key=value' and 'key'='value'. False if the text is malformed.
bool take_parameters(GitSettings& into, string_view text) {
    size_t i = 0;
    while (i < text.size()) {
        string key;
        if (!sq_dequote_step(text, i, key)) return false;
        if (i >= text.size() || config_space(text[i])) {
            if (!take_old_parameter(into, std::move(key))) return false;
        } else if (text[i] == '=') {
            ++i;
            string value;
            const char* stored = nullptr;
            if (i < text.size() && text[i] == '\'') {
                if (!sq_dequote_step(text, i, value)) return false;
                if (i < text.size() && !config_space(text[i])) return false;
                stored = value.c_str();
            } else if (i < text.size() && !config_space(text[i])) return false;
            string name;
            if (!parse_config_key(std::move(key), name)) return false;
            take_pair(into, name.c_str(), stored ? stored : "true");
            if (name.starts_with("include")) into.unknown = true;
        } else return false;
        while (i < text.size() && config_space(text[i])) ++i;
    }
    return true;
}

GitSettings read_git_settings(const fs::path& root, bool have_git) {
    GitSettings settings;
    const char* nosystem = std::getenv("GIT_CONFIG_NOSYSTEM");
    const bool skip_system = nosystem && *nosystem && string_view(nosystem) != "0" && lower(string(nosystem)) != "false";
    if (const char* system = std::getenv("GIT_CONFIG_SYSTEM"); system && *system) take_config(settings, system, false, root);
    else if (!skip_system) take_config(settings, "/etc/gitconfig", false, root);
    if (const char* global = std::getenv("GIT_CONFIG_GLOBAL"); global && *global) take_config(settings, global, false, root);
    else {
        if (const auto folder = xdg_folder(); !folder.empty()) take_config(settings, folder + "/git/config", false, root);
        if (const char* home = home_directory(); home && *home) take_config(settings, string(home) + "/.gitconfig", false, root);
    }
    if (have_git) {
        take_config(settings, ".git/config", true, root);
        if (setting_on(settings.values, "extensions.worktreeconfig")) take_config(settings, ".git/config.worktree", true, root);
    }
    if (const char* count = std::getenv("GIT_CONFIG_COUNT"); count && *count) {
        char* end = nullptr;
        const auto n = std::strtol(count, &end, 10);
        if (!end || *end || n < 0 || n > 1024) settings.unknown = true;
        else {
            for (long i = 0; i < n; ++i) {
                const auto key = "GIT_CONFIG_KEY_" + std::to_string(i);
                const auto value = "GIT_CONFIG_VALUE_" + std::to_string(i);
                take_pair(settings, std::getenv(key.c_str()), std::getenv(value.c_str()));
            }
        }
    }
    // Git applies this after GIT_CONFIG_COUNT, so it overrides the files and those pairs.
    if (const char* parameters = std::getenv("GIT_CONFIG_PARAMETERS"); parameters && *parameters)
        if (!take_parameters(settings, parameters)) settings.unknown = true;
    return settings;
}

string expand_excludes(string path, const fs::path& root) {
    if (path.empty()) return path;
    if (path[0] == '~') {
        string home;
        size_t slash = path.find('/');
        const string user = path.substr(1, slash == string::npos ? string::npos : slash - 1);
        if (user.empty()) {
            if (const char* found = home_directory(); found && *found) home = found;
        }
#ifndef _WIN32
        else if (const passwd* entry = getpwnam(user.c_str()); entry && entry->pw_dir) home = entry->pw_dir;
#endif
        if (home.empty()) return path;
        path = home + (slash == string::npos ? "" : path.substr(slash));
    }
    const bool absolute = !path.empty() && (path[0] == '/'
#ifdef _WIN32
        || path[0] == '\\' || (path.size() >= 2 && path[1] == ':')
#endif
    );
    if (!absolute) path = utf8_path(root) + "/" + path;
    return path;
}

#ifdef __APPLE__
// The form in which Git on macOS compares a name: with composed accents, whatever the file system returns.
string composed(const string& path) {
    if (std::ranges::all_of(path, [](unsigned char c) { return c < 0x80; })) return path;
    std::unique_ptr<std::remove_pointer_t<iconv_t>, decltype(&iconv_close)> map(iconv_open("UTF-8", "UTF-8-MAC"), iconv_close);
    if (map.get() == reinterpret_cast<iconv_t>(-1)) {
        map.release();
        throw Error("git_ignore_failed");
    }
    string from = path, to(path.size() * 2 + 16, '\0');
    char *in = from.data(), *out = to.data();
    size_t left = from.size(), room = to.size();
    if (iconv(map.get(), &in, &left, &out, &room) == static_cast<size_t>(-1) || left) return path;
    to.resize(to.size() - room);
    return to;
}
#endif

Settings settings(bool ignore_case) {
    git_config* made = nullptr;
    if (git_config_new(&made) < 0) throw Error("git_unavailable");
    Settings config(made, git_config_free);
#ifdef _WIN32
    // libgit2 rejects paths longer than MAX_PATH unless core.longpaths is on.
    // The snapshot walk itself already uses long-path APIs.
    const bool long_paths = true;
#else
    const bool long_paths = false;
#endif
    if (ignore_case || long_paths) {
        // libgit2 takes settings only from a file. The snapshot stays when the file is gone.
        TempFile file;
        string text = "[core]\n";
        if (ignore_case) text += "\tignorecase = true\n";
        if (long_paths) text += "\tlongpaths = true\n";
        write_private(file.path, text);
        if (git_config_add_file_ondisk(config.get(), file.path.c_str(), GIT_CONFIG_LEVEL_APP, nullptr, 0) < 0 ||
            git_config_snapshot(&made, config.get()) < 0) throw Error("git_unavailable");
        config.reset(made);
    }
    return config;
}

Repository matcher(const Settings& config) {
    git_repository* raw = nullptr;
    if (git_repository_new(&raw) < 0) throw Error("git_unavailable");
    Repository repo(raw, git_repository_free);
    if (git_repository_set_config(raw, config.get()) < 0) throw Error("git_unavailable");
    return repo;
}

bool matches(const Repository& repo, const string& path) {
    int result = 0;
    if (git_ignore_path_is_ignored(&result, repo.get(), path.c_str()) < 0) throw Error("git_ignore_failed");
    return result != 0;
}

// Whether libgit2 can read these rules itself. It never finishes with a line that starts with a vertical tab or a form
// feed, and it crashes on a line that has nothing to include again, such as !// or a backslash after the mark. It skips
// carriage returns in front of a line, so one that does not end a line could hide such a mark. It joins a line that ends in
// a backslash with the next one, so the length of a rule would be unknown to check_rules.
bool safe_rules(string_view rules) {
    if (rules.starts_with("\xef\xbb\xbf")) rules.remove_prefix(3);
    if (rules.find_first_of("\v\f") != string_view::npos || rules.find("\\\n") != string_view::npos) return false;
    for (auto i = rules.find('\r'); i != string_view::npos; i = rules.find('\r', i + 1))
        if (!rules.substr(i + 1).starts_with('\n')) return false;
    for (size_t i = 0; i < rules.size(); i = std::min(rules.find('\n', i), rules.size()) + 1)
        if (rules[i] == '!' && rules.find_first_not_of("!/\\ \t\r", i) == rules.find('\n', i)) return false;
    // Repeated **/ match the same paths as one, but libgit2 takes time that grows with the depth of the path.
    bool escaped = false, slash = true, last_glob = false, start = true;
    int stars = 0;
    for (char c : rules) {
        if (c == '\n') { escaped = false; slash = true; last_glob = false; start = true; stars = 0; continue; }
        if (start && c == '!') { start = false; continue; }
        start = false;
        if (!escaped && c == '*') { ++stars; continue; }
        if (!escaped && stars >= 2 && c == '/') {
            if (slash && last_glob) return false;
            last_glob = slash;
            slash = true;
        } else {
            if (!escaped && c == '/') slash = true;
            else if (c != '\r') slash = false;
            last_glob = false;
        }
        stars = 0;
        escaped = c == '\\' && !escaped;
    }
    return true;
}

// Consecutive **/ match the same names as one of them. Written once, libgit2 stays fast in a deep folder.
string collapse_stars(string_view line) {
    string out;
    if (line.starts_with('!')) {
        out = '!';
        line.remove_prefix(1);
    }
    bool escaped = false, slash = true, last_glob = false;
    for (size_t i = 0; i < line.size();) {
        if (!escaped && slash && line[i] == '*') {
            size_t j = i;
            while (j < line.size() && line[j] == '*') ++j;
            if (j - i >= 2 && j < line.size() && line[j] == '/') {
                if (!last_glob) out += "**/";
                last_glob = true;
                slash = true;
                escaped = false;
                i = j + 1;
                continue;
            }
        }
        if (!escaped && slash && line[i] == '*') {
            size_t j = i;
            while (j < line.size() && line[j] == '*') ++j;
            if (j - i >= 2 && j == line.size() && last_glob) {
                if (out.ends_with('/')) out.pop_back();
                return out;
            }
        }
        out += line[i];
        slash = !escaped && line[i] == '/';
        last_glob = false;
        escaped = line[i] == '\\' && !escaped;
        ++i;
    }
    return out;
}

// Every **/ in a rule multiplies the time that libgit2 takes to match a deep path, and many of them exhaust its stack. Git
// itself is not slow with them, so this limit is one of this program.
// Returns what is wrong and in which line, or nothing.
struct Problem { const char* what = nullptr; int line = 0; };
Problem problem_in(string_view rules) {
    constexpr int most = 5;
    for (int number = 1; !rules.empty(); ++number) {
        const auto line = rules.substr(0, rules.find('\n'));
        rules.remove_prefix(std::min(line.size() + 1, rules.size()));
        if (line.find('\0') != string_view::npos) return {"a NUL byte", number};
        if (line.starts_with('#')) continue;
        int count = 0;
        for (auto i = line.find("**"); i != string_view::npos; i = line.find("**", i)) {
            i = std::min(line.find_first_not_of('*', i), line.size());
            if ((line.substr(i).starts_with('/') || line.substr(i).starts_with("\\/")) && ++count > most)
                return {"a rule with more than five \"**/\"", number};
        }
    }
    return {};
}

// Names the file and the line, and never the rule. The path is one inside of the project.
void check_rules(string_view rules, const string& path) {
    const auto found = problem_in(rules);
    if (!found.what) return;
    UsageError error("invalid_ignore", "\"" + path + "\" contains " + found.what + " in line " + std::to_string(found.line) + ".");
    error.detail["path"] = path;
    error.detail["line"] = found.line;
    throw error;
}

// Git before 2.52 compares the text in front of the first special character by itself. So for it, two stars there can
// stand for folders although no slash is in front of them: a**/b also matches a/x/b and ab. For libgit2, that takes two
// rules. A rule that includes again keeps the narrow meaning that newer versions give it, because that excludes more.
std::vector<string> split_rule(string_view line) {
    if (line.starts_with('!')) return {string(line)};
    string head = "/";
    auto rule = line;
    if (rule.starts_with('/')) rule.remove_prefix(1);
    const string_view end = rule.ends_with('/') ? "/" : "";
    rule.remove_suffix(end.size());
    const auto star = rule.find_first_of("*?[\\");
    if (star == 0 || star == string_view::npos || rule[star - 1] == '/' || !rule.substr(star).starts_with("**") ||
        (rule.find('/') == string_view::npos && line.front() != '/')) return {string(line)};
    auto rest = rule.substr(std::min(rule.find_first_not_of('*', star), rule.size()));
    if (!rest.empty() && rest[0] != '/') return {string(line)};
    // More stars for any folders add nothing.
    while (rest.starts_with("/**")) {
        const auto after = std::min(rest.find_first_not_of('*', 1), rest.size());
        if (after < rest.size() && rest[after] != '/') break;
        rest.remove_prefix(after);
    }
    head += rule.substr(0, star);
    return {(head + (rest.empty() ? "*" : "")).append(rest.empty() ? rest : rest.substr(1)).append(end),
            (head + "*/**").append(rest).append(end)};
}

// Ignore rules written so that libgit2 reads each line as Git does, which rejects more. For Git, a line that starts with
// two slashes, or that ends in a backslash without or before a slash, matches nothing. libgit2 joins the second one with
// the next line. It also drops tabs and carriage returns at the end, and ends a line at some other spaces.
string readable_rules(string_view text) {
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    string out;
    while (!text.empty()) {
        const auto end = std::min(text.find('\n'), text.size());
        auto line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        if (line.ends_with('\r')) line.remove_suffix(1);
        size_t used = 0;    // Without the spaces at the end.
        bool escaped = false, slash = false;    // Whether the last character is a slash after a backslash.
        for (size_t i = 0; i < line.size(); ++i) {
            if (line[i] != ' ' || escaped) {
                used = i + 1;
                slash = line[i] == '/' && escaped;
            }
            escaped = line[i] == '\\' && !escaped;
        }
        line = line.substr(0, used);
        if (line.empty() || line[0] == '#' || escaped || slash || line.starts_with("//") || line.starts_with("!//")) continue;
        const string collapsed = collapse_stars(line);
        for (const auto& rule : split_rule(collapsed)) {
            escaped = false;
            for (char c : rule) {
                if ((c == '\t' || c == '\v' || c == '\f' || c == '\r') && !escaped) out += '\\';
                out += c;
                escaped = c == '\\' && !escaped;
            }
            if (out.ends_with('\r')) out += '\r';   // libgit2 drops the last one.
            out += '\n';
        }
    }
    return out;
}

// An ignore file of the user. It can be a link. Like Git, goes on without one that is missing or not permitted.
// Any other failure can be temporary, and going on would then return what the file excludes.
string ignore_rules(const string& path) {
    if (path.empty()) return "";
    Fd file(lore_open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
    if (file.fd < 0 && (errno == ENOENT || errno == ENOTDIR || errno == EACCES || errno == EPERM || errno == ELOOP)) return "";
    struct stat st{};
    if (file.fd < 0 || lore_fstat(file.fd, &st) != 0) throw Error("invalid_user_ignore");
    if (!S_ISREG(st.st_mode)) return "";    // Such as a link to /dev/null. Reading a pipe could wait forever.
    if (st.st_size > (1 << 20)) throw Error("invalid_user_ignore");
    auto rules = read_verified(file.fd, static_cast<size_t>(st.st_size), "snapshot_changed");
    if (problem_in(rules).what) throw Error("invalid_user_ignore");
    return rules;
}

struct UserIgnore {
    string path, rules, stamp;
    bool ignore_case = false, hide_all = false;
};

UserIgnore load_user_ignore(const fs::path& root, bool have_git) {
    UserIgnore user;
    const auto settings = read_git_settings(root, have_git);
    user.ignore_case = have_git && (settings.unknown || setting_on(settings.values, "core.ignorecase"));
    // An include or an unreadable file may name more ignore rules. Leaving every path out cannot index what Git ignores.
    user.hide_all = settings.unknown;
    if (settings.unknown) user.path = default_ignore_path();
    else if (const auto found = settings.values.find("core.excludesfile"); found == settings.values.end())
        user.path = default_ignore_path();
    else user.path = expand_excludes(found->second, root);
    user.rules = ignore_rules(user.path);
    // Only the ignore settings, so that an unrelated rewrite of a config file is not a snapshot change.
    user.stamp = string(user.hide_all ? "unknown;" : "known;") + (user.ignore_case ? "case;" : "exact;") + user.path + ":" +
                 digest(user.rules) + ";";
    return user;
}
}

GitScope::GitScope(const fs::path& root) : root(root) {
    start_library();
#ifdef _WIN32
    auto pattern = utf8_path(fs::temp_directory_path() / "branchlore-ignore-XXXXXX");
    std::vector<char> templ(pattern.begin(), pattern.end());
    templ.push_back('\0');
    char* made = lore_mkdtemp(templ.data());
    if (!made) throw Error("git_unavailable");
    rule_workdir = string(made) + "/";
#endif
    identity = git_identity(root, lineage, head);
    have_git = !identity.empty();
    // Borrow Git's ignore matcher, not its discovery, target config or worktree redirects.
    std::optional<string> excludes;
    if (!identity.empty()) excludes = read_local(root, ".git/info/exclude", 1 << 20);
    if (excludes) check_rules(*excludes, ".git/info/exclude");
    auto add = [&](bool ignore_case) {
        auto config = settings(ignore_case);
        auto all = matcher(config);
        if (git_repository_set_workdir(all.get(), utf8_path(root).c_str(), 0) < 0) throw Error("git_unavailable");
        if (excludes && safe_rules(*excludes) && git_ignore_add_rule(all.get(), excludes->c_str()) < 0) throw Error("invalid_ignore");
        views.push_back({std::move(config), std::move(all), {}});
    };
    // The exact comparison always stays, because a rule such as !Keep can also include more when case is ignored.
    add(false);
    const auto user = load_user_ignore(root, have_git);
    hide_all = user.hide_all;
    bool ignore_case = user.ignore_case;
#if defined(__APPLE__) || defined(_WIN32)
    // Here `git init` turns this on. Windows volumes ignore case unless a directory is marked otherwise.
    ignore_case = ignore_case || lore_pathconf(utf8_path(root).c_str(), _PC_CASE_SENSITIVE) != 1;
#endif
    if (ignore_case) add(true);
    own = user.rules;
    stamp = user.stamp;
    enter("", own);
    for (auto& view : views)
        for (auto& file : view.files) file.safe = true;     // View::all does not read this one.
    if (excludes) enter("", *excludes);
}

GitScope::~GitScope() {
#ifdef _WIN32
    if (!rule_workdir.empty()) {
        auto dir = rule_workdir;
        if (dir.ends_with('/')) dir.pop_back();
        lore_rmdir(dir.c_str());
    }
#endif
}

void GitScope::check_unchanged() const {
    if (load_user_ignore(root, have_git).stamp != stamp) throw Error("snapshot_changed");
}

void GitScope::enter(const string& folder, const string& rules) {
    check_rules(rules, folder + ".gitignore");
    const auto text = readable_rules(rules);
    const bool safe = safe_rules(rules);
    for (auto& view : views) {
        while (!view.files.empty() && !folder.starts_with(view.files.back().folder)) view.files.pop_back();
        if (text.empty() && safe) continue;
        File file{folder, matcher(view.config), {nullptr, git_repository_free}, safe};
        if (text.find('!') != string::npos) file.includes = matcher(view.config);
#ifdef _WIN32
        // A matcher with no work tree validates the relative path with MAX_PATH.
        if (git_repository_set_workdir(file.excludes.get(), rule_workdir.c_str(), 0) < 0 ||
            (file.includes && git_repository_set_workdir(file.includes.get(), rule_workdir.c_str(), 0) < 0))
            throw Error("git_unavailable");
#endif
        if (git_ignore_add_rule(file.excludes.get(), ("!*\n" + text).c_str()) < 0 ||
            (file.includes && git_ignore_add_rule(file.includes.get(), ("*\n" + text).c_str()) < 0)) throw Error("invalid_ignore");
        view.files.push_back(std::move(file));
    }
}

bool GitScope::ignored(const string& path, bool directory) const {
    if (hide_all) return true;
    auto by_name = [&](auto form) {
        return std::ranges::any_of(views, [&](const View& view) {
            auto above = view.files | std::views::filter([&](const File& file) { return path.starts_with(file.folder); });
            if (std::ranges::all_of(above, &File::safe) && matches(view.all, form(path))) return true;
            for (const auto& file : above | std::views::reverse) {
                const auto name = form(path.substr(file.folder.size())) + (directory ? "/" : "");
                if (matches(file.excludes, name)) return true;
                if (file.includes && !matches(file.includes, name)) return false;
            }
            return false;
        });
    };
    if (by_name([](const string& name) { return name; })) return true;
#ifdef __APPLE__
    if (composed(path) != path) return by_name(composed);
#endif
    return false;
}

ObjectStore::ObjectStore(const fs::path& root) {
    start_library();
    const auto directory = root / ".git/objects";
    const Error refused("history_unavailable");
    if (fs::symlink_status(directory).type() != fs::file_type::directory) throw refused;
    // Do not follow alternates, Git config, or a redirected object database.
    size_t count = 0;
    for (const auto& entry : fs::recursive_directory_iterator(directory))
        if (++count > 100000 || entry.is_symlink() || entry.path().filename() == "alternates" ||
            (!entry.is_directory() && !entry.is_regular_file())) throw refused;
    git_odb* raw = nullptr;
    if (git_odb_open(&raw, utf8_path(directory).c_str()) < 0) throw refused;
    objects.reset(raw);
    git_repository* wrapped = nullptr;
    if (git_repository_wrap_odb(&wrapped,raw) < 0) throw refused;
    repo.reset(wrapped);
}

json::object git_history(const fs::path& root, const Inventory& inv, const std::vector<const Span*>& selected) {
    GitScope scope(root);
    json::object unknown{{"complete",false},{"reason","local_history_unavailable"}};
    if (scope.head.size() != 40) return unknown;
    std::optional<ObjectStore> store;
    try {
        store.emplace(root);
    } catch (const Error&) {
        return unknown;
    }
    auto* wrapped = store->repository();
    git_oid oid{};
    if (git_oid_fromstr(&oid,scope.head.c_str()) < 0) return unknown;
    std::set<string> paths;
    for (auto* s : selected) {
        if (paths.size() == 8) break;
        string path(s->path);
        if (inv.files.contains(path)) paths.insert(std::move(path));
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
