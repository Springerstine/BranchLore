#include "core/fuzzy.hpp"

#include <iostream>

using namespace lore;

int main() {
    int failures = 0;
    auto expect = [&](bool ok, const char* what) {
        std::cout << (ok ? "ok: " : "FAILED: ") << what << '\n';
        failures += !ok;
    };
    expect(fuzzy_rank("get_user", "get_user") == FuzzyRank::none, "exact names are not fuzzy");
    expect(fuzzy_rank("GET_USER", "get_user") == FuzzyRank::case_exact, "case-insensitive exact match");
    expect(fuzzy_rank("get", "get_user") == FuzzyRank::prefix, "prefix match");
    expect(fuzzy_rank("getUser", "get_user") == FuzzyRank::token, "camelCase matches snake_case");
    expect(fuzzy_rank("get_user", "getUser") == FuzzyRank::token, "snake_case matches camelCase");
    expect(fuzzy_rank("user", "get_user") == FuzzyRank::token, "one snake token matches");
    expect(fuzzy_rank("User", "fetchUser") == FuzzyRank::token, "one camel token matches");
    expect(fuzzy_rank("ser", "get_user") == FuzzyRank::substring, "substring match");
    expect(fuzzy_rank("zzzz", "get_user") == FuzzyRank::none, "unrelated names do not match");
    expect(fuzzy_symbol_rank("Store.getUser", "get_user") == FuzzyRank::token, "qualified query uses the last name");
    std::vector<FuzzyHit> hits{
        {"beta", "b.py", 4, 6, "function", FuzzyRank::prefix},
        {"alpha", "b.py", 2, 3, "function", FuzzyRank::prefix},
        {"alpha", "a.py", 9, 10, "function", FuzzyRank::prefix},
        {"alpha", "a.py", 1, 2, "function", FuzzyRank::case_exact},
    };
    sort_fuzzy(hits);
    expect(hits[0].name == "alpha" && hits[0].path == "a.py" && hits[0].line == 1, "case-exact ranks first");
    expect(hits[1].name == "alpha" && hits[1].path == "a.py" && hits[1].line == 9, "ties break by path then line");
    expect(hits[2].name == "alpha" && hits[2].path == "b.py", "ties break by path");
    expect(hits[3].name == "beta", "ties break by name");
    return failures ? 1 : 0;
}
