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
    check(score_code("get_user", "unrelated", "other.py", "return 0", false) == 0,
          "zero-match code stays below the keep threshold");
    check(score_section("slice design", "Unrelated", "notes.md", "hello", true) == 0,
          "zero-match planning section stays below the keep threshold");
    check(query_terms("Get_User get_user GET_USER").size() == 1, "query terms are folded and deduplicated");
    check(mixed_query("main subsystems architecture CLI MCP index"), "orientation query is mixed");
    check(!mixed_query("get_user"), "ident query is not mixed");
    check(!mixed_query("ADR slice design"), "planning query is not mixed");
    check(entrypoint_query("CMakeLists mcp.json install-branchlore entry point"), "entry point query");
    check(!entrypoint_query("get_user"), "code query is not an entry point");
    check(!entrypoint_query("entry_count"), "entry_count is not an entry point");
    check(entrypoint_query("entry point"), "entry as a word is an entry point");
    check(entry_word_query("main entry"), "entry-word query");
    check(!entry_word_query("get_user"), "code query is not an entry-word query");
    check(query_names_file("CHANGELOG.md main entry", "CHANGELOG.md"), "basename names the file");
    check(query_names_file("src/main.cpp main", "src/main.cpp"), "path names the file");
    check(!query_names_file("core main entry", "src/core/rank.cpp"), "bare directory word does not name the file");
    check(!query_names_file("run tests", "tests/rank.cpp"), "bare tests word does not name the directory");
    check(query_names_file("src/core main entry", "src/core/rank.cpp"), "directory path names the file");
    check(query_names_file("cli/ main", "src/cli/main.cpp"), "directory written with a slash names the file");
    check(!query_names_file("myapp.py main entry", "app.py"), "basename is not a raw substring");
    check(!query_names_file("main entry", "src/main.cpp"), "entry word is not the basename");
    if (failed) return 1;
    std::cout << "24 ok\n";
    return 0;
}
