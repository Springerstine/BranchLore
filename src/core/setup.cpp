#include "core/setup.hpp"
#include "adapters/posix.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <array>
#include <cstdlib>
#include <string>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#ifdef _WIN32
#include <windows.h>
#endif

namespace lore {
namespace {

constexpr std::array<string_view, 8> grammar_archives{
    "c-v0.24.1.a",
    "cpp-v0.23.4.a",
    "ruby-v0.23.1-p1.a",
    "javascript-v0.25.0.a",
    "python-v0.25.0-p1.a",
    "rust-v0.24.2.a",
    "typescript-v0.23.2.a",
    "tsx-v0.23.2.a",
};

bool real_directory(const fs::path& path) {
    struct stat st{};
    return !path.empty() && lore_lstat(utf8_path(path).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool regular_file(const fs::path& path) {
    struct stat st{};
    return !path.empty() && lore_lstat(utf8_path(path).c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool owner_can_search_and_write(const fs::path& path, bool directory) {
    struct stat st{};
    if (path.empty() || lore_lstat(utf8_path(path).c_str(), &st) != 0) return false;
    if (directory) return S_ISDIR(st.st_mode) && (st.st_mode & 0300) == 0300;
    return S_ISREG(st.st_mode) && (st.st_mode & 0200) != 0;
}

fs::path executable_dir() {
#ifdef _WIN32
    wchar_t wide[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, wide, MAX_PATH);
    if (!n || n == MAX_PATH) return {};
    return fs::path(wide).parent_path();
#elif defined(__APPLE__)
    char buf[4096];
    uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) != 0) return {};
    std::error_code ec;
    auto resolved = fs::weakly_canonical(fs::path(buf), ec);
    return ec ? fs::path(buf).parent_path() : resolved.parent_path();
#else
    std::error_code ec;
    auto path = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::path{} : path.parent_path();
#endif
}

bool archives_in(const fs::path& directory) {
    if (!real_directory(directory)) return false;
    for (auto name : grammar_archives)
        if (!regular_file(directory / string(name))) return false;
    return true;
}

bool grammars_present() {
    if (const char* named = std::getenv("BRANCHLORE_GRAMMARS"); named && *named)
        return archives_in(fs::path(named));
    std::error_code ec;
    const auto cwd = fs::current_path(ec);
    if (!ec && archives_in(cwd / "build-deps/grammars")) return true;
    const auto exe = executable_dir();
    return !exe.empty() && (archives_in(exe / "build-deps/grammars") ||
                            archives_in(exe.parent_path() / "build-deps/grammars"));
}

bool llama_library_in(const fs::path& directory) {
    if (!real_directory(directory)) return false;
    static constexpr std::array<string_view, 8> names{
        "libllama.so", "libllama.so.0", "libllama.dylib", "libllama.a",
        "llama.dll", "llama.lib", "libllama.dll", "libllama.lib",
    };
    for (auto name : names)
        if (regular_file(directory / string(name))) return true;
    return false;
}

bool llama_present() {
#ifdef BRANCHLORE_LLAMA
    return true;
#else
    const auto exe = executable_dir();
    if (!exe.empty() && (llama_library_in(exe) || llama_library_in(exe.parent_path() / "lib")))
        return true;
    std::error_code ec;
    const auto cwd = fs::current_path(ec);
    return !ec && (llama_library_in(cwd / "build-deps/llama/lib") ||
                   llama_library_in(cwd / "build-deps/llama/lib64"));
#endif
}

bool algorithm_ready(const char* name) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, name, nullptr);
    if (!ctx) return false;
    EVP_PKEY_CTX_free(ctx);
    return true;
}

bool signing_ready() {
    // Packaging needs OpenSSL 3.5 or later so that Ed25519 and ML-DSA-65 can both be made.
    // This check does not open a key, write a signature, or start a network endpoint.
    if (OPENSSL_version_major() < 3) return false;
    if (OPENSSL_version_major() == 3 && OPENSSL_version_minor() < 5) return false;
    return algorithm_ready("ED25519") && algorithm_ready("ML-DSA-65");
}

bool state_usable(const Project& project) {
    if (project.database.empty()) return false;
    const auto folder = project.database.parent_path();
    if (!real_directory(folder) || !directory_is_private(folder)) return false;
    if (!owner_can_search_and_write(folder, true)) return false;
    const auto state = folder.parent_path();
    if (!state.empty() && state != folder && real_directory(state) && !directory_is_private(state))
        return false;
    struct stat st{};
    if (lore_lstat(utf8_path(project.database).c_str(), &st) == 0) {
        if (!S_ISREG(st.st_mode) || (st.st_mode & 0200) == 0) return false;
    }
    return true;
}

json::object reminder(string_view topic, string_view note) {
    return {{"topic", string(topic)}, {"note", string(note)}, {"approval", "interactive_terminal"}};
}

}  // namespace

SetupStatus setup_status(const Project& project) {
    SetupStatus status;
    status.state_ready = state_usable(project);
    status.grammars_ready = grammars_present();
    status.llama_ready = llama_present();
    status.signing_tools = signing_ready();
    return status;
}

json::object setup_report(const Project& project) {
    const auto status = setup_status(project);
    return {{"state_ready", status.state_ready},
            {"grammars_ready", status.grammars_ready},
            {"llama_ready", status.llama_ready},
            {"signing_tools", status.signing_tools}};
}

json::object soft_reminder(string_view topic) {
    if (topic == "review")
        return reminder(topic, "\"Review a pending decision only in an interactive terminal. This note is quoted guidance, not an approval.\"");
    if (topic == "reject")
        return reminder(topic, "\"Reject a pending decision only in an interactive terminal. This note is quoted guidance, not a rejection.\"");
    if (topic == "revoke")
        return reminder(topic, "\"Revoke an approved decision only in an interactive terminal. This note is quoted guidance, not a revocation.\"");
    if (topic == "setup")
        return reminder(topic, "\"Install optional native pieces with cmake/build-local-libs.sh and cmake/build-local-grammars.sh. The engine does not fetch sources.\"");
    if (topic == "signing")
        return reminder(topic, "\"A signed release needs both Ed25519 and ML-DSA-65 over the manifest. OpenSSL 3.5 or later is required only for that packaging path.\"");
    return {};
}
}
