#pragma once

#include <boost/json.hpp>
#include <cstdint>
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
};

struct Instant {
    int64_t sec = 0, nsec = 0;
    auto operator<=>(const Instant&) const = default;
};

struct FileStat {
    uint64_t dev = 0, ino = 0, size = 0;
    Instant mtime, ctime;
    bool operator==(const FileStat&) const = default;
};

// What a full read of an eligible file established, and when that read began.
struct Reading {
    FileStat stat;
    Instant indexed;
    string sha256;
};

struct StatCache {
    struct Row { Reading reading; string text; };
    std::map<string, Row> files;
    // Set when nothing stored may be reused, so the next save replaces every row.
    bool replace = false;
};

struct ReadCounts { size_t hits = 0, reads = 0, racy = 0; };

struct Inventory {
    string snapshot;
    string lineage, git_identity;
    bool git = false;
    size_t excluded = 0, partial = 0, partial_entries = 0;
    std::map<string, string> files;
    std::vector<string> unavailable;
    // Recorded only while the stat cache is on, and only if the file held still while it was read.
    std::map<string, Reading> readings;
    ReadCounts counts;
};

constexpr size_t max_line = 4096;
constexpr int max_budget = 1048576;
constexpr int max_handles = 32;
constexpr int compact_budget = 4096;
constexpr int max_around = 4;

struct Span {
    string path, text, handle;
    int line;
    std::vector<float> vector;
};

Project bind(fs::path root, fs::path state, fs::path model);
bool utf8(string_view text);
string digest(string_view data);
string digest_file(const fs::path& path);
string lower(string text);
// A null cache reads and checks every byte. Otherwise text is moved out of rows that are reused.
Inventory scan(const fs::path& root, StatCache* cache);
ReadCounts verify_snapshot(const fs::path& root, const Inventory& expected);
// True when a later same-size rewrite could not have left these timestamps unchanged.
bool settled(const Reading&);
// Changes whenever the source that decides eligibility or its limits changes.
string stat_policy();
std::optional<string> read_local(const fs::path& root, const fs::path& relative, size_t limit);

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
};

class Database;
Index refresh(Database&, const Inventory&, Embeddings&, const string& match, const string& prefix, bool defer_spans);
json::object run(const Project&, string_view op, const json::object& args);
void serve(const Project&);
}
