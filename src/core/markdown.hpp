#pragma once
#include "core/project.hpp"

#include <vector>

// ATX heading sections of a Markdown file. Local only: no model and no stored outline.
namespace lore {
struct MarkdownSection {
    string heading;
    int level = 0;
    int start_line = 0;
    int end_line = 0;
    int parent = -1;
};

bool markdown_path(string_view path);
// Headings in file order. Each section ends on the line before the next heading of the same or higher
// level, or at the last line. `#` lines inside fenced code blocks are skipped.
std::vector<MarkdownSection> markdown_sections(string_view text);
}
