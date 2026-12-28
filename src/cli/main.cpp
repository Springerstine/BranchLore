#include "core/contract.hpp"
#include "memory/memory.hpp"
#include "memory/stats.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>
#include "adapters/posix.hpp"
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace lore {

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
    if (const char* home = home_directory(); state.empty() && home)
#ifdef __APPLE__
        folder = fs::path(home) / "Library/Application Support/BranchLore";
#elif defined(_WIN32)
        folder = fs::path(home) / "AppData/Local/BranchLore";
#else
        folder = fs::path(home) / ".local/share/branchlore";
#endif
    if (root.empty() || !fs::exists(folder / digest(utf8_path(fs::canonical(root))))) return std::nullopt;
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
    auto root = path_of("root"), state_dir = path_of("state_dir"), model = path_of("model");
    auto project = configure(op->name == "setup" ? locate(root, state_dir, model) : bind(root, state_dir, model),
                             command.settings);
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
    prepare_stdio();
    lore_umask(0077);
#ifdef _WIN32
    // The CRT argv is in the process code page. Command-line arguments are taken as UTF-8.
    int wide_argc = 0;
    LPWSTR* wide_argv = CommandLineToArgvW(GetCommandLineW(), &wide_argc);
    std::vector<std::string> utf8_store;
    std::vector<char*> utf8_argv;
    if (wide_argv) {
        utf8_store.reserve(static_cast<size_t>(wide_argc));
        utf8_argv.reserve(static_cast<size_t>(wide_argc) + 1);
        for (int i = 0; i < wide_argc; ++i) {
            int needed = WideCharToMultiByte(CP_UTF8, 0, wide_argv[i], -1, nullptr, 0, nullptr, nullptr);
            std::string text(needed > 0 ? static_cast<size_t>(needed - 1) : 0, '\0');
            if (needed > 0) WideCharToMultiByte(CP_UTF8, 0, wide_argv[i], -1, text.data(), needed, nullptr, nullptr);
            utf8_store.push_back(std::move(text));
        }
        LocalFree(wide_argv);
        for (auto& text : utf8_store) utf8_argv.push_back(text.data());
        utf8_argv.push_back(nullptr);
        argc = wide_argc;
        argv = utf8_argv.data();
    }
#endif
    const lore::Operation* op = nullptr;
    std::optional<lore::Usage> usage;
    auto report = [&](const lore::Error& error) {
        const auto text = lore::ascii(boost::json::serialize(lore::problem(error, op, lore::Project{}, false)));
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
