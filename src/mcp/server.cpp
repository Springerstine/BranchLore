#include "core/project.hpp"

#include <condition_variable>
#include <deque>
#include <iostream>
#include <mutex>
#include <thread>

namespace lore {
namespace {
using json::array;
using json::object;
using json::value;

object search_tool(bool grouped) {
    object properties{
        {"task", object{{"type","string"},{"minLength",1},{"maxLength",max_line}}},
        {"scope", object{{"type","string"},{"description","Project-relative directory"},{"minLength",1},{"maxLength",2048}}},
        {"around", object{{"type","integer"},{"minimum",0},{"maximum",max_around}}}
    };
    if (grouped) properties["focus"] = object{{"type","string"},{"minLength",1},{"maxLength",2060}};
    return {{"name","search"},
            {"description",grouped
                ? "Source [path,line,text], repeated path omitted. Focus path:line; around adds context."
                : "Find source [path, first line, text]. Optional around adds lines on each side."},
            {"inputSchema",object{{"type","object"},{"additionalProperties",false},
                                  {"required",array{"task"}},{"properties",properties}}}};
}

object proposal_tool() {
    object fields;
    array required;
    for (auto key : {"lesson","rationale","scope","example","counterexample","rejected_alternative"}) {
        fields[key] = object{{"type","string"},{"minLength",1},{"maxLength",1024}};
        required.emplace_back(key);
    }
    fields["anchors"] = object{{"type","array"},{"minItems",1},{"maxItems",16},
                               {"items",object{{"type","string"},{"minLength",1},{"maxLength",2048}}}};
    required.push_back("anchors");
    return {{"name","propose"}, {"description","Submit a pending lesson for local human review."},
            {"inputSchema",object{{"type","object"},{"additionalProperties",false},
                                  {"properties",fields},{"required",required}}}};
}

object tool(bool expand, bool delta) {
    object properties{
        {"budget", object{
            {"type", "object"}, {"additionalProperties", false}, {"required", array{"bytes"}},
            {"properties", object{{"bytes", object{
                {"type", "integer"}, {"minimum", 1}, {"maximum", max_budget}}}}}
        }}
    };
    if (expand) {
        properties["handles"] = object{
            {"type", "array"}, {"minItems", 1}, {"maxItems", max_handles},
            {"items", object{{"type", "string"}, {"minLength", 1}, {"maxLength", 128}}}
        };
    } else {
        properties["task"] = object{{"type", "string"}, {"minLength", 1}, {"maxLength", max_line}};
        properties["view"] = object{{"type", "string"},
            {"enum", array{"find_code","repo_map","impact_slice","symbol_history","path","explain"}}};
        properties["to"] = object{{"type","string"},{"minLength",1},{"maxLength",192},
            {"description","Only for path: task is the start symbol, to is the destination. Explain takes one symbol."}};
        properties["anchors"] = object{{"type","array"},{"minItems",1},{"maxItems",16},
            {"items",object{{"type","string"},{"minLength",1},{"maxLength",2048}}}};
        properties["phase"] = object{{"type","string"},{"minLength",1},{"maxLength",64}};
        properties["proposed_changes"] = object{{"type","object"},{"additionalProperties",false},
            {"properties",object{{"from",object{{"type","string"}}},{"to",object{{"type","string"}}}}},
            {"required",array{"from","to"}}};
        if (delta) properties["prior_receipt"] = object{{"type","string"},{"minLength",1},{"maxLength",128}};
    }
    return {
        {"name", expand ? "expand" : "context"},
        {"description", expand ? "Read current lines by opaque handle." : "Find cited source lines."},
        {"inputSchema", object{
            {"type", "object"}, {"additionalProperties", false},
            {"required", array{expand ? "handles" : "task", "budget"}}, {"properties", properties}
        }}
    };
}

object failure(int code, const char* message) {
    return {{"error", object{{"code", code}, {"message", message}}}};
}

void send(const value& id, object response) {
    response["jsonrpc"] = "2.0";
    response["id"] = id;
    std::cout << json::serialize(response) << '\n' << std::flush;
}

struct Call {
    value id;
    string op;
    object args;
    bool cancelled = false;
};

bool valid_tool(const object& params, bool compact) {
    auto* name = params.if_contains("name");
    auto* args = params.if_contains("arguments");
    if (!name || !name->is_string() || !args || !args->is_object()) return false;
    const auto& op = name->as_string();
    if (compact) return op == "search" && !args->as_object().contains("budget");
    return op == "context" || op == "expand" || (op == "propose" && args->as_object().size() == 7);
}

object invoke(const Project& project, const Call& call) {
    try {
        auto result = run(project, call.op, call.args);
        return {{"result", object{
            {"content", array{object{{"type", "text"}, {"text", json::serialize(result)}}}},
            {"isError", result.contains("errors")}
        }}};
    } catch (const fs::filesystem_error&) {
        return failure(-32000, "filesystem_unavailable");
    } catch (const Error& e) {
        string_view error = e.what();
        bool invalid = error.starts_with("invalid_") || error == "unsupported_view" ||
                       error == "too_many_terms" || error == "budget_too_small";
        return failure(invalid ? -32602 : -32000, e.what());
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
    // Keep reading notifications while a single worker owns the project writer.
    std::thread worker([&] {
        std::unique_lock lock(mutex);
        for (;;) {
            wake.wait(lock, [&] { return eof || !calls.empty(); });
            if (calls.empty()) return;
            auto& call = calls.front();
            if (!call.cancelled) {
                lock.unlock();
                auto response = invoke(project, call);
                lock.lock();
                if (!call.cancelled) send(call.id, std::move(response));
            }
            calls.pop_front();
        }
    });
    std::cin.tie(nullptr);
    string line;
    while (std::getline(std::cin, line)) {
        std::lock_guard lock(mutex);
        if (line.size() > 65536) {
            send(nullptr, failure(-32600, "request_too_large"));
            continue;
        }
        boost::system::error_code ec;
        auto request = json::parse(line, ec);
        if (ec || !request.is_object()) {
            send(nullptr, ec ? failure(-32700, "parse_error") : failure(-32600, "invalid_request"));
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
                {"serverInfo", object{{"name", "BranchLore"}, {"version", "0.1.0"}}}
            }}});
        } else if (method == "ping") {
            send(*id, {{"result", object{}}});
        } else if (state != State::ready) {
            send(*id, failure(-32002, "not_initialized"));
        } else if (method == "tools/list") {
            auto tools = project.compact ? array{search_tool(project.grouped)}
                                         : array{tool(false,project.delta),tool(true,false),proposal_tool()};
            send(*id, {{"result", object{{"tools", std::move(tools)}}}});
        } else if (method == "tools/call") {
            if (!valid_tool(params, project.compact)) {
                send(*id, failure(-32602, "invalid_tool"));
                continue;
            }
            if (calls.size() >= 32) {
                send(*id, failure(-32000, "busy"));
            } else {
                auto& args = params.at("arguments").as_object();
                string op(params.at("name").as_string());
                if (project.compact) {
                    op = "context";
                    args["budget"] = object{{"bytes", compact_budget}};
                }
                calls.push_back({*id, std::move(op), std::move(args)});
                wake.notify_one();
            }
        } else {
            send(*id, failure(-32601, "method_not_found"));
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
