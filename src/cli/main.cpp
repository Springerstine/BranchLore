#include "core/contract.hpp"
#include "memory/memory.hpp"
#include "memory/stats.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <optional>
#include <sys/stat.h>

namespace lore {
namespace {
// Writes the same JSON without raw control, direction or other characters that could change what a terminal shows.
string ascii(const string& text) {
    string result;
    auto escape = [&](uint32_t unit) {
        char buffer[16];
        std::snprintf(buffer, sizeof buffer, "\\u%04x", static_cast<unsigned>(unit));
        result += buffer;
    };
    for (size_t i = 0; i < text.size(); ) {
        const auto lead = static_cast<unsigned char>(text[i++]);
        if (lead < 0x7f) { result += static_cast<char>(lead); continue; }
        uint32_t code = lead < 0x80 ? lead : lead < 0xe0 ? lead & 0x1f : lead < 0xf0 ? lead & 0x0f : lead & 0x07;
        while (i < text.size() && (static_cast<unsigned char>(text[i]) & 0xc0) == 0x80)
            code = code << 6 | (static_cast<unsigned char>(text[i++]) & 0x3f);
        if (code < 0x10000) escape(code);
        else {
            escape(0xd800 + ((code - 0x10000) >> 10));
            escape(0xdc00 + ((code - 0x10000) & 0x3ff));
        }
    }
    return result;
}
}

// Where a command that could not be read is counted, if it named a command and a project that was used before. A
// mistake must not make a state folder, so this never creates one.
std::optional<Project> used_before(int argc, char** argv, const Operation*& op) {
    op = argc > 1 ? find_operation(argv[1]) : nullptr;
    if (!op || !answers(op->name)) return std::nullopt;
    auto value = [&](string_view flag) -> fs::path {
        for (int i = 2; i < argc; ++i) {
            const string_view word = argv[i];
            if (word == flag) return i + 1 < argc ? argv[i + 1] : "";
            if (word.starts_with(flag) && word.substr(flag.size()).starts_with('=')) return word.substr(flag.size() + 1);
        }
        return {};
    };
    const auto root = value("--root"), state = value("--state-dir");
    auto folder = state;
    if (const char* home = std::getenv("HOME"); state.empty() && home)
#ifdef __APPLE__
        folder = fs::path(home) / "Library/Application Support/BranchLore";
#else
        folder = fs::path(home) / ".local/share/branchlore";
#endif
    if (root.empty() || !fs::exists(folder / digest(fs::canonical(root).string()))) return std::nullopt;
    return bind(root, state, {});
}

int cli(int argc, char** argv, const Operation*& op, std::optional<Usage>& usage) {
    auto command = parse_command(argc, argv);
    if (command.help) {
        std::cout << (command.json ? json::serialize(help_json(command.operation)) + "\n" : help_text(command.operation));
        return 0;
    }
    op = command.operation;
    auto path_of = [&](const char* key) {
        auto* value = command.settings.if_contains(key);
        return value ? fs::path(string(value->as_string())) : fs::path{};
    };
    auto project = configure(bind(path_of("root"), path_of("state_dir"), path_of("model")), command.settings);
    if (op->name == "mcp") {
        serve(project);
        return 0;
    }
    usage.emplace(project, false);
    auto outside = [&](const fs::path& path) {
        auto relative = path.lexically_relative(project.root);
        if (relative.empty() || *relative.begin() != "..") throw Error("input_inside_root");
    };
    auto args = std::move(command.args);
    string name(op->name);
    if (auto input = path_of("input"); !input.empty()) {
        if (fs::is_symlink(input)) throw Error("invalid_input");
        auto file = fs::canonical(input);
        outside(file);
        auto data = read_local(file.parent_path(), file.filename(), 65536);
        if (!data) throw Error("invalid_input");
        args = object_from(*data, name == "import" ? "invalid_report" : "invalid_arguments");
    } else {
        project = prepare(*op, args, project, false);
    }
    if (name == "path" || name == "explain") {
        args["view"] = name;
        name = "context";
    }
    if (name == "report") {
        const string kind(command.settings.at("kind").as_string());
        auto output = path_of("output");
        if (fs::is_symlink(output)) throw Error("invalid_input");
        auto parent = output.parent_path().empty() ? fs::current_path() : fs::canonical(output.parent_path());
        auto dest = parent / output.filename();
        outside(dest);
        json::object packet;
        if (kind == "review") packet = run(project, "inspect", json::object{});
        else {
            if (!args.contains("task"))
                throw UsageError("invalid_arguments", "\"report\" needs \"--task\", except for --kind review.");
            if (kind == "graph") {
                project.graph = true;
                args["view"] = "repo_map";
            }
            if (kind == "architecture") project.architecture = true;
            if (kind == "changes") project.changes = true;
            packet = run(project, "context", args);
        }
        std::ofstream file(dest);
        if (!file) throw Error("filesystem_unavailable");
        file << render_report(packet, kind);
        std::cout << json::serialize(json::object{{"wrote", dest.string()}, {"kind", kind}}) << '\n';
        return 0;
    }
    Quoted quoted;
    auto result = run(project, name, args, quoted);
    auto text = json::serialize(result);
    if (project.list_excluded) text = ascii(text);
    std::cout << text << '\n' << std::flush;
    const bool failed = result.contains("errors");
    if (answers(op->name)) usage->add(op->name, text.size() + 1, failed, quoted);
    return failed;
}
}

int main(int argc, char** argv) {
    umask(0077);
    const lore::Operation* op = nullptr;
    std::optional<lore::Usage> usage;
    auto report = [&](const lore::Error& error) {
        const auto text = boost::json::serialize(lore::problem(error, op, lore::Project{}, false));
        std::cerr << text << '\n';
        if (!op) try {
            if (const auto project = lore::used_before(argc, argv, op)) usage.emplace(*project, false);
        } catch (const std::exception&) {
        }
        if (usage && op && lore::answers(op->name)) usage->add(op->name, text.size() + 1, true, {});
    };
    try {
        return lore::cli(argc, argv, op, usage);
    } catch (const std::filesystem::filesystem_error&) {
        report(lore::Error("filesystem_unavailable"));
    } catch (const lore::Error& e) {
        report(e);
    } catch (const std::exception&) {
        report(lore::Error("internal_error"));      // A fault in this program. Its text can hold anything, so it is not repeated.
    }
    return 1;
}
