#pragma once
#include "core/project.hpp"

#include <vector>

// Deterministic ranking of names that are not an exact match.
namespace lore {
enum class FuzzyRank { none = 4, case_exact = 0, prefix = 1, token = 2, substring = 3 };

struct FuzzyHit {
    string name;
    string path;
    int line = 0;
    int end_line = 0;
    string kind;
    FuzzyRank rank = FuzzyRank::none;
};

// Byte-exact names are not fuzzy. Case-only differences rank first.
FuzzyRank fuzzy_rank(string_view query, string_view name);
// Same ranks, and a qualified query also scores against its last identifier.
FuzzyRank fuzzy_symbol_rank(string_view query, string_view name);
void sort_fuzzy(std::vector<FuzzyHit>& hits);
class CodeMap;
std::vector<FuzzyHit> fuzzy_symbols(const CodeMap&, string_view query, string_view path = {});
}
