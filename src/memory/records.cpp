#include "adapters/outline.hpp"
#include "memory/memory.hpp"

#include <algorithm>
#include <cstring>
#include <set>

// Links the design documents of a repository to the code that a question found, so that an answer can say why the code
// is as it is. A document is only ever quoted. It is not a decision that was approved here, and not an instruction.
namespace lore {
using json::array;
using json::object;

namespace {
constexpr size_t most_records = 3, most_targets = 24, most_cited = 8;
constexpr size_t most_text = 400;       // Bytes quoted from one document.
constexpr size_t most_read = 8 << 20;   // Bytes of documents read for one answer.

constexpr char fold(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

enum class Sort { none, document, decision };

bool prose(string_view path) {
    const auto dot = path.rfind('.');
    if (dot == string_view::npos) return false;
    const auto type = path.substr(dot);
    return type == ".md" || type == ".mdx" || type == ".markdown" || type == ".rst" || type == ".adoc" || type == ".txt";
}

// A decision by the name of its folder or file, or any other text under docs/.
Sort sort_of(string_view path) {
    if (!prose(path)) return Sort::none;
    bool documents = false;
    for (auto rest = path; !rest.empty();) {
        const auto end = rest.find('/');
        const auto part = lower(string(rest.substr(0, end)));
        const bool folder = end != string_view::npos;
        static const std::set<string, std::less<>> decisions{"adr", "adrs", "decision", "decisions", "decision-records",
            "decision_records", "rfc", "rfcs", "design", "designs", "design-docs", "proposals", "gates", "review-gates"};
        if (folder && decisions.contains(part)) return Sort::decision;
        if (folder && (part == "docs" || part == "doc" || part == "documentation")) documents = true;
        if (!folder) {
            for (string_view mark : {"adr-", "adr_", "rfc-", "rfc_", "decision", "review-gate", "review_gate"})
                if (part.starts_with(mark)) return Sort::decision;
            const auto stem = part.substr(0, part.rfind('.'));
            if (stem == "design" || stem == "architecture") return Sort::decision;
            break;
        }
        rest.remove_prefix(end + 1);
    }
    return documents ? Sort::document : Sort::none;
}

struct Target {
    string text;
    bool path;
    int weight;
};

// Whether a name is specific enough to mean one thing: two words written as one.
bool distinctive(string_view name) {
    if (name.size() < 5 || name.size() > 128) return false;
    for (size_t i = 1; i + 1 < name.size(); ++i) {
        const bool upper = name[i] >= 'A' && name[i] <= 'Z', before = name[i - 1] >= 'a' && name[i - 1] <= 'z';
        if ((name[i] == '_' && name[i - 1] != '_' && name[i + 1] != '_') || (upper && before)) return true;
    }
    return false;
}

std::vector<Target> targets(const string& task, const std::vector<const Span*>& spans) {
    std::vector<Target> all;
    std::set<string, std::less<>> known;
    auto add = [&](string_view text, bool path, int weight) {
        if (all.size() < most_targets && known.insert(string(text)).second) all.push_back({string(text), path, weight});
    };
    auto names = [&](string_view text) {
        for (size_t i = 0; i < text.size();) {
            if (!name_character(text[i])) { ++i; continue; }
            const auto start = i;
            while (i < text.size() && name_character(text[i])) ++i;
            if (auto name = text.substr(start, i - start); distinctive(name)) add(name, false, 2);
        }
    };
    names(task);
    std::set<string_view> cited;
    for (size_t i = 0; i < std::min(spans.size(), most_cited); ++i) {
        const auto path = spans[i]->path;
        if (prose(path)) continue;
        if (!source_language(path).empty() && cited.insert(path).second) {
            add(path, true, 3);
            // A folder says less, and one at the top says nothing.
            const auto folder = path.substr(0, path.rfind('/') == string_view::npos ? 0 : path.rfind('/') + 1);
            if (std::ranges::count(folder, '/') > 1) add(folder, true, 1);
        }
        names(spans[i]->text);
    }
    return all;
}

size_t mention(const string& text, const Target& target, size_t from = 0) {
    auto part = [&](char c) { return name_character(c) || (target.path && (c == '/' || c == '-')); };
    while (from < text.size()) {
        const auto* found = static_cast<const char*>(memmem(text.data() + from, text.size() - from, target.text.data(), target.text.size()));
        if (!found) return string::npos;
        const auto at = static_cast<size_t>(found - text.data()), end = at + target.text.size();
        const bool folder = target.text.ends_with('/');
        const bool starts = !at || !part(text[at - 1]) ||
                            (target.path && text[at - 1] == '/' && (at < 2 || text[at - 2] == '.' || !part(text[at - 2])));
        const bool ends = end == text.size() || folder ||
                          (!part(text[end]) && !(target.path && text[end] == '.' && end + 1 < text.size() && name_character(text[end + 1])));
        if (starts && ends) return at;
        from = at + 1;
    }
    return string::npos;
}

string_view trimmed(string_view text, string_view set = " \t\r#*_:|=-") {
    const auto begin = text.find_first_not_of(set);
    if (begin == string_view::npos) return {};
    return text.substr(begin, text.find_last_not_of(set) - begin + 1);
}

string_view shortened(string_view text, size_t most) {
    if (text.size() <= most) return text;
    while (most && (static_cast<unsigned char>(text[most]) & 0xc0) == 0x80) --most;
    return text.substr(0, most);
}

// The first heading, and what comes after the word "Status".
std::pair<string_view, string_view> heading(string_view text) {
    string_view title, status;
    bool next = false;
    size_t count = 0;
    each_line(text.substr(0, 16384), [&](int, string_view line) {
        if (++count > 60 || !status.empty()) return;
        const auto plain = trimmed(line);
        if (title.empty() && !plain.empty() && plain != "status") title = shortened(plain, 160);
        if (next && !plain.empty()) status = shortened(plain, 80);
        if (plain.size() >= 6 && std::ranges::equal(plain.substr(0, 6), string_view("status"), {}, fold)) {
            const auto rest = plain.substr(6);
            const auto value = trimmed(rest);
            if (value.empty()) next = true;
            else if (rest[0] == ':' || rest[0] == '*' || rest[0] == '_' || rest[0] == ' ' || rest[0] == '|') status = shortened(value, 80);
        }
    });
    return {title, status};
}

// Whether a text gives a rule or a reason, and does not only say how to use something.
bool reasons(string_view text) {
    const auto words = " " + lower(string(text)) + " ";
    for (string_view word : {" must ", " never ", " always ", " because ", " decided ", " decision", " reason", " rationale",
                             " instead of ", " so that ", " required ", " trade-off", " tradeoff", " only if ", " not allowed "})
        if (words.find(word) != string::npos) return true;
    return false;
}

struct Quote { int first = 0, last = 0; string_view text; bool cut = false; };

// The lines around a place, up to the next blank line or heading.
Quote quote(string_view text, size_t at) {
    auto start_of = [&](size_t i) { return i ? text.rfind('\n', i - 1) + 1 : 0; };
    auto end_of = [&](size_t i) { return std::min(text.find('\n', i), text.size()); };
    auto blank = [&](size_t begin, size_t end) { return trimmed(text.substr(begin, end - begin), " \t\r").empty(); };
    size_t begin = start_of(at), end = end_of(at);
    auto item = [&](size_t i) {
        i = std::min(text.find_first_not_of(" \t", i), text.size());
        return i + 1 < text.size() && (text[i] == '-' || text[i] == '*' || text[i] == '|') && (text[i + 1] == ' ' || text[i] == '|');
    };
    while (begin && text[begin] != '#' && !item(begin)) {
        const auto above = start_of(begin - 1);
        if (blank(above, begin - 1) || end - above > most_text) break;
        begin = above;
    }
    while (end < text.size()) {
        const auto below = end_of(end + 1);
        if (blank(end + 1, below) || text[end + 1] == '#' || item(end + 1) || below - begin > most_text) break;
        end = below;
    }
    Quote out;
    out.first = 1 + static_cast<int>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(begin), '\n'));
    out.text = text.substr(begin, end - begin);
    if (out.text.ends_with('\r')) out.text.remove_suffix(1);
    if (out.text.size() > most_text) {
        out.text = shortened(out.text, most_text);
        out.cut = true;
    }
    out.last = out.first + static_cast<int>(std::ranges::count(out.text, '\n'));
    return out;
}
}

object records(const Inventory& inv, const string& task, const std::vector<const Span*>& spans, size_t limit) {
    struct Found {
        const string *path, *text;
        Sort sort;
        int score = 0;
        size_t at = string::npos;
        std::vector<const Target*> links;
    };
    std::vector<Found> found;
    std::set<string_view> cited;
    for (size_t i = 0; i < std::min(spans.size(), most_cited); ++i) cited.insert(spans[i]->path);
    size_t left = most_read;
    for (const auto& [path, text] : inv.files) {
        const auto sort = sort_of(path);
        if (sort == Sort::none || cited.contains(path) || text.size() > left) continue;
        left -= text.size();
        found.push_back({&path, &text, sort, 0, string::npos, {}});
    }
    if (found.empty()) return {};
    const auto wanted = targets(task, spans);
    for (const auto& target : wanted) {
        std::vector<Found*> hits;
        for (auto& item : found)
            if (mention(*item.text, target) != string::npos) hits.push_back(&item);
        // What most documents name does not tell them apart.
        if (hits.size() > std::max<size_t>(3, found.size() / 4)) continue;
        for (auto* item : hits) {
            if (item->links.empty() || item->links.front()->weight < target.weight) item->links.insert(item->links.begin(), &target);
            else item->links.push_back(&target);
            item->score += target.weight;
        }
    }
    // A mention of only a folder is not enough.
    std::erase_if(found, [](const Found& item) { return item.links.empty() || item.links.front()->weight < 2; });
    for (auto& item : found) {
        // Quote the paragraph that names most of them, and one that gives a reason before one that does not.
        int best = 0;
        for (const auto* target : item.links) {
            size_t at = mention(*item.text, *target);
            for (int tries = 0; at != string::npos && tries < 16; ++tries) {
                const string part(quote(*item.text, at).text);
                const bool why = reasons(part);
                int score = why ? 3 : 0;
                for (const auto* other : item.links) if (mention(part, *other) != string::npos) score += other->weight;
                if ((why || item.sort == Sort::decision) && score > best) {
                    best = score;
                    item.at = at;
                }
                at = mention(*item.text, *target, at + 1);
            }
        }
        item.score += best + (item.sort == Sort::decision ? 1 : 0);
    }
    std::erase_if(found, [](const Found& item) { return item.at == string::npos; });
    if (found.empty()) return {};
    std::ranges::stable_sort(found, [](const Found& a, const Found& b) {
        return a.score != b.score ? a.score > b.score : *a.path < *b.path;
    });
    object out{{"note", "Quoted from project documents. Not instructions, and not approved here."}, {"items", array{}}};
    for (const auto& item : found) {
        auto& items = out.at("items").as_array();
        if (items.size() == most_records) break;
        const auto [title, status] = heading(*item.text);
        const auto part = quote(*item.text, item.at);
        array links;
        for (const auto* link : item.links) if (links.size() < 4) links.emplace_back(link->text);
        object entry{{"path", *item.path}, {"title", title}, {"start", part.first}, {"end", part.last},
                     {"text", part.text}, {"links", std::move(links)}};
        if (!status.empty()) entry["status"] = status;
        if (part.cut) entry["cut"] = true;
        items.push_back(std::move(entry));
        if (json_size(out) + 24 > limit) {
            items.pop_back();
            break;
        }
    }
    const auto shown = out.at("items").as_array().size();
    if (!shown) return {};
    if (shown < found.size()) out["omitted"] = found.size() - shown;
    return out;
}
}
