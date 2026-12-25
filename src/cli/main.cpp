#include "memory/memory.hpp"

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <set>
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

int cli(int argc, char** argv) {
    if (argc < 2) throw Error("missing_operation");
    string op = argv[1];
    const bool shortcut = op == "path" || op == "explain";
    fs::path root, state, model;
    fs::path input, output;
    Project options;
    json::object args;
    string kind;
    std::set<string> seen;
    for (int i = 2; i < argc; ++i) {
        string flag = argv[i];
        if (flag != "--handle" && flag != "--anchor" && !seen.insert(flag).second)
            throw Error("duplicate_argument");
        if (flag == "--json" && op != "mcp") continue;
        if ((flag == "--compact" || flag == "--grouped") && (op == "context" || op == "mcp")) continue;
        if (flag == "--excluded" && op == "status") continue;
        if (++i == argc || !*argv[i]) throw Error("invalid_arguments");
        string value = argv[i];
        if (!utf8(value)) throw Error("invalid_arguments");
        if (flag == "--root") root = value;
        else if (flag == "--state-dir") state = value;
        else if (flag == "--model") model = value;
        else if ((op == "path" && flag == "--from") || (op == "explain" && flag == "--symbol"))
            args["task"] = value;
        else if (flag == "--to" && (op == "context" || op == "path")) args["to"] = value;
        else if (shortcut && (flag == "--task" || flag == "--view")) throw Error("invalid_arguments");
        else if (flag == "--task") args["task"] = value;
        else if (flag == "--focus" && op == "context") args["focus"] = value;
        else if (flag == "--scope" && op == "context") args["scope"] = value;
        else if (flag == "--view") args["view"] = value;
        else if (flag == "--input" && (op == "propose" || op == "import")) input = value;
        else if (flag == "--prior-receipt") args["prior_receipt"] = value;
        else if (flag == "--proposed-changes") args["proposed_changes"] = object_from(value,"invalid_arguments");
        else if (flag == "--phase") args["phase"] = value;
        else if (flag == "--retrieval" && op == "context") {
            if (value != "hybrid" && value != "bm25" && value != "dense" &&
                value != "graph" && value != "graph_spans") throw Error("invalid_arguments");
            options.retrieval = value;
        }
        else if (flag == "--id" || flag == "--action") args[flag.substr(2)] = value;
        else if (flag == "--kind" && op == "report") kind = value;
        else if (flag == "--output" && op == "report") output = value;
        else if (flag == "--impact-hops" && (op == "context" || op == "explore" || op == "mcp" || op == "report")) {
            int64_t hops;
            auto end = value.data() + value.size();
            auto [pos, error] = std::from_chars(value.data(), end, hops);
            if (error != std::errc{} || pos != end || hops < 1 || hops > 6) throw Error("invalid_arguments");
            options.impact_hops = static_cast<int>(hops);
        }
        else if (flag == "--graph" || flag == "--contrast" || flag == "--delta" ||
                 flag == "--memory" || flag == "--traces" || flag == "--changes" ||
                 flag == "--task-map" || flag == "--architecture") {
            if ((op != "context" && op != "mcp" && op != "explore" && op != "report") ||
                (value != "on" && value != "off"))
                throw Error("invalid_arguments");
            bool on = value == "on";
            if (flag == "--graph") options.graph = on;
            if (flag == "--contrast") options.contrast = on;
            if (flag == "--delta") options.delta = on;
            if (flag == "--memory") options.memory = on;
            if (flag == "--traces") options.traces = on;
            if (flag == "--changes") options.changes = on;
            if (flag == "--task-map") options.task_map = on;
            if (flag == "--architecture") options.architecture = on;
        } else if (flag == "--handle" || flag == "--anchor") {
            auto key = flag == "--handle" ? "handles" : "anchors";
            if (!args.contains(key)) args[key] = json::array{};
            args[key].as_array().push_back(json::value(value));
        } else if (flag == "--budget-bytes" || (flag == "--around" && op == "context")) {
            int64_t limit;
            auto end = value.data() + value.size();
            auto [pos, error] = std::from_chars(value.data(), end, limit);
            if (error != std::errc{} || pos != end)
                throw Error(flag == "--around" ? "invalid_arguments" : "invalid_budget");
            if (flag == "--around") args["around"] = limit;
            else args["budget"] = json::object{{"bytes", limit}};
        } else throw Error("invalid_arguments");
    }
    if (shortcut) {
        args["view"] = op;
        if (!args.contains("budget")) args["budget"] = json::object{{"bytes",16384}};
        op = "context";
    }
    if (seen.contains("--grouped") && !seen.contains("--compact")) throw Error("invalid_arguments");
    if (seen.contains("--compact")) {
        for (auto flag : {"--graph", "--contrast", "--delta", "--memory", "--traces", "--changes",
                          "--task-map", "--architecture", "--impact-hops", "--retrieval"})
            if (seen.contains(flag)) throw Error("invalid_arguments");
        if (op == "context" && !args.contains("budget"))
            args["budget"] = json::object{{"bytes", compact_budget}};
    }
    auto project = bind(root, state, model);
    project.compact = seen.contains("--compact");
    project.grouped = seen.contains("--grouped");
    project.list_excluded = seen.contains("--excluded");
    project.graph = options.graph;
    project.contrast = options.contrast;
    project.memory = options.memory;
    project.traces = options.traces;
    project.delta = options.delta;
    project.changes = options.changes;
    project.task_map = options.task_map;
    project.architecture = options.architecture;
    project.impact_hops = options.impact_hops;
    project.retrieval = options.retrieval;
    if (!input.empty()) {
        if (!args.empty() || fs::is_symlink(input)) throw Error("invalid_input");
        auto file = fs::canonical(input);
        auto relative = file.lexically_relative(project.root);
        if (relative.empty() || *relative.begin() != "..") throw Error("input_inside_root");
        auto data = read_local(file.parent_path(),file.filename(),65536);
        if (!data) throw Error("invalid_input");
        args = object_from(*data, op == "import" ? "invalid_report" : "invalid_arguments");
    }
    if (op == "mcp") {
        if (!args.empty()) throw Error("invalid_arguments");
        serve(project);
        return 0;
    }
    if (op == "report") {
        if (kind != "graph" && kind != "architecture" && kind != "changes" && kind != "review")
            throw Error("invalid_arguments");
        if (output.empty() || fs::is_symlink(output)) throw Error("invalid_input");
        auto parent = output.parent_path().empty() ? fs::current_path() : fs::canonical(output.parent_path());
        auto dest = parent / output.filename();
        auto relative = dest.lexically_relative(project.root);
        if (relative.empty() || *relative.begin() != "..") throw Error("input_inside_root");
        json::object packet;
        if (kind == "review") packet = run(project, "inspect", json::object{});
        else {
            if (!args.contains("task") || !args.contains("budget")) throw Error("invalid_arguments");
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
    auto result = run(project, op, args);
    const auto text = json::serialize(result);
    std::cout << (project.list_excluded ? ascii(text) : text) << '\n';
    return result.contains("errors") ? 1 : 0;
}
}

int main(int argc, char** argv) {
    umask(0077);
    try {
        return lore::cli(argc, argv);
    } catch (const std::filesystem::filesystem_error&) {
        std::cerr << "{\"error\":\"filesystem_unavailable\"}\n";
    } catch (const lore::Error& e) {
        std::cerr << boost::json::serialize(boost::json::object{{"error", e.what()}}) << '\n';
    }
    return 1;
}
