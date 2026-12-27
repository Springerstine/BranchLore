#include "core/code_map.hpp"
#include "core/parallel.hpp"
#include "adapters/sqlite.hpp"

#include <algorithm>
#include <optional>
#include <utility>

namespace lore {
namespace {
constexpr size_t most_source = 64 * 1024 * 1024;    // Bytes read for one map.

// The names in `Outer::Type.method`, from the last one.
std::vector<string_view> parts(string_view symbol) {
    std::vector<string_view> names;
    for (auto end = symbol.size(); end;) {
        auto start = end;
        while (start && name_character(symbol[start - 1])) --start;
        if (start == end) { --end; continue; }
        names.push_back(symbol.substr(start, end - start));
        end = start;
    }
    return names;
}

bool named_by(const Outline& outline, const Definition& item, const std::vector<string_view>& names) {
    if (names.empty() || item.name != names[0]) return false;
    size_t next = 1;
    if (next < names.size() && item.owner == names[next]) ++next;
    for (int up = item.parent; up >= 0 && next < names.size(); up = outline.definitions[static_cast<size_t>(up)].parent)
        if (outline.definitions[static_cast<size_t>(up)].name == names[next]) ++next;
    return next == names.size();
}

// 0 for a definition, 1 for a block that adds to a type or a constructor with its name, and 2 for a declaration.
int rank(const Outline& outline, const Definition& item) {
    const auto around = item.parent >= 0 ? outline.definitions[static_cast<size_t>(item.parent)].name : string_view{};
    return !item.body ? 2 : item.kind == "impl" || item.name == item.owner || item.name == around;
}

// The name that other files use for a file, which is the name of its folder if it stands for the folder.
string_view module_name(string_view path) {
    auto slash = path.rfind('/');
    auto name = path.substr(slash == string_view::npos ? 0 : slash + 1);
    name = name.substr(0, name.find('.'));
    if (slash != string_view::npos && (name == "mod" || name == "index" || name == "__init__" || path.ends_with(".go"))) {
        path = path.substr(0, slash);
        slash = path.rfind('/');
        name = path.substr(slash == string_view::npos ? 0 : slash + 1);
    }
    return name;
}

// The language of the source that can be in what the inventory left out, "" when it can be any, and no value when there is
// none. Rules of the project leave out ignored and hidden files, dependencies and build output, so those do not count.
std::optional<string_view> left_out(const Exclusion& item) {
    const string_view path = item.path, name = path.substr(path.rfind('/') + 1);
    if (item.reason == "gitignored" || item.reason == "hidden_name" || item.reason == "special_file" || item.reason == "long_line") return {};
    if (item.directory) {
        const auto folder = lower(string(name));
        if (item.reason != "blocked_name" || folder == "private" || folder == "secrets" || folder == "credentials") return "";
        return {};
    }
    if (name.ends_with(".min.js") || name.ends_with(".generated.cpp")) return {};
    // A link without a type can stand for a folder.
    if (item.reason == "symlink" && name.find('.') == string_view::npos) return "";
    const auto language = source_language(path);
    return language.empty() ? std::nullopt : std::optional(language);
}

bool callable(const Definition& item) {
    return item.kind != "impl" && item.kind != "module" && item.kind != "variable" && item.kind != "type";
}
}

std::vector<int> matching(const Outline& outline, string_view symbol) {
    const auto names = parts(symbol);
    std::vector<int> found;
    int best = 3;
    for (const auto& item : outline.definitions) if (named_by(outline, item, names)) best = std::min(best, rank(outline, item));
    for (size_t i = 0; i < outline.definitions.size(); ++i) {
        const auto& item = outline.definitions[i];
        if (rank(outline, item) == best && named_by(outline, item, names)) found.push_back(static_cast<int>(i));
    }
    return found;
}

CodeMap::CodeMap(const Inventory& inv, Database& db, const Bindings& bindings, string_view word, string_view needed) {
    const auto first = needed.empty() ? inv.files.end() : inv.files.find(string(needed));
    size_t left = most_source - (first == inv.files.end() ? 0 : std::min(first->second.size(), most_source));
    for (const auto& item : inv.exclusions)
        if (const auto language = left_out(item)) {
            const bool limit = item.reason == "too_large" || item.reason == "path_too_long" || item.reason == "name_not_utf8";
            unseen.insert(limit ? string_view{} : *language);
            gaps.insert(limit ? "extraction_limit" : "source_excluded");
        }
    for (const auto& [path, text] : inv.files) {
        const auto language = source_language(path);
        if (language.empty() || (!word.empty() && text.find(word) == string::npos)) continue;
        if (path != needed) {
            if (text.size() > left) {
                gaps.insert("extraction_limit");
                unseen.insert("");
                continue;
            }
            left -= text.size();
        }
        all.push_back({path, language, &text, {}});
    }
    std::vector<string_view> paths;
    for (const auto& file : all) paths.push_back(file.path);
    auto calls = syntax_calls(db, inv, paths);
    parallel(all.size(), static_cast<unsigned>(std::min<size_t>({worker_limit(), all.size(), 1 + (most_source - left) / 65536})),
             [&](unsigned, size_t i) {
        auto& file = all[i];
        auto& outline = file.outline = lore::outline(file.path, *file.text);
        if (!calls[i]) return;
        // Where a parser has read the file, its calls count. It does not report `new Type(...)`.
        file.parsed = true;
        file.written = outline.calls;
        auto& found = outline.calls;
        std::erase_if(found, [&](const Call& call) {
            auto end = string_view(outline.code).substr(0, call.at).find_last_not_of(" \t");
            return end == string_view::npos || end < 2 || outline.code.compare(end - 2, 3, "new") != 0;
        });
        found.insert(found.end(), calls[i]->begin(), calls[i]->end());
        std::ranges::stable_sort(found, {}, &Call::at);
        for (auto& call : found) call.owner = -1;
        settle(*file.text, outline);
    });
    for (size_t f = 0; f < all.size(); ++f) {
        const auto& outline = all[f].outline;
        const int file = static_cast<int>(f);
        if (!outline.complete) {
            gaps.insert("extraction_limit");
            unseen.insert("");
        }
        for (size_t i = 0; i < outline.definitions.size(); ++i)
            named[outline.definitions[i].name].push_back({file, static_cast<int>(i)});
        for (size_t i = 0; i < outline.calls.size(); ++i) called[outline.calls[i].name].push_back({file, static_cast<int>(i)});
    }
    for (const auto& call : bindings.calls) {
        const auto from = inv.files.find(call.path), to = inv.files.find(call.target);
        if (from == inv.files.end() || to == inv.files.end()) continue;
        if (!approved.try_emplace({from->first, call.line, call.symbol}, to->first, call.target_line).second) {
            // Two answers for one place, so none of them can be trusted. The graph does the same.
            gaps.insert("bindings_rejected");
            approved.clear();
            break;
        }
    }
    // A binding names only the line, so it cannot say which of two calls with the same name it means.
    std::erase_if(approved, [&](const auto& entry) {
        const auto& [path, line, name] = entry.first;
        const auto calls = called.find(name);
        const auto source = std::ranges::lower_bound(all, path, {}, &CodeFile::path);
        if (calls == called.end() || source == all.end() || source->path != path || !source->outline.complete) return true;
        // A parser can miss a call that the text shows.
        if (std::ranges::count(std::ranges::equal_range(source->with_arguments(), line, {}, &Call::line), name, &Call::name) > 1) return true;
        // They are in the order of files and of places in them.
        const auto here = std::ranges::equal_range(calls->second, std::pair(static_cast<int>(source - all.begin()), line), {}, [&](auto call) {
            return std::pair(call.first, all[static_cast<size_t>(call.first)].outline.calls[static_cast<size_t>(call.second)].line);
        });
        return here.size() != 1;
    });
}

bool CodeMap::unread(string_view path) const {
    if (path.empty()) return gaps.contains("extraction_limit");
    const auto source = std::ranges::lower_bound(all, path, {}, &CodeFile::path);
    return source != all.end() && source->path == path && !source->outline.complete;
}

std::vector<Place> CodeMap::find(string_view symbol, string_view path) const {
    std::vector<Place> found;
    const auto names = parts(symbol);
    if (names.empty()) return found;
    auto entry = named.find(names[0]);
    if (entry == named.end()) return found;
    int best = 3;
    auto fits = [&](Place place) {
        return (path.empty() || file(place).path == path) && named_by(file(place).outline, *definition(place), names);
    };
    for (auto place : entry->second) if (fits(place)) best = std::min(best, rank(file(place).outline, *definition(place)));
    for (auto place : entry->second) if (rank(file(place).outline, *definition(place)) == best && fits(place)) found.push_back(place);
    return found;
}

Reference CodeMap::refer(int file_id, int call_id) const {
    const auto& source = all[static_cast<size_t>(file_id)];
    const auto& outline = source.outline;
    const auto& call = outline.calls[static_cast<size_t>(call_id)];
    Reference out{{file_id, call.owner}, call.line, call.name, call.parsed, {}, {}};
    auto entry = named.find(call.name);
    if (entry == named.end()) return out;
    if (entry->second.size() > comparisons) {
        gaps.insert("relation_limit");
        return out;
    }
    comparisons -= entry->second.size();
    if (auto known = approved.find(std::tuple(source.path, call.line, call.name)); known != approved.end()) {
        for (auto place : entry->second)
            if (file(place).path == known->second.first && definition(place)->line == known->second.second) out.targets.push_back(place);
        if (out.targets.size() == 1) {
            out.reason = "approved_import";
            return out;
        }
        out.targets.clear();
    }
    auto& targets = out.targets;
    bool body = false;
    for (auto place : entry->second) {
        const auto& item = *definition(place);
        if (!callable(item) || !same_family(source.language, file(place).language)) continue;
        if (item.body && !std::exchange(body, true)) targets.clear();
        if (item.body == body) targets.push_back(place);
    }
    // What the function is called on, as in Type::new() or self.run().
    const string_view code = outline.code;
    auto end = call.at;
    while (end && (code[end - 1] == '.' || code[end - 1] == ':')) --end;
    auto start = end;
    while (start && name_character(code[start - 1])) --start;
    const bool on = end != call.at;
    auto receiver = on ? code.substr(start, end - start) : string_view{};
    auto type_of = [&](Place place) {
        const auto& item = *definition(place);
        return item.parent >= 0 ? file(place).outline.definitions[static_cast<size_t>(item.parent)].name : item.owner;
    };
    if (receiver == "self" || receiver == "Self" || receiver == "this")
        receiver = call.owner < 0 ? string_view{} : type_of({file_id, call.owner});
    if (targets.empty()) return out;
    if (!receiver.empty() && std::ranges::any_of(targets, [&](Place place) { return type_of(place) == receiver; })) {
        std::erase_if(targets, [&](Place place) { return type_of(place) != receiver; });
        out.reason = "named_type";
    } else if (!receiver.empty() && std::ranges::any_of(targets, [&](Place place) { return module_name(file(place).path) == receiver; })) {
        std::erase_if(targets, [&](Place place) { return module_name(file(place).path) != receiver; });
        out.reason = "named_module";
    } else if (call.member || on) {
        out.reason = "unknown_receiver";
    } else if (targets.size() > 1 &&
               std::ranges::any_of(targets, [&](Place place) { return place.file == file_id; })) {
        std::erase_if(targets, [&](Place place) { return place.file != file_id; });
        out.reason = "same_file";
    } else {
        out.reason = "only_definition";
    }
    if (targets.size() > 1) out.reason = "ambiguous";
    return out;
}

std::vector<Reference> CodeMap::callers(Place place) const {
    std::vector<Reference> found;
    auto entry = called.find(definition(place)->name);
    if (entry == called.end()) return found;
    for (auto [file, call] : entry->second) {
        auto reference = refer(file, call);
        if (std::ranges::find(reference.targets, place) != reference.targets.end()) found.push_back(std::move(reference));
    }
    return found;
}

std::vector<Reference> CodeMap::callees(Place place) const {
    std::vector<Reference> found;
    const auto& outline = file(place).outline;
    const auto& item = *definition(place);
    auto call = std::ranges::lower_bound(outline.calls, item.begin, {}, &Call::at);
    for (; call != outline.calls.end() && call->at < item.end; ++call) {
        // Those of a function inside of this one are its own, and not made when this one runs.
        if (item.kind == "function" && call->owner != place.item) continue;
        auto reference = refer(place.file, static_cast<int>(call - outline.calls.begin()));
        if (!reference.targets.empty()) found.push_back(std::move(reference));
    }
    return found;
}
}
