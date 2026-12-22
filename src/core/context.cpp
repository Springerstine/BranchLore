#include "memory/memory.hpp"
#include "adapters/git.hpp"
#ifdef BRANCHLORE_STRUCTURE
#include "adapters/structure.hpp"
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <numeric>
#include <set>
#include <sstream>

namespace lore {
namespace {
struct Request {
    int64_t budget = 0;
    string task, match;
    string view = "find_code";
    std::vector<string> terms, handles, anchors;
};

Request validate(string_view op, const json::object& args) {
    Request r;
    if (op == "index" || op == "status" || op == "rebuild") {
        if (!args.empty()) throw Error("invalid_arguments");
        return r;
    }
    if (op != "context" && op != "expand") throw Error("unsupported_operation");
    auto* b = args.if_contains("budget");
    if (!b || !b->is_object() || b->as_object().size() != 1) throw Error("invalid_budget");
    auto* bytes = b->as_object().if_contains("bytes");
    if (!bytes || !bytes->is_int64() || bytes->as_int64() <= 0 || bytes->as_int64() > max_budget)
        throw Error("invalid_budget");
    r.budget = bytes->as_int64();
    if (op == "expand") {
        auto* batch = args.if_contains("handles");
        if (args.size() != 2 || !batch || !batch->is_array() || batch->as_array().empty() ||
            batch->as_array().size() > max_handles) throw Error("invalid_arguments");
        for (const auto& h : batch->as_array()) {
            if (!h.is_string() || h.as_string().empty() || h.as_string().size() > 128)
                throw Error("invalid_handle");
            r.handles.emplace_back(h.as_string());
        }
        return r;
    }
    for (const auto& item : args) {
        auto key = item.key();
        if (key != "task" && key != "budget" && key != "view" && key != "anchors" &&
            key != "phase" && key != "proposed_changes" && key != "prior_receipt")
            throw Error("invalid_arguments");
    }
    if (args.contains("view")) r.view = field(args,"view");
    if (r.view != "find_code" && r.view != "impact_slice" && r.view != "repo_map" &&
        r.view != "symbol_history") throw Error("unsupported_view");
    if (auto* a = args.if_contains("anchors")) {
        if (!a->is_array() || a->as_array().empty() || a->as_array().size() > 16) throw Error("invalid_arguments");
        for (const auto& path : a->as_array()) {
            if (!path.is_string()) throw Error("invalid_arguments");
            r.anchors.emplace_back(path.as_string());
            check_path(r.anchors.back());
        }
    }
    if (args.contains("phase")) field(args,"phase",64);
    auto* task = args.if_contains("task");
    if (!task || !task->is_string())
        throw Error("invalid_arguments");
    r.task = string(task->as_string());
    if (r.task.size() > max_line || !utf8(r.task) || r.task.find('\0') != string::npos ||
        r.task.find_first_not_of(" \t\n\r\v\f") == string::npos) throw Error("invalid_task");
    string words = lower(r.task);
    for (char& c : words) {
        if (static_cast<unsigned char>(c) < 128 && !std::isalnum(static_cast<unsigned char>(c)) && c != '_')
            c = ' ';
    }
    std::istringstream input(words);
    string word;
    while (input >> word) {
        if (word.find_first_not_of('_') == string::npos ||
            std::ranges::find(r.terms, word) != r.terms.end()) continue;
        if (r.terms.size() == 128) throw Error("too_many_terms");
        r.terms.push_back(word);
        if (!r.match.empty()) r.match += " OR ";
        r.match += "\"" + word + "\"";
    }
    return r;
}

struct Rank {
    double score = 0;
    double cosine = -2;
    const Span* best = nullptr;
    std::vector<const Span*> lines;
};

std::vector<const Span*> select(const Index& index, const Request& req,
                                const std::vector<float>& query, json::array& errors, const string& retrieval) {
    std::vector<const Span*> selected;
    if (!req.handles.empty()) {
        for (const auto& handle : req.handles) {
            auto it = std::ranges::find(index.spans, handle, &Span::handle);
            if (it == index.spans.end())
                errors.emplace_back(json::object{{"handle", handle}, {"error", "stale_handle"}});
            else
                selected.push_back(&*it);
        }
        return selected;
    }
    std::map<string, Rank> files;
    constexpr double k = 60;
    if (retrieval == "graph" || retrieval == "graph_spans") return selected;
    if (retrieval != "dense" || query.empty())
        for (size_t i = 0; i < index.lexical.size(); ++i)
            files[index.lexical[i]].score += 1 / (k + i + 1);
    for (const auto& span : index.spans) {
        auto& file = files[span.path];
        file.lines.push_back(&span);
        if (!query.empty()) {
            if (span.vector.size() != query.size()) throw Error("incompatible_vectors");
            double similarity = std::inner_product(query.begin(), query.end(), span.vector.begin(), 0.0);
            if (!std::isfinite(similarity)) throw Error("invalid_vectors");
            if (similarity > file.cosine) {
                file.cosine = similarity;
                file.best = &span;
            }
        }
    }
    std::vector<string> order;
    for (const auto& [path, file] : files) if (!file.lines.empty()) order.push_back(path);
    if (!query.empty()) {
        std::stable_sort(order.begin(), order.end(), [&](const auto& a, const auto& b) {
            return files.at(a).cosine > files.at(b).cosine;
        });
        for (size_t i = 0; i < order.size(); ++i)
            files.at(order[i]).score += 1 / (k + i + 1);
    }
    const string exact = lower(req.task);
    for (auto& [path, file] : files) {
        if (retrieval == "hybrid" && (lower(path) == exact || lower(fs::path(path).filename().string()) == exact))
            file.score += 1;
    }
    std::ranges::sort(order, [&](const auto& a, const auto& b) {
        auto x = files.at(a).score, y = files.at(b).score;
        return x == y ? a < b : x > y;
    });
    std::set<string> linked;
    for (const auto& path : order) {
        auto& file = files.at(path);
        if (!file.score) break;
        if (retrieval == "dense" && file.best) {
            selected.push_back(file.best);
            continue;
        }
        auto start = selected.size();
        for (const auto* span : file.lines) {
            auto line = lower(span->text);
            if (line.find(exact) != string::npos || span == file.best ||
                std::ranges::any_of(req.terms, [&](const string& t) { return line.find(t) != string::npos; }))
                selected.push_back(span);
        }
        if (selected.size() == start) selected.push_back(file.lines.front());
    }
    if (retrieval != "hybrid") return selected;
    // Follow only literal, project-relative filename mentions, one hop.
    for (auto* span : selected) {
        std::istringstream input(span->text);
        string token;
        while (linked.size() < 8 && input >> token) {
            while (!token.empty() && string_view(".,;:)`'\"").find(token.back()) != string::npos)
                token.pop_back();
            if (token.find('.') != string::npos && files.contains(token) && token != span->path)
                linked.insert(token);
        }
        if (linked.size() == 8) break;
    }
    std::set<const Span*> seen(selected.begin(), selected.end());
    for (const auto& path : linked) {
        for (auto* line : files.at(path).lines)
            if (line->line <= 8 && seen.insert(line).second) selected.push_back(line);
    }
    return selected;
}

json::object answer(Database& db, const Project& project, const Request& req, const Inventory& inv,
                    Embeddings& model, const json::object& args) {
    auto query = req.task.empty() ? std::vector<float>{} : model.encode(req.task, true);
    auto index = refresh(db, inv, model, req.match);
    json::object packet{
        {"schema_version", 1}, {"snapshot", inv.snapshot},
        {"mode", model.reason.empty() ? "hybrid" : "lexical_only"},
        {"coverage", json::object{{"complete", !inv.partial}, {"partial_paths", inv.partial}}}
    };
    if (!model.reason.empty()) {
        packet["reason"] = model.reason;
        packet["remediation"] = "Use a llama.cpp-enabled build and --model with a local Qwen3 Embedding GGUF.";
    } else {
        packet["vector_key"] = model.key;
    }
    if (!req.budget) {
#ifdef BRANCHLORE_LLAMA
        packet["llama_cpp"] = true;
        packet["requested_gpu_layers"] = BRANCHLORE_GPU_LAYERS;
#else
        packet["llama_cpp"] = false;
#endif
        packet["project"] = index.project;
        packet["generation"] = index.generation;
        packet["source"] = inv.git ? "git" : "files";
        packet["indexed"] = inv.files.size();
        packet["changed_files"] = index.changed;
        packet["excluded"] = inv.excluded;
        packet["spans"] = index.spans.size();
        return packet;
    }
    json::array errors;
    auto spans = select(index, req, query, errors,project.retrieval);
    if (!errors.empty()) packet["errors"] = std::move(errors);
    packet["decisions"] = json::array{};
    packet["checks"] = json::array{};
    packet["unknowns"] = json::array{};
    if (!req.task.empty()) {
        if (args.contains("phase")) packet["phase"] = args.at("phase");
        if (args.contains("proposed_changes")) {
            packet["hypothetical"] = true;
            packet["proposed_changes"] = args.at("proposed_changes");
        }
        for (const auto& path : req.anchors) {
            auto it = std::ranges::find(index.spans,path,&Span::path);
            if (it != index.spans.end() && std::ranges::find(spans,&*it) == spans.end())
                spans.push_back(&*it);
        }
#ifdef BRANCHLORE_STRUCTURE
        if (req.view != "find_code" || project.graph || project.retrieval.starts_with("graph"))
            packet["structure"] = structure(inv,index,req.view,req.task,req.anchors,spans,
                                            load_bindings(db,inv,index.project), &db);
#endif
        if (req.view == "symbol_history") {
            packet["history"] = history(db,inv,spans);
            if (inv.git) packet["git_history"] = git_history(project.root,inv,spans);
            packet.at("unknowns").as_array().push_back("File history does not establish symbol identity across edits.");
        }
        lessons(db,inv,project,req.task,args,spans,index,packet);
        checks(db,inv,packet,project.traces,spans,index);
        if (project.retrieval == "graph") spans.clear();
        if (project.delta) packet["receipt"] = string(32,'0');
    }
    if (inv.partial) packet["unknowns"].as_array().push_back("Incomplete inventory or line coverage.");
    packet["omitted"] = json::object{{"spans", spans.size()}};
    packet["cost"] = json::object{{"unit", "bytes"}, {"limit", req.budget}};
    packet["evidence"] = json::array{};
    auto& evidence = packet.at("evidence").as_array();
    auto& omitted = packet.at("omitted").as_object().at("spans");
    size_t limit = static_cast<size_t>(req.budget);
    size_t bytes = json::serialize(packet).size() - json::serialize(omitted).size();
    for (auto* s : spans) {
        json::object item{
            {"id", "e" + std::to_string(evidence.size() + 1)}, {"kind", "source"},
            {"path", s->path}, {"start", s->line}, {"end", s->line},
            {"text", s->text}, {"handle", s->handle}
        };
        bytes += json::serialize(item).size() + (evidence.empty() ? 0 : 1);
        size_t remaining = spans.size() - evidence.size() - 1;
        if (bytes + std::to_string(remaining).size() > limit) break;
        evidence.emplace_back(std::move(item));
        omitted = remaining;
    }
    if ((!spans.empty() && evidence.empty()) || json::serialize(packet).size() > limit)
        throw Error("budget_too_small");
    std::map<string,std::map<int,string_view>> anchors;
    for (size_t i = 0; i < evidence.size(); ++i) {
        const auto& span = *spans[i];
        if (!inv.files.contains(span.path) || span.line < 1) throw Error("storage_corrupt");
        anchors[span.path][span.line] = span.text;
    }
    for (const auto& [path, expected] : anchors) {
        std::istringstream lines(inv.files.at(path));
        string line;
        int current = 0;
        for (const auto& [position,text] : expected) {
            while (current < position) {
                if (!std::getline(lines,line)) throw Error("storage_corrupt");
                ++current;
            }
            if (line.ends_with('\r')) line.pop_back();
            if (line != text) throw Error("storage_corrupt");
        }
    }
    if (project.delta && !req.task.empty()) return continuation(db,project,args,std::move(packet));
    return packet;
}
}

json::object run(const Project& project, string_view op, const json::object& args) {
    Database db(project.database);
    auto inv = scan(project.root);
    auto publish = [&](json::object packet) {
        if (scan(project.root).snapshot != inv.snapshot) throw Error("snapshot_changed");
        db.exec("COMMIT");
        return packet;
    };
    if (op == "propose" || op == "review" || op == "inspect" || op == "revoke" ||
        op == "import" || op == "purge") return publish(operate(db,inv,op,args));
    auto req = validate(op, args);
    if (args.contains("prior_receipt") && !project.delta) throw Error("invalid_arguments");
    for (const auto& path : req.anchors)
        if (!inv.files.contains(path)) throw Error("blocked_path");
    if (auto* hypothetical = args.if_contains("proposed_changes")) {
        if (!hypothetical->is_object() || hypothetical->as_object().size() != 2) throw Error("invalid_arguments");
        auto from = field(hypothetical->as_object(),"from"), to = field(hypothetical->as_object(),"to");
        check_path(from);
        check_path(to);
        if (!inv.files.contains(from) || inv.files.contains(to) ||
            std::ranges::find(inv.unavailable,to) != inv.unavailable.end()) throw Error("invalid_arguments");
        req.anchors.push_back(from);
    }
    if (op == "rebuild") {
        confirm({{"action","rebuild"},{"project",scalar(db,"SELECT project FROM meta")}});
        db.exec("UPDATE meta SET snapshot=''; DELETE FROM guard_results");
    }
    db.exec("SAVEPOINT inference");
    try {
        Embeddings model(project.retrieval == "hybrid" || project.retrieval == "dense" ? project.model : fs::path{});
        return publish(answer(db, project, req, inv, model,args));
    } catch (const ModelError& e) {
        db.exec("ROLLBACK TO inference");
        Embeddings fallback({});
        fallback.reason = e.what();
        return publish(answer(db, project, req, inv, fallback,args));
    }
}
}
