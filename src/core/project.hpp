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

struct FileStat {
    uint64_t dev = 0, ino = 0, size = 0;
    int64_t mtime_sec = 0, mtime_nsec = 0, ctime_sec = 0, ctime_nsec = 0;
    string sha256;
};

struct StatCache {
    int64_t indexed_at_sec = 0, indexed_at_nsec = 0;
    std::map<string, FileStat> files;
    bool have_index = false;
    FileStat index;
    string git_identity;
    string staged_digest;
};

struct Inventory {
    string snapshot;
    string lineage, git_identity;
    bool git = false;
    size_t excluded = 0, partial = 0, partial_entries = 0;
    std::map<string, string> files;
    std::vector<string> unavailable;
    std::map<string, FileStat> stats;
    std::vector<string> deferred;
    int64_t scanned_at_sec = 0, scanned_at_nsec = 0;
    FileStat index_stat;
    bool have_index_stat = false;
    string staged_digest;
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
Inventory scan(const fs::path& root, const StatCache* cache = nullptr);
void verify_snapshot(const fs::path& root, const Inventory& expected);
void fill_deferred(const fs::path& root, Inventory& inv);
void note_partial_lines(Inventory& inv);
void seal_inventory(Inventory& inv);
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
