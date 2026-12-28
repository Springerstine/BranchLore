#include "core/contract.hpp"
#include "memory/stats.hpp"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>

namespace lore {
namespace {
using json::array;
using json::object;
using json::value;

object failure(int code, const char* message) {
    return {{"error", object{{"code", code}, {"message", message}}}};
}

constexpr size_t max_request = 65536;

// Reads one line and never keeps more than `max_request` bytes. Extra bytes are discarded up to the newline.
bool read_request(string& line, bool& over) {
    line.clear();
    over = false;
    while (true) {
        const int c = std::cin.get();
        if (c == std::char_traits<char>::eof()) return over || !line.empty();
        if (c == '\n') return true;
        if (!over) {
            if (line.size() < max_request) line.push_back(static_cast<char>(c));
            else over = true;
        }
    }
}

// Returns how many bytes it sent.
size_t send(const value& id, object response) {
    response["jsonrpc"] = "2.0";
    response["id"] = id;
    // An error can name a folder, whose name can hold any character.
    const auto line = response.contains("error") ? ascii(json::serialize(response)) : json::serialize(response);
    std::cout << line << '\n' << std::flush;
    return line.size() + 1;
}

struct Call {
    value id;
    const Operation* op;
    object args;
    bool cancelled = false;
};

bool cloud_tool(string_view name) {
    return name == "task_context" || name == "outline" || name == "impact" || name == "search" || name == "architecture";
}

const Operation* find_tool(const object& params, const Project& project) {
    auto* name = params.if_contains("name");
    auto* args = params.if_contains("arguments");
    if (!name || !name->is_string() || (args && !args->is_object())) return nullptr;
    const auto& wanted = name->as_string();
    if (project.compact) return wanted == search_operation().tool ? &search_operation() : nullptr;
    // Compact-only search stays off the --mcp-full list, which matches the earlier tools.
    if (wanted == search_operation().tool) return project.mcp_full ? nullptr : &search_operation();
    auto* op = find_operation(wanted);
    if (!op || op->tool != wanted) return nullptr;
    if (!project.mcp_full && !cloud_tool(wanted)) return nullptr;
    return op;
}

array tool_list(const Project& project) {
    if (project.compact) return {tool_schema(search_operation(), project)};
    array tools;
    if (!project.mcp_full) {
        for (const auto& op : operations())
            if (cloud_tool(op.tool)) tools.emplace_back(tool_schema(op, project));
        tools.emplace_back(tool_schema(search_operation(), project));
        return tools;
    }
    for (const auto& op : operations())
        if (!op.tool.empty()) tools.emplace_back(tool_schema(op, project));
    return tools;
}

fs::path state_root(const Project& project) {
    return project.database.parent_path().parent_path();
}

string index_status(const Project& project) {
    const auto path = state_root(project) / "index.status";
    std::ifstream in(path);
    string line;
    if (in && std::getline(in, line)) {
        if (line == "in_progress" || line == "stale" || line == "ready") return line;
    }
    std::error_code ec;
    if (!fs::exists(project.database, ec)) return "stale";
    return "ready";
}

string server_instructions(const Project& project) {
    string text = "Call task_context first. Then outline, impact, search or architecture. "
                  "Answers reread file bytes. While index_status is in_progress or stale, do not treat a result as a finished index.";
    const auto health = state_root(project) / "health.txt";
    std::ifstream in(health);
    string note;
    if (in && std::getline(in, note) && !note.empty()) text += " " + note;
    return text;
}

void rotate_usage(const fs::path& path) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec || size < 1'000'000) return;
    const auto bak = path.string() + ".1";
    fs::remove(bak, ec);
    fs::rename(path, bak, ec);
}

void log_usage(const Project& project, string_view tool, size_t bytes, double ms, string_view freshness) {
    try {
        const auto dir = state_root(project);
        fs::create_directories(dir);
        const auto path = dir / "mcp-usage.jsonl";
        rotate_usage(path);
        std::ofstream out(path, std::ios::app);
        if (!out) return;
        out << json::serialize(object{{"tool", string(tool)}, {"bytes", static_cast<int64_t>(bytes)},
                                      {"duration_ms", ms}, {"freshness", string(freshness)}})
            << '\n';
    } catch (...) {
    }
}

string joined(const value& names) {
    string all;
    for (const auto& name : names.as_array()) all += (all.empty() ? "" : ", ") + string(name.as_string());
    return all;
}

// Clients may show only the message, so it holds everything that is needed to correct the call.
object refusal(const Error& error, const Operation* op, const Project& project) {
    auto data = problem(error, op, project, true);
    string message(data.at("error").as_string());
    const string_view code = error.what();
    const bool invalid = code.starts_with("invalid_") || code == "unsupported_view" || code == "too_many_terms" ||
                         code == "budget_too_small" || code == "blocked_path" || code == "symbol_not_found" ||
                         code == "no_definition" || code == "unknown_ref" || code == "since_requires_git";
    if (auto* text = data.if_contains("message")) message += ": " + string(text->as_string());
    if (auto* names = data.if_contains("valid_arguments")) message += " Valid arguments: " + joined(*names) + ".";
    data.erase("message");
    return {{"error", object{{"code", invalid ? -32602 : code == "internal_error" ? -32603 : -32000}, {"message", message}, {"data", std::move(data)}}}};
}

object invoke(const Project& project, Call& call, Quoted& quoted) {
    try {
        auto chosen = prepare(*call.op, call.args, project, true);
        string_view op = call.op->name;
        if (project.compact || call.op->tool == "search") {
            chosen.compact = true;
            call.args["budget"] = object{{"bytes", compact_budget}};
            if (!call.args.contains("task") && call.args.contains("query")) call.args["task"] = call.args["query"];
            op = "context";
        } else if (call.op->tool == "outline") {
            op = "slice";
        }
        json::object result;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        for (;;) {
            try {
                result = run(chosen, op, call.args, quoted);
                break;
            } catch (const Error& e) {
                if (string_view(e.what()) != "storage_unavailable" || std::chrono::steady_clock::now() >= deadline) throw;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        const auto freshness = index_status(project);
        return {{"result", object{
            {"content", array{object{{"type", "text"}, {"text", json::serialize(result)}}}},
            {"isError", result.contains("errors")},
            {"index_status", freshness}
        }}};
    } catch (const fs::filesystem_error&) {
        return refusal(Error("filesystem_unavailable"), call.op, project);
    } catch (const Error& e) {
        return refusal(e, call.op, project);
    } catch (const std::exception&) {
        // A fault in this program. Its text can hold anything, so it is not repeated. The database has closed by now, which
        // undoes what was not finished.
        return refusal(Error("internal_error"), call.op, project);
    }
}
}

void serve(const Project& project) {
    enum class State { initial, negotiated, ready };
    State state = State::initial;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Call> calls;
    bool eof = false;
    Usage usage(project, true);
    // Keep reading notifications while a single worker owns the project writer.
    std::thread worker([&] {
        std::unique_lock lock(mutex);
        for (;;) {
            wake.wait(lock, [&] { return eof || !calls.empty(); });
            if (calls.empty()) return;
            auto& call = calls.front();
            if (!call.cancelled) {
                lock.unlock();
                Quoted quoted;
                const auto started = std::chrono::steady_clock::now();
                auto response = invoke(project, call, quoted);
                const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
                const bool failed = response.contains("error") || response.at("result").at("isError").as_bool();
                const auto name = call.op->name;
                const auto freshness = response.contains("result") && response.at("result").as_object().contains("index_status")
                    ? string(response.at("result").as_object().at("index_status").as_string()) : index_status(project);
                lock.lock();
                const auto sent = call.cancelled ? 0 : send(call.id, std::move(response));
                if (sent) {
                    lock.unlock();
                    usage.add(name, sent, failed, quoted);
                    log_usage(project, call.op->tool.empty() ? name : call.op->tool, sent, ms, failed ? "error" : freshness);
                    lock.lock();
                }
            }
            calls.pop_front();
        }
    });
    std::cin.tie(nullptr);
    string line;
    bool over = false;
    while (read_request(line, over)) {
      try {
        // Counts are stored without it, because another process can make that wait and the worker needs it to answer.
        std::unique_lock lock(mutex);
        if (line.ends_with('\r')) line.pop_back();
        if (over) {
            send(nullptr, failure(-32600, "request_too_large"));
            continue;
        }
        boost::system::error_code ec;
        auto request = json::parse(line, ec);
        if (ec || !request.is_object()) {
            send(nullptr, ec ? failure(-32700, "The request is not valid JSON.") : failure(-32600, "invalid_request"));
            continue;
        }
        const auto& rpc = request.as_object();
        auto* id = rpc.if_contains("id");
        auto* version = rpc.if_contains("jsonrpc");
        auto* name = rpc.if_contains("method");
        if (!version || !version->is_string() || version->as_string() != "2.0" ||
            !name || !name->is_string()) {
            send(nullptr, failure(-32600, "invalid_request"));
            continue;
        }
        if (id && !(id->is_string() || id->is_int64() || id->is_uint64())) {
            send(nullptr, failure(-32600, "invalid_request_id"));
            continue;
        }
        const auto& method = name->as_string();
        object params;
        if (auto* p = rpc.if_contains("params")) {
            if (!p->is_object()) {
                if (id) send(*id, failure(-32602, "invalid_params"));
                continue;
            }
            params = p->as_object();
        }
        if (!id) {
            if (method == "notifications/initialized" && state == State::negotiated)
                state = State::ready;
            if (method == "notifications/cancelled" && params.contains("requestId")) {
                for (auto& call : calls)
                    if (call.id == params.at("requestId")) call.cancelled = true;
            }
            continue;
        }
        if (method == "initialize" && state == State::initial) {
            if (!params["protocolVersion"].is_string() || !params["capabilities"].is_object() ||
                !params["clientInfo"].is_object()) {
                send(*id, failure(-32602, "invalid_params"));
                continue;
            }
            state = State::negotiated;
            send(*id, {{"result", object{
                {"protocolVersion", "2025-06-18"}, {"capabilities", object{{"tools", object{}}}},
                {"serverInfo", object{{"name", "BranchLore"}, {"version", "0.1.0"}}},
                {"instructions", server_instructions(project)}
            }}});
        } else if (method == "ping") {
            send(*id, {{"result", object{}}});
        } else if (state != State::ready) {
            send(*id, failure(-32002, "not_initialized"));
        } else if (method == "tools/list") {
            const auto sent = send(*id, {{"result", object{{"tools", tool_list(project)}}}});
            lock.unlock();
            usage.add("tools/list", sent, false, {});
        } else if (method == "tools/call") {
            auto* op = find_tool(params, project);
            if (!op) {
                string names;
                for (const auto& tool : tool_list(project))
                    names += (names.empty() ? "" : ", ") + string(tool.at("name").as_string());
                const auto sent = send(*id, refusal(UsageError("invalid_tool", "Call one of these tools with an object of arguments: " +
                                                                               names + "."), nullptr, project));
                lock.unlock();
                usage.add("tools/call", sent, true, {});
                continue;
            }
            if (calls.size() >= 32) {
                const auto sent = send(*id, refusal(Error("busy"), op, project));
                lock.unlock();
                usage.add(op->name, sent, true, {});
            } else {
                auto* args = params.if_contains("arguments");
                calls.push_back({*id, op, args ? std::move(args->as_object()) : object{}});
                wake.notify_one();
            }
        } else {
            send(*id, failure(-32601, "method_not_found"));
        }
      } catch (const std::exception&) {
        // A fault while reading or answering. Its text can hold anything, so it is not repeated.
        try {
            std::lock_guard lock(mutex);
            send(nullptr, refusal(Error("internal_error"), nullptr, project));
        } catch (const std::exception&) {
        }
      }
    }
    {
        std::lock_guard lock(mutex);
        eof = true;
    }
    wake.notify_one();
    worker.join();
}
}
