#pragma once

#include <boost/json.hpp>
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
    bool graph = false, contrast = false, delta = false, memory = true, traces = false;
    string retrieval = "hybrid";
};

struct Inventory {
    string snapshot;
    string lineage;
    bool git = false;
    size_t excluded = 0, partial = 0;
    std::map<string, string> files;
    std::vector<string> unavailable;
};

constexpr size_t max_line = 4096;
constexpr int max_budget = 1048576;
constexpr int max_handles = 32;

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
Inventory scan(const fs::path& root);
std::optional<string> read_local(const fs::path& root, const fs::path& relative, size_t limit);

class Embeddings {
    struct Model;
    std::unique_ptr<Model> model;
public:
    string reason, key;
    explicit Embeddings(const fs::path& path);
    ~Embeddings();
    std::vector<float> encode(const string& text, bool query);
};

struct Index {
    string project, generation;
    int changed = 0;
    std::vector<string> lexical;
    std::vector<Span> spans;
};

class Database;
Index refresh(Database&, const Inventory&, Embeddings&, const string& match);
json::object run(const Project&, string_view op, const json::object& args);
void serve(const Project&);
}
