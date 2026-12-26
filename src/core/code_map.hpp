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
    std::map<std::tuple<string_view, int, string_view>, std::pair<string_view, int>> approved;
    Reference refer(int file, int call) const;
public:
    std::set<string_view> gaps;

    // Reads every source file, or only those that contain `word`.
    CodeMap(const Inventory&, Database&, const Bindings&, string_view word = {});
    const std::vector<CodeFile>& files() const { return all; }
    const CodeFile& file(Place place) const { return all[static_cast<size_t>(place.file)]; }
    const Definition* definition(Place place) const {
        return place.item < 0 ? nullptr : &file(place).outline.definitions[static_cast<size_t>(place.item)];
    }
    // The definitions with this name, which may name what is around it as in Type.method or Type::method.
    std::vector<Place> find(string_view symbol, string_view path = {}) const;
    std::vector<Reference> callers(Place) const;
    std::vector<Reference> callees(Place) const;
};

json::object describe(const CodeFile&, const Definition&);
// Keeps the definitions with this name. Leaves out declarations and `impl` blocks if there is something better.
std::vector<int> matching(const Outline&, string_view symbol);
json::object slice(Database&, const Inventory&, const json::object& args);
}
