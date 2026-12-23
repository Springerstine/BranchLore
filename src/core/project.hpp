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

// SHA-256 by path of content that passed the secret and content checks under the current rules.
struct PassedChecks {
    string project;
    std::map<string, string> hashes;
    // False when nothing stored can be used, so the next store starts over.
    bool current = false;
};

// Scans are given only a root. While an offer lives, scans of its project on the same thread may
// use these hashes, so the open Database owns one and nothing outlives its transaction.
class ChecksOffer {
    const PassedChecks* previous;
public:
    explicit ChecksOffer(const PassedChecks&);
    ~ChecksOffer();
    ChecksOffer(const ChecksOffer&) = delete;
    ChecksOffer& operator=(const ChecksOffer&) = delete;
};

struct Inventory {
    string snapshot;
    string lineage, git_identity;
    bool git = false;
    size_t excluded = 0, partial = 0, partial_entries = 0;
    std::map<string, string> files;
    std::vector<string> unavailable;
    // SHA-256 of every eligible file, from the same bytes as `files`.
    std::map<string, string> hashes;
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
// Identifies the source that decides which content is eligible.
string content_rules();
Inventory scan(const fs::path& root);
void verify_snapshot(const fs::path& root, const Inventory& expected);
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
