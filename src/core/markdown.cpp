#include "core/markdown.hpp"
#include "adapters/outline.hpp"

#include <algorithm>

namespace lore {
namespace {
string_view trim(string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.remove_suffix(1);
    return text;
}

size_t run_of(string_view line, size_t at, char mark) {
    size_t n = 0;
    while (at + n < line.size() && line[at + n] == mark) ++n;
    return n;
}

int line_count(string_view text) {
    if (text.empty()) return 0;
    return static_cast<int>(line_starts(text).size());
}
}

bool markdown_path(string_view path) {
    const auto slash = path.rfind('/');
    const auto file = path.substr(slash == string_view::npos ? 0 : slash + 1);
    const auto dot = file.rfind('.');
    if (dot == string_view::npos || !dot) return false;
    const auto ext = lower(string(file.substr(dot)));
    return ext == ".md" || ext == ".markdown";
}

std::vector<MarkdownSection> markdown_sections(string_view text) {
    std::vector<MarkdownSection> out;
    const auto starts = line_starts(text);
    const int lines = line_count(text);
    char fence = 0;
    size_t fence_len = 0;
    for (int number = 1; number <= lines; ++number) {
        const auto begin = starts[static_cast<size_t>(number) - 1];
        const auto end = static_cast<size_t>(number) < starts.size() ? starts[static_cast<size_t>(number)] : text.size();
        auto line = text.substr(begin, end - begin);
        if (line.ends_with('\n')) line.remove_suffix(1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        size_t indent = 0, column = 0;
        while (indent < line.size() && column < 4) {
            if (line[indent] == ' ') {
                ++column;
                ++indent;
            } else if (line[indent] == '\t') {
                column = 4;
                ++indent;
                break;
            } else break;
        }
        if (column >= 4) continue;
        const auto body = line.substr(indent);
        if (body.empty()) continue;
        if (body[0] == '`' || body[0] == '~') {
            const auto marks = run_of(body, 0, body[0]);
            const bool close = fence && body[0] == fence && marks >= fence_len &&
                               trim(body.substr(marks)).empty();
            const bool open = !fence && marks >= 3 && (body[0] == '~' || body.find('`', marks) == string_view::npos);
            if (close) {
                fence = 0;
                fence_len = 0;
                continue;
            }
            if (open) {
                fence = body[0];
                fence_len = marks;
                continue;
            }
        }
        if (fence) continue;
        if (body[0] != '#') continue;
        const auto hashes = run_of(body, 0, '#');
        if (hashes < 1 || hashes > 6) continue;
        if (hashes < body.size() && body[hashes] != ' ' && body[hashes] != '\t') continue;
        auto title = trim(body.substr(hashes));
        size_t close = title.size();
        while (close && title[close - 1] == '#') --close;
        if (close < title.size() && (close == 0 || title[close - 1] == ' ' || title[close - 1] == '\t'))
            title = trim(title.substr(0, close));
        MarkdownSection section;
        section.heading = string(title);
        section.level = static_cast<int>(hashes);
        section.start_line = number;
        section.end_line = lines;
        out.push_back(std::move(section));
    }
    std::vector<int> open;
    for (size_t i = 0; i < out.size(); ++i) {
        while (!open.empty() && out[static_cast<size_t>(open.back())].level >= out[i].level) {
            out[static_cast<size_t>(open.back())].end_line = out[i].start_line - 1;
            open.pop_back();
        }
        out[i].parent = open.empty() ? -1 : open.back();
        open.push_back(static_cast<int>(i));
    }
    return out;
}
}
