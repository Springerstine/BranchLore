#include "core/project.hpp"
#include "adapters/git.hpp"

#include <boost/locale/utf.hpp>
#include <openssl/evp.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <set>

namespace lore {
namespace {
class Hash {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(), EVP_MD_CTX_free};
public:
    Hash() {
        if (!ctx || !EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr)) throw Error("digest_failed");
    }
    void update(string_view s) {
        if (!EVP_DigestUpdate(ctx.get(), s.data(), s.size())) throw Error("digest_failed");
    }
    string finish() {
        unsigned char bytes[32];
        if (!EVP_DigestFinal_ex(ctx.get(), bytes, nullptr)) throw Error("digest_failed");
        string out;
        for (auto b : bytes) {
            constexpr char hex[] = "0123456789abcdef";
            out += hex[b >> 4];
            out += hex[b & 15];
        }
        return out;
    }
};

void private_dir(const fs::path& dir) {
    fs::create_directories(dir);
    struct stat st{};
    if (lstat(dir.c_str(), &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 077)) throw Error("state_not_private");
}

string without_bom(string text) {
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xef &&
        static_cast<unsigned char>(text[1]) == 0xbb && static_cast<unsigned char>(text[2]) == 0xbf)
        text.erase(0, 3);
    return text;
}

bool pem_private_key(string text) {
    // Fail closed on a substring match. Line position, JSON quoting, comments and
    // CR-only files must not hide a key. Marker literals are split so this source stays indexed.
    text = without_bom(std::move(text));
    const string begin = string("-----") + "BEGIN ";
    const string key = string("PRIVATE ") + "KEY-----";
    const string pgp = string("PGP PRIVATE ") + "KEY BLOCK-----";
    if (text.find(pgp) != string::npos) return true;
    for (size_t pos = 0; (pos = text.find(begin, pos)) != string::npos; ++pos) {
        if (text.find(key, pos + begin.size()) != string::npos) return true;
    }
    return false;
}

bool token_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool bounded(const string& text, size_t pos, size_t len) {
    if (pos && token_char(text[pos - 1])) return false;
    if (pos + len < text.size() && token_char(text[pos + len])) return false;
    return true;
}

bool aws_prefix(const string& text, string_view prefix) {
    for (size_t pos = 0; (pos = text.find(prefix, pos)) != string::npos; ++pos) {
        if (pos + 20 > text.size() || !bounded(text, pos, 20)) continue;
        bool ok = true;
        for (size_t i = prefix.size(); i < 20; ++i) {
            char c = text[pos + i];
            if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) { ok = false; break; }
        }
        if (ok) return true;
    }
    return false;
}

bool aws_key(const string& text) {
    return aws_prefix(text, "AKIA") || aws_prefix(text, "ASIA");
}

bool prefixed_token(const string& text, string_view prefix, size_t min_len) {
    for (size_t pos = 0; (pos = text.find(prefix, pos)) != string::npos; ++pos) {
        size_t end = pos + prefix.size();
        while (end < text.size() && token_char(text[end])) ++end;
        if (end - pos >= min_len && bounded(text, pos, end - pos)) return true;
        pos = end ? end - 1 : pos;
    }
    return false;
}

bool jwt_token(const string& text) {
    for (size_t pos = 0; (pos = text.find("eyJ", pos)) != string::npos; ++pos) {
        size_t end = pos;
        int dots = 0;
        while (end < text.size() && (token_char(text[end]) || text[end] == '.')) {
            if (text[end] == '.') ++dots;
            ++end;
        }
        if (dots == 2 && end - pos >= 20 && bounded(text, pos, end - pos)) return true;
    }
    return false;
}

bool scheme_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.';
}

bool url_password(const string& text) {
    auto lower_text = lower(text);
    for (auto scheme : {"postgres://", "postgresql://", "mysql://", "mongodb://", "mongodb+srv://",
                        "redis://", "rediss://", "amqp://", "amqps://", "http://", "https://"}) {
        size_t pos = 0;
        string needle = scheme;
        while ((pos = lower_text.find(needle, pos)) != string::npos) {
            if (pos && scheme_char(lower_text[pos - 1])) { ++pos; continue; }
            auto start = pos + needle.size();
            auto end = start;
            while (end < text.size() && text[end] != '/' && text[end] != ' ' && text[end] != '\t' &&
                   text[end] != '\n' && text[end] != '\r' && text[end] != '"' && text[end] != '\'' &&
                   text[end] != '`')
                ++end;
            auto at = text.find('@', start);
            if (at != string::npos && at < end) {
                auto colon = text.find(':', start);
                if (colon != string::npos && colon < at && at - colon > 1) return true;
            }
            ++pos;
        }
    }
    return false;
}

bool name_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool secret_key_at(const string& lower_text, size_t pos, size_t len) {
    if (pos && name_char(lower_text[pos - 1])) return false;
    if (pos + len < lower_text.size() && name_char(lower_text[pos + len])) return false;
    return true;
}

bool ident_start(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool ident_char(char c) {
    return ident_start(c) || (c >= '0' && c <= '9');
}

bool ident_name(string_view value) {
    if (value.empty() || !ident_start(value.front())) return false;
    for (char c : value) if (!ident_char(c)) return false;
    return true;
}

bool digit_run(string_view value) {
    int run = 0;
    for (char c : value) {
        if (c >= '0' && c <= '9') {
            if (++run >= 2) return true;
        } else run = 0;
    }
    return false;
}

bool placeholder_value(const string& value) {
    auto lowered = lower(value);
    return (value.size() >= 2 && value.front() == '<' && value.back() == '>') ||
           lowered == "changeme" || lowered == "placeholder" || lowered == "example" ||
           lowered == "password" || lowered == "secret" || lowered == "todo" ||
           lowered.starts_with("your_") || lowered.starts_with("xxx");
}

bool env_name(string_view name) {
    if (name.empty()) return false;
    auto start = [](char c) { return (c >= 'A' && c <= 'Z') || c == '_'; };
    auto rest = [&](char c) { return start(c) || (c >= '0' && c <= '9'); };
    if (!start(name.front())) return false;
    for (char c : name) if (!rest(c)) return false;
    return true;
}

bool env_template(string_view value) {
    string_view name;
    if (value.size() >= 4 && value.starts_with("${") && value.back() == '}')
        name = value.substr(2, value.size() - 3);
    else if (value.size() >= 2 && value.front() == '$')
        name = value.substr(1);
    else return false;
    // Real templates use uppercase env-var names. Mixed-case $name values
    // such as $ecretValue are treated as assigned secrets.
    return env_name(name);
}

bool balanced_wrap(string_view value, string_view prefix, char close) {
    if (value.size() <= prefix.size() || !value.starts_with(prefix) || value.back() != close)
        return false;
    int depth = 0;
    char quote = 0;
    for (size_t i = prefix.size() - 1; i < value.size(); ++i) {
        char c = value[i];
        if (quote) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') { quote = c; continue; }
        if (c == prefix.back()) ++depth;
        else if (c == close) {
            if (--depth == 0) return i + 1 == value.size() && quote == 0;
            if (depth < 0) return false;
        }
    }
    return false;
}

bool member_ref(string_view value);

string_view trim_view(string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
    return value;
}

bool quoted_text(string_view value) {
    value = trim_view(value);
    return value.size() >= 2 && ((value.front() == '\'' && value.back() == '\'') ||
                                 (value.front() == '"' && value.back() == '"'));
}

bool quoted_lookup(string_view value, string_view prefix, char close) {
    if (!balanced_wrap(value, prefix, close)) return false;
    return quoted_text(value.substr(prefix.size(), value.size() - prefix.size() - 1));
}

bool ident_has_upper(string_view value) {
    for (char c : value) if (c >= 'A' && c <= 'Z') return true;
    return false;
}

bool config_path(string_view path) {
    auto lowered = lower(string(path));
    if (lowered.find(".env.") != string::npos || lowered.ends_with(".env") ||
        lowered.ends_with(".env.txt"))
        return true;
    for (auto suffix : {".yaml", ".yml", ".json", ".ini", ".cfg", ".conf", ".toml", ".properties"})
        if (lowered.ends_with(suffix)) return true;
    return false;
}

bool lookup_form(string_view value) {
    if (env_template(value)) return true;
    if (quoted_lookup(value, "os.environ[", ']')) return true;
    if (quoted_lookup(value, "os.getenv(", ')')) return true;
    if (value.starts_with("process.env.") && ident_name(value.substr(12))) return true;
    auto open = value.find('(');
    if (open == string_view::npos) return false;
    auto callee = value.substr(0, open);
    if (!balanced_wrap(value, value.substr(0, open + 1), ')')) return false;
    if (member_ref(callee) && callee.find('.') != string_view::npos) return true;
    if (!ident_name(callee)) return false;
    auto args = trim_view(value.substr(open + 1, value.size() - open - 2));
    // Keep empty calls and quoted-argument calls. A bare argument such as
    // FakePass(correcthorsebattery) is an assigned literal, not a lookup.
    return args.empty() || quoted_text(args);
}

bool member_ref(string_view value) {
    if (value.empty() || digit_run(value)) return false;
    size_t start = 0;
    while (start <= value.size()) {
        auto dot = value.find('.', start);
        auto part = value.substr(start, dot == string_view::npos ? value.size() - start : dot - start);
        if (!ident_name(part)) return false;
        if (dot == string_view::npos) return true;
        start = dot + 1;
    }
    return false;
}

bool source_reference(string_view value) {
    if (lookup_form(value)) return true;
    if (member_ref(value) && value.find('.') != string_view::npos) return true;
    // Source references keep camelCase/PascalCase names. All-lowercase and
    // snake_case unquoted values are treated as literals.
    return ident_name(value) && ident_has_upper(value) && !digit_run(value);
}

bool reference_value(string value, bool quoted, bool config) {
    if (value.empty()) return true;
    if (placeholder_value(value)) return true;
    // Quoted literals are secrets unless they are placeholders or a strict
    // uppercase ${VAR}/$VAR template. Config files treat unquoted identifier
    // shapes as literals; source files may keep real references and lookups.
    if (quoted) return env_template(value);
    if (config) return lookup_form(value);
    return source_reference(value);
}

string unquoted_assigned_value(const string& text, size_t begin) {
    size_t i = begin;
    int depth = 0;
    char quote = 0;
    while (i < text.size()) {
        char c = text[i];
        if (quote) {
            if (c == quote) quote = 0;
            ++i;
            continue;
        }
        if (c == '"' || c == '\'') {
            if (!depth) break;
            quote = c;
            ++i;
            continue;
        }
        if (c == '(' || c == '[') { ++depth; ++i; continue; }
        if (c == ')' || c == ']') {
            if (depth) --depth;
            ++i;
            continue;
        }
        if (!depth && (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',' ||
                       c == ';' || c == '\\'))
            break;
        ++i;
    }
    return text.substr(begin, i - begin);
}

bool assigned_secret(const string& text, bool config) {
    auto lower_text = lower(text);
    for (auto key : {"password", "passwd", "pwd", "secret", "api_key", "apikey", "api-key", "token"}) {
        size_t pos = 0;
        string needle = key;
        while ((pos = lower_text.find(needle, pos)) != string::npos) {
            if (!secret_key_at(lower_text, pos, needle.size())) { ++pos; continue; }
            size_t i = pos + needle.size();
            if (i < text.size() && (text[i] == '"' || text[i] == '\'')) ++i;
            while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
            if (i < text.size() && (text[i] == '=' || text[i] == ':')) {
                ++i;
                while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
                string value;
                bool quoted = false;
                if (i < text.size() && (text[i] == '"' || text[i] == '\'')) {
                    quoted = true;
                    char quote = text[i++];
                    size_t begin = i;
                    while (i < text.size() && text[i] != quote && text[i] != '\n' && text[i] != '\r') ++i;
                    if (i < text.size() && text[i] == quote) value = text.substr(begin, i - begin);
                } else {
                    value = unquoted_assigned_value(text, i);
                }
                if (value.size() >= 8 && !reference_value(value, quoted, config)) return true;
            }
            ++pos;
        }
    }
    return false;
}

bool sensitive(const string& text, const string& path) {
    return pem_private_key(text) || aws_key(text) ||
           prefixed_token(text, "ghp_", 40) || prefixed_token(text, "gho_", 40) ||
           prefixed_token(text, "ghu_", 40) || prefixed_token(text, "ghs_", 40) ||
           prefixed_token(text, "ghr_", 40) || prefixed_token(text, "github_pat_", 20) ||
           prefixed_token(text, "sk-proj-", 20) || prefixed_token(text, "sk-", 32) ||
           jwt_token(text) || url_password(text) || assigned_secret(text, config_path(path));
}

bool blocked(const string& name) {
    static const std::set<string> names{
        "vendor", "node_modules", "build", "out", "target", "dist", "generated", "coverage",
        "logs", "log", "secrets", "private", "credentials", "id_rsa", "id_ed25519", "id_dsa",
        "id_ecdsa", "third_party", "__pycache__", "cmakefiles", "venv"
    };
    if (name.starts_with('.') || names.contains(name) || name.starts_with("cmake-build-") ||
        name.starts_with("credentials.") || name.starts_with("secrets.") ||
        name.find(".env.") != string::npos || name.find(".log.") != string::npos) return true;
    for (auto suffix : {".log", ".pem", ".key", ".p12", ".pfx", ".jks", ".env", ".gguf",
                        ".sqlite", ".sqlite3", ".min.js", ".min.css", ".generated.cpp", ".o", ".a"})
        if (name.ends_with(suffix)) return true;
    return false;
}

struct Descriptor {
    int fd;
    explicit Descriptor(int fd) : fd(fd) {}
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    ~Descriptor() { if (fd >= 0) close(fd); }
};

ssize_t read_retry(int fd, void* buffer, size_t size) {
    for (int attempt = 0; attempt < 64; ++attempt) {
        auto n = read(fd, buffer, size);
        if (n < 0 && errno == EINTR) continue;
        return n;
    }
    errno = EINTR;
    return -1;
}

string read_file(int fd, size_t limit) {
    struct stat st{};
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1)
        throw Error("blocked_path");
    if (st.st_size < 0 || static_cast<size_t>(st.st_size) > limit) throw Error("file_limit");
    string result(static_cast<size_t>(st.st_size), '\0');
    size_t offset = 0;
    while (offset < result.size()) {
        auto n = read_retry(fd, result.data() + offset, result.size() - offset);
        if (n <= 0) throw Error("snapshot_changed");
        offset += static_cast<size_t>(n);
    }
    char extra;
    auto n = read_retry(fd, &extra, 1);
    if (n != 0) throw Error("snapshot_changed");
    return result;
}

std::optional<string> read_entry(int directory, const string& name, size_t limit) {
    Descriptor file(openat(directory, name.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    if (file.fd < 0) {
        if (errno == ENOENT) return std::nullopt;
        throw Error("blocked_path");
    }
    return read_file(file.fd, limit);
}

FileStat stat_of(const struct stat& st) {
    FileStat out;
    out.dev = static_cast<uint64_t>(st.st_dev);
    out.ino = static_cast<uint64_t>(st.st_ino);
    out.size = static_cast<uint64_t>(st.st_size < 0 ? 0 : st.st_size);
    out.mtime_sec = st.st_mtim.tv_sec;
    out.mtime_nsec = st.st_mtim.tv_nsec;
    out.ctime_sec = st.st_ctim.tv_sec;
    out.ctime_nsec = st.st_ctim.tv_nsec;
    return out;
}

bool same_file_stat(const FileStat& a, const FileStat& b) {
    return a.dev == b.dev && a.ino == b.ino && a.size == b.size && a.mtime_sec == b.mtime_sec &&
           a.mtime_nsec == b.mtime_nsec && a.ctime_sec == b.ctime_sec && a.ctime_nsec == b.ctime_nsec;
}

bool mtime_before(const FileStat& st, int64_t sec, int64_t nsec) {
    return st.mtime_sec < sec || (st.mtime_sec == sec && st.mtime_nsec < nsec);
}

void walk(Descriptor& owner, const string& base, const GitScope& git,
          Inventory& inv, const Inventory* expected, const StatCache* cache) {
    const int directory = owner.fd;
    std::unique_ptr<DIR, decltype(&closedir)> entries(fdopendir(directory), closedir);
    if (!entries) throw Error("blocked_path");
    owner.fd = -1; // closedir now owns the descriptor used for both enumeration and reads.
    auto ignore = read_entry(directory, ".gitignore", 1 << 20);
    if (ignore && ignore->find('\0') != string::npos) throw Error("invalid_ignore");
    while (true) {
        errno = 0;
        auto* entry = readdir(entries.get());
        if (!entry) {
            if (errno) throw Error("snapshot_changed");
            break;
        }
        string name = entry->d_name;
        if (name == "." || name == "..") continue;
        string path = base + name;
        struct stat st{};
        if (fstatat(directory, name.c_str(), &st, AT_SYMLINK_NOFOLLOW)) throw Error("snapshot_changed");
        bool dir = S_ISDIR(st.st_mode);
        if (blocked(lower(name)) || (!dir && !S_ISREG(st.st_mode)) || git.ignored(path)) {
            inv.unavailable.push_back(path);
            ++inv.excluded;
            continue;
        }
        if (!utf8(name) || path.size() > 2048) {
            ++inv.partial;
            continue;
        }
        if (dir) {
            Descriptor child(openat(directory, name.c_str(), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY));
            if (child.fd < 0) throw Error("blocked_path");
            if (fstatat(child.fd, ".git", &st, AT_SYMLINK_NOFOLLOW) == 0) {
                inv.unavailable.push_back(path);
                ++inv.excluded;
            } else {
                if (errno != ENOENT) throw Error("blocked_path");
                walk(child, path + "/", git, inv, expected, cache);
            }
            continue;
        }
        constexpr size_t limit = 4 * 1024 * 1024;
        if (st.st_nlink != 1) {
            inv.unavailable.push_back(path);
            ++inv.excluded;
            continue;
        }
        if (st.st_size < 0 || static_cast<size_t>(st.st_size) > limit) {
            ++inv.partial;
            continue;
        }
        auto observed = stat_of(st);
        if (!expected && cache && cache->indexed_at_sec) {
            auto prior = cache->files.find(path);
            if (prior != cache->files.end() && same_file_stat(prior->second, observed) &&
                mtime_before(observed, cache->indexed_at_sec, cache->indexed_at_nsec) &&
                !prior->second.sha256.empty()) {
                observed.sha256 = prior->second.sha256;
                inv.stats.emplace(path, observed);
                inv.files.emplace(path, string{});
                inv.deferred.push_back(path);
                continue;
            }
        }
        auto text = read_entry(directory, name, limit);
        if (!text) throw Error("snapshot_changed");
        observed.sha256 = digest(*text);
        // Reuse eligibility only after a fresh, byte-for-byte comparison.
        if (expected) {
            auto prior = expected->files.find(path);
            if (prior != expected->files.end()) {
                if (*text != prior->second) throw Error("snapshot_changed");
                inv.files.try_emplace(path);
                continue;
            }
        }
        if (text->find('\0') != string::npos || !utf8(*text) || sensitive(without_bom(*text), path)) {
            inv.unavailable.push_back(path);
            ++inv.excluded;
            continue;
        }
        if (expected) throw Error("snapshot_changed");
        inv.stats[path] = observed;
        inv.files.emplace(path, std::move(*text));
    }
}

Inventory inventory(const fs::path& root, const Inventory* expected, const StatCache* cache) {
    Inventory inv;
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    inv.scanned_at_sec = now.tv_sec;
    inv.scanned_at_nsec = now.tv_nsec;
    GitScope git(root, expected ? nullptr : cache);
    inv.git_identity = git.identity;
    inv.staged_digest = git.staged_digest;
    inv.index_stat = git.index_stat;
    inv.have_index_stat = git.have_index;
    inv.git = !git.identity.empty();
    inv.lineage = inv.git ? git.lineage : "files";
    Descriptor directory(open(root.c_str(), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY));
    if (directory.fd < 0) throw Error("blocked_path");
    walk(directory, "", git, inv, expected, cache);
    inv.partial_entries = inv.partial;
    std::sort(inv.unavailable.begin(), inv.unavailable.end());
    return inv;
}
}

string digest(string_view data) {
    Hash h;
    h.update(data);
    return h.finish();
}

string digest_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Hash h;
    std::array<char, 65536> buf;
    while (input) {
        input.read(buf.data(), buf.size());
        h.update({buf.data(), static_cast<size_t>(input.gcount())});
    }
    if (!input.eof() || input.bad()) throw ModelError("model_unreadable");
    return h.finish();
}

bool utf8(string_view text) {
    auto p = text.begin();
    while (p != text.end())
        if (boost::locale::utf::utf_traits<char>::decode(p, text.end()) > 0x10ffff) return false;
    return true;
}

string lower(string text) {
    for (char& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return text;
}

Project bind(fs::path root, fs::path state, fs::path model) {
    if (root.empty() || !fs::is_directory(root)) throw Error("invalid_root");
    root = fs::canonical(root);
    if (!model.empty() && !model.is_absolute()) throw Error("invalid_model_path");
    if (state.empty()) {
        const char* home = std::getenv("HOME");
        if (!home || !fs::path(home).is_absolute()) throw Error("state_unavailable");
#ifdef __APPLE__
        state = fs::path(home) / "Library/Application Support/BranchLore";
#else
        state = fs::path(home) / ".local/share/branchlore";
#endif
    }
    state = fs::weakly_canonical(fs::absolute(state));
    auto relative = state.lexically_relative(root);
    if (relative.empty() || *relative.begin() != "..") throw Error("state_inside_root");
    private_dir(state);
    auto folder = state / digest(root.string());
    if (folder == root) throw Error("state_inside_root");
    private_dir(folder);
    auto db = folder / "index.sqlite";
    if (fs::is_symlink(db)) throw Error("state_unavailable");
    return {root, db, model};
}

std::optional<string> read_local(const fs::path& root, const fs::path& relative, size_t limit) {
    Descriptor current(open(root.c_str(), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (current.fd < 0 || relative.is_absolute()) throw Error("blocked_path");
    for (const auto& part : relative) {
        if (part == ".." || part == "." || part.empty()) throw Error("blocked_path");
        int next = openat(current.fd, part.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0) {
            if (errno == ENOENT) return std::nullopt;
            throw Error("blocked_path");
        }
        close(current.fd);
        current.fd = next;
    }
    return read_file(current.fd, limit);
}

void fill_deferred(const fs::path& root, Inventory& inv) {
    for (const auto& path : inv.deferred) {
        auto text = read_local(root, path, 4 * 1024 * 1024);
        if (!text) throw Error("snapshot_changed");
        inv.files[path] = std::move(*text);
    }
    inv.deferred.clear();
}

void note_partial_lines(Inventory& inv) {
    for (const auto& [path, text] : inv.files) {
        if (text.empty() && std::ranges::find(inv.deferred, path) != inv.deferred.end()) continue;
        for (size_t start = 0; start < text.size();) {
            auto end = text.find('\n', start);
            if ((end == string::npos ? text.size() : end) - start > max_line) {
                ++inv.partial;
                break;
            }
            if (end == string::npos) break;
            start = end + 1;
        }
    }
}

void seal_inventory(Inventory& inv) {
    note_partial_lines(inv);
    Hash hash;
    hash.update("inventory-v1:" + inv.git_identity + ":" + std::to_string(inv.partial) + ":");
    for (const auto& [path, text] : inv.files) {
        hash.update(digest(path));
        auto cached = inv.stats.find(path);
        hash.update(cached != inv.stats.end() && !cached->second.sha256.empty() ? cached->second.sha256 : digest(text));
    }
    for (const auto& path : inv.unavailable) hash.update("excluded:" + digest(path));
    inv.snapshot = hash.finish();
}

Inventory scan(const fs::path& root, const StatCache* cache) {
    auto inv = inventory(root, nullptr, cache);
    if (inv.deferred.empty()) seal_inventory(inv);
    return inv;
}

void verify_snapshot(const fs::path& root, const Inventory& expected) {
    StatCache cache;
    cache.indexed_at_sec = expected.scanned_at_sec;
    cache.indexed_at_nsec = expected.scanned_at_nsec;
    cache.files = expected.stats;
    cache.have_index = expected.have_index_stat;
    cache.index = expected.index_stat;
    cache.staged_digest = expected.staged_digest;
    cache.git_identity = expected.git_identity;
    auto observed = inventory(root, nullptr, &cache);
    if (observed.git_identity != expected.git_identity || observed.partial_entries != expected.partial_entries ||
        observed.unavailable != expected.unavailable || observed.files.size() != expected.files.size())
        throw Error("snapshot_changed");
    for (const auto& [path, text] : expected.files) {
        auto it = observed.files.find(path);
        if (it == observed.files.end()) throw Error("snapshot_changed");
        if (!it->second.empty() || std::ranges::find(observed.deferred, path) == observed.deferred.end()) {
            if (it->second != text) throw Error("snapshot_changed");
        }
    }
}
}
