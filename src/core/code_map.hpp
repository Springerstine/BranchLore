#pragma once
#include "adapters/outline.hpp"
#include "adapters/structure.hpp"

#include <set>
#include <tuple>
#include <unordered_map>

// The definitions and calls of a project across files and languages.
namespace lore {
struct CodeFile {
    string_view path, language;
    const string* text = nullptr;
    Outline outline;
    bool parsed = false;             // Whether the calls in the outline are those of a parser, which do not say where the arguments start.
    std::vector<Call> written = {};  // Then these are the ones that were found without it.
    const std::vector<Call>& with_arguments() const { return parsed ? written : outline.calls; }
};

// A definition, or the top level of a file when `item` is -1.
struct Place {
    int file = -1, item = -1;
    auto operator<=>(const Place&) const = default;
};

// One call, and the definitions that it can mean.
struct Reference {
    Place from;
    int line = 0;
    string_view name;
    bool parsed = false;    // Whether a parser found the call.
    std::vector<Place> targets;
    // Why the targets are these. Only "approved_import" is certain. Everything else is a match by name.
    string_view reason;
    bool certain() const { return reason == "approved_import"; }
};

class CodeMap {
    std::vector<CodeFile> all;
    std::unordered_map<string_view, std::vector<Place>> named;
    std::unordered_map<string_view, std::vector<std::pair<int, int>>> called;
    // Imported calls by path, line and name, with the path and line that each one means. The paths are those of the
    // inventory. The names are copies, because the bindings can be gone before the map is.
    std::map<std::tuple<string_view, int, string>, std::pair<string_view, int>, std::less<>> approved;
    mutable size_t comparisons = 20'000'000;       // Definitions that calls may still be compared with.
    std::set<string_view> unseen;       // Languages with source that was not read in full, or "" when it can be any.
    Reference refer(int file, int call) const;
public:
    mutable std::set<string_view> gaps;

    // Reads every source file, or only those that contain `word`. There is a limit, but it never leaves out `needed`.
    // The map and all that it returns view the texts of the inventory, which must exist longer. It keeps nothing of the bindings.
    CodeMap(const Inventory&, Database&, const Bindings&, string_view word = {}, string_view needed = {});
    CodeMap(const Inventory&&, Database&, const Bindings&, string_view = {}, string_view = {}) = delete;
    CodeMap(const CodeMap&) = delete;
    const std::vector<CodeFile>& files() const { return all; }
    const CodeFile& file(Place place) const { return all[static_cast<size_t>(place.file)]; }
    const Definition* definition(Place place) const {
        return place.item < 0 ? nullptr : &file(place).outline.definitions[static_cast<size_t>(place.item)];
    }
    // The definitions with this name, which may name what is around it as in Type.method or Type::method.
    std::vector<Place> find(string_view symbol, string_view path = {}) const;
    // Whether a name that was not found can still be in what was not read, of this file or of all.
    bool unread(string_view path = {}) const;
    // Whether every source file of this language in the project was read in full. Ignored and hidden files, dependencies
    // and build output are not part of the project.
    bool all_read(string_view language) const { return !unseen.contains("") && !unseen.contains(language); }
    std::vector<Reference> callers(Place) const;
    std::vector<Reference> callees(Place) const;
};

// Pieces of an answer that is no longer than its budget, with the newline at its end.
json::object begin_packet(const Inventory&, int64_t budget);
bool fits(const json::object& packet, int64_t budget);
// Adds a list that has room only for the number of its items, and then as many of its items as fit.
void reserve(json::object& packet, string_view key, size_t count);
void fill(json::object& packet, string_view key, json::array items, size_t total, int64_t budget);
string signature(const CodeFile&, const Definition&);
json::object describe(const CodeFile&, const Definition&);
// Keeps the definitions with this name. Leaves out declarations and `impl` blocks if there is something better.
std::vector<int> matching(const Outline&, string_view symbol);
json::object slice(Database&, const Inventory&, const json::object& args);
}
