#include "core/task_context.hpp"

#include <iostream>

namespace {
int failed = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::cerr << what << '\n';
        ++failed;
    }
}
}

int main() {
    using namespace lore;
    check(planning_query("slice 2 design"), "planning terms");
    check(!planning_query("get_user"), "code query is not planning");
    check(score_code("get_user", "get_user", "app.py", "return 1", false) >
              score_section("get_user", "Store retries", "docs/adr.md", "retry", false),
          "pure code query prefers the definition");
    check(score_section("ADR slice design", "Decision", "docs/adr.md", "bounded retry", true) >
              score_code("ADR slice design", "retry", "app.py", "retry", true),
          "planning query prefers the ADR section");
    if (failed) return 1;
    std::cout << "4 ok\n";
    return 0;
}
