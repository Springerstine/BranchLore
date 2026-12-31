#pragma once

#include <boost/json.hpp>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace lore {
namespace fs = std::filesystem;
namespace json = boost::json;
using std::string;
using std::string_view;
using Error = std::runtime_error;
struct ModelError : Error { using Error::Error; };

struct Project {
    fs::path root, database, model;
    bool graph = false, contrast = false, delta = false, memory = true, traces = false, changes = false;
    bool task_map = false, architecture = false;
    int impact_hops = 1;
    string retrieval = "hybrid";
    bool compact = false, grouped = false;
    // MCP search pages ranked rows. CLI compact context stays unpaged.
    bool search_page = false;
    // Default MCP advertises five tools. --mcp-full restores the earlier tool list.
    bool mcp_full = false;
    // Only the status command sets this: agents must not be pointed at files that may hold credentials.
    bool list_excluded = false;
};

// UTF-8 bytes of a path. SQLite, libgit2 and the Windows adapters all take UTF-8.
inline string utf8_path(const fs::path& path) {
    const auto text = path.u8string();
    return string(text.begin(), text.end());
}
inline const char* home_directory() {
    if (const char* home = std::getenv("HOME"); home && *home) return home;
#ifdef _WIN32
    if (const char* profile = std::getenv("USERPROFILE"); profile && *profile) return profile;
#endif
    return nullptr;
}

// Non-sensitive record of a file that failed the secret or content checks.
// The bytes themselves are never stored.
struct ExcludedCheck {
    string sha256;
    string reason;
    string rule;
    size_t line = 0;
    string rules;
};

// SHA-256 by path of content that passed the secret and content checks under the current rules.
struct PassedChecks {
    // digest() of the root these belong to.
    string project;
    std::map<string, string> hashes;
    // False when nothing stored can be used, so the next store starts over.
    bool current = false;
    // Previously excluded files, keyed by path. Used only when the fresh SHA-256 and rules hash match.
    std::map<string, ExcludedCheck> excluded;
};

// An entry that is not in the index, or not all of it, and why.
struct Exclusion {
    string path;
    string_view reason, rule;   // A rule is only given for a secret.
    size_t line = 0;            // Where the secret or the first skipped line starts, or 0.
    bool directory = false;
};

struct Inventory {
    string snapshot;
    string lineage, git_identity;
    fs::path root;
    bool git = false;
    size_t excluded = 0, partial = 0, partial_entries = 0;
    std::map<string, string> files;
    std::vector<string> unavailable;
    // One for each entry that `excluded` and `partial` count.
    std::vector<Exclusion> exclusions;
    // SHA-256 of every eligible file, from the same bytes as `files`.
    std::map<string, string> hashes;
    // Content-filter exclusions from this scan, with the SHA-256 of the bytes that were read.
    std::map<string, ExcludedCheck> excluded_checks;
};

constexpr size_t max_line = 4096;
constexpr int max_budget = 1048576;
constexpr int max_handles = 32;
constexpr int compact_budget = 4096;
constexpr int max_around = 4;
// MCP search page: min(4096, max(512, indexed_bytes / 512)).
// 512 is one part in 512 of the indexed repo. The floor keeps unit-test fixtures pageable.
// Repos above 4096 * 512 bytes stay at the 4096-byte cap.
constexpr int search_page_floor = 512;
constexpr int search_page_divisor = 512;

struct Span {
    // Views of the inventory, or of Index::storage for a row read back from the database.
    string_view path, text;
    string handle;
    int line = 0;
    std::vector<float> vector;
    // The inventory text that `text` views, or null when the row still has to be compared with it.
    const string* source = nullptr;
};

// Visits every line that is indexed, as (number, text): not blank, and at most max_line bytes.
template<class Visit>
void each_line(string_view text, Visit visit) {
    for (int number = 1; !text.empty(); ++number) {
        auto end = text.find('\n');
        auto line = text.substr(0, end);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.size() <= max_line && line.find_first_not_of(" \t") != string_view::npos) visit(number, line);
        if (end == string_view::npos) break;
        text.remove_prefix(end + 1);
    }
}

Project bind(fs::path root, fs::path state, fs::path model);
// Same paths as bind(), without creating or requiring a private state directory.
Project locate(fs::path root, fs::path state, fs::path model);
bool utf8(string_view text);
string digest(string_view data);
string digest_file(const fs::path& path);
string lower(string text);
// The size of a value once json::serialize has written it.
size_t json_size(string_view text);
size_t json_size(const json::value& value);
size_t json_size(const json::object& value);
// Identifies the source that decides which content is eligible.
string content_rules();
// `passed` is read only during the call, and ignored if it is null, not current or for another root.
// It has no default, so a caller that wants every check to run has to say so.
Inventory scan(const fs::path& root, const PassedChecks* passed);
void verify_snapshot(const fs::path& root, const Inventory& expected);
std::optional<string> read_local(const fs::path& root, const fs::path& relative, size_t limit);
// Redacted allowlisted tool-config files. Hidden folders stay unindexed.
std::map<string, string> load_safe_config(const fs::path& root);

class Embeddings {
    struct Model;
    std::unique_ptr<Model> model;
public:
    string reason, key;
    explicit Embeddings(const fs::path& path);
    ~Embeddings();
    Embeddings(Embeddings&&) noexcept;
    Embeddings& operator=(Embeddings&&) noexcept;
    std::vector<float> encode(const string& text, bool query);
    std::vector<std::vector<float>> encode_many(const std::vector<string>& texts, bool query);
    // One loaded model per process. Re-hash only when the file identity changes.
    static Embeddings& shared(const fs::path& path);
};

struct Index {
    string project, generation;
    int changed = 0;
    std::vector<string> lexical;
    // Loading literal links must not invalidate pointers to already ranked spans.
    std::deque<Span> spans;
    std::deque<string> storage;
};

// Where refresh() takes the spans from. Vectors and handles exist only in the database.
enum class Spans { none, source, stored };

class Database;
Index refresh(Database&, const Inventory&, Embeddings&, const string& match, const string& prefix, Spans load);
json::object run(const Project&, string_view op, const json::object& args);
void serve(const Project&);
}
