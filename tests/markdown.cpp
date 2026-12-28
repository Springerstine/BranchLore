#include "core/markdown.hpp"

#include <iostream>

using namespace lore;

int main() {
    int failures = 0;
    auto expect = [&](bool ok, const char* what) {
        std::cout << (ok ? "ok: " : "FAILED: ") << what << '\n';
        failures += !ok;
    };
    expect(markdown_path("docs/adr.md") && markdown_path("NOTE.MARKDOWN") && !markdown_path("notes.txt"),
           "only .md and .markdown are Markdown");
    const string text =
        "# Title\n"
        "intro\n"
        "## Nested\n"
        "body\n"
        "```\n"
        "# not a heading\n"
        "```\n"
        "~~~\n"
        "## also not\n"
        "~~~\n"
        "## Next\n"
        "end\n";
    const auto sections = markdown_sections(text);
    expect(sections.size() == 3, "fenced hashes are not headings");
    expect(sections[0].heading == "Title" && sections[0].level == 1 && sections[0].start_line == 1 &&
               sections[0].end_line == 12,
           "top section runs until the next same-level heading or EOF");
    expect(sections[1].heading == "Nested" && sections[1].level == 2 && sections[1].start_line == 3 &&
               sections[1].end_line == 10 && sections[1].parent == 0,
           "nested section ends before the next heading of the same level");
    expect(sections[2].heading == "Next" && sections[2].start_line == 11 && sections[2].end_line == 12 &&
               sections[2].parent == 0,
           "later sibling starts its own section");
    const auto closed = markdown_sections("# One\ntext\n# Two\n");
    expect(closed.size() == 2 && closed[0].end_line == 2 && closed[1].start_line == 3, "same-level heading closes the previous");
    return failures ? 1 : 0;
}
