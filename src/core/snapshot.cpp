#include "core/project.hpp"
#include "adapters/git.hpp"

#include <boost/locale/utf.hpp>
#include <openssl/evp.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cstdlib>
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

void walk(const fs::path& root, const string& base, const GitScope& git, Inventory& inv) {
    auto ignore = read_local(root, base + ".gitignore", 1 << 20);
    if (ignore && ignore->find('\0') != string::npos) throw Error("invalid_ignore");
    for (const auto& entry : fs::directory_iterator(root / base)) {
        string name = entry.path().filename().string();
        string path = base + name;
        auto type = entry.symlink_status().type();
        bool dir = type == fs::file_type::directory;
        if (blocked(lower(name)) || (!dir && type != fs::file_type::regular) ||
            git.ignored(path)) {
            inv.unavailable.push_back(path);
            ++inv.excluded;
            continue;
        }
        if (!utf8(name) || path.size() > 2048) {
            ++inv.partial;
            continue;
        }
        if (dir) {
            if (fs::symlink_status(entry.path() / ".git").type() != fs::file_type::not_found) {
                inv.unavailable.push_back(path);
                ++inv.excluded;
            } else
                walk(root, path + "/", git, inv);
            continue;
        }
        constexpr size_t limit = 4 * 1024 * 1024;
        if (entry.hard_link_count() != 1) {
            inv.unavailable.push_back(path);
            ++inv.excluded;
            continue;
        }
        if (entry.file_size() > limit) {
            ++inv.partial;
            continue;
        }
        auto text = read_local(root, path, limit);
        if (!text) throw Error("snapshot_changed");
        if (text->find('\0') != string::npos || !utf8(*text) ||
            text->find("PRIVATE KEY-----") != string::npos) {
            inv.unavailable.push_back(path);
            ++inv.excluded;
            continue;
        }
        for (size_t start = 0; start < text->size();) {
            auto end = text->find('\n', start);
            if ((end == string::npos ? text->size() : end) - start > max_line) {
                ++inv.partial;
                break;
            }
            if (end == string::npos) break;
            start = end + 1;
        }
        inv.files.emplace(path, std::move(*text));
    }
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
    struct Descriptor {
        int fd;
        ~Descriptor() { if (fd >= 0) close(fd); }
    } current{open(root.c_str(), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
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
    struct stat st{};
    if (fstat(current.fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1)
        throw Error("blocked_path");
    if (st.st_size < 0 || static_cast<size_t>(st.st_size) > limit) throw Error("file_limit");
    string result(static_cast<size_t>(st.st_size), '\0');
    size_t offset = 0;
    while (offset < result.size()) {
        auto n = read(current.fd, result.data() + offset, result.size() - offset);
        if (n <= 0) throw Error("snapshot_changed");
        offset += n;
    }
    char extra;
    if (read(current.fd, &extra, 1) != 0) throw Error("snapshot_changed");
    return result;
}

Inventory scan(const fs::path& root) {
    Inventory inv;
    GitScope git(root);
    inv.git = !git.identity.empty();
    inv.lineage = inv.git ? git.lineage : "files";
    walk(root, "", git, inv);
    Hash hash;
    hash.update("inventory-v1:" + git.identity + ":" + std::to_string(inv.partial) + ":");
    for (const auto& [path, text] : inv.files) {
        hash.update(digest(path));
        hash.update(digest(text));
    }
    std::sort(inv.unavailable.begin(),inv.unavailable.end());
    for (const auto& path : inv.unavailable) hash.update("excluded:" + digest(path));
    inv.snapshot = hash.finish();
    return inv;
}
}
