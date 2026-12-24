#include "memory/memory.hpp"

#include <map>
#include <sstream>

namespace lore {
namespace {
string escape(string_view text) {
    string out;
    for (char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else out += c;
    }
    return out;
}
}

json::object explore_plan(const string& task) {
    json::array steps;
    steps.emplace_back(json::object{{"action", "context"}, {"task", task}});
    steps.emplace_back(json::object{{"action", "explain"}, {"symbol", task}});
    steps.emplace_back(json::object{{"action", "impact_slice"}, {"task", task}});
    steps.emplace_back(json::object{{"action", "changes"}, {"flag", "--changes on"}});
    steps.emplace_back(json::object{{"action", "architecture"}, {"flag", "--architecture on"}});
    steps.emplace_back(json::object{{"action", "review"},
                                    {"note", "Human review stays in the operator terminal."}});
    return {{"task", task}, {"steps", std::move(steps)}};
}

json::object explore_plan(const string& task, const json::array& evidence, json::object explanation) {
    auto plan = explore_plan(task);
    if (!evidence.empty()) {
        const auto& first = evidence.front().as_object();
        plan["next"] = json::object{{"action", "explain"}, {"path", first.at("path")},
                                    {"line", first.at("start")}, {"task", task}};
        json::array citations;
        for (const auto& item : evidence) {
            const auto& span = item.as_object();
            citations.emplace_back(json::object{
                {"path", span.at("path")}, {"line", span.at("start")}, {"text", span.at("text")}});
            if (citations.size() == 8) break;
        }
        plan["citations"] = std::move(citations);
    } else {
        plan["next"] = json::object{{"action", "context"}, {"task", task},
                                    {"note", "No citation yet; narrow the task or raise the budget."}};
    }
    if (!explanation.empty()) plan["explanation"] = std::move(explanation);
    return plan;
}

string render_report(const json::object& packet, const string& kind) {
    std::ostringstream html;
    html << "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>BranchLore "
         << escape(kind) << " report</title></head><body>\n";
    html << "<h1>BranchLore " << escape(kind) << " report</h1>\n";
    if (packet.contains("snapshot"))
        html << "<p>Snapshot " << escape(string(packet.at("snapshot").as_string())) << "</p>\n";
    if (kind == "review") {
        html << "<h2>Decisions</h2><table><tr><th>ID</th><th>Status</th><th>Lesson</th></tr>\n";
        html << "<div id=\"detail\">Select a decision to inspect its lesson. Approval stays in the terminal.</div>\n";
        if (packet.contains("decisions")) {
            for (const auto& item : packet.at("decisions").as_array()) {
                const auto& row = item.as_object();
                string lesson = row.contains("lesson") ? string(row.at("lesson").as_string()) : "";
                string rationale = row.contains("rationale") ? string(row.at("rationale").as_string()) : "";
                html << "<tr data-decision=\"" << escape(string(row.at("id").as_string())) << "\" data-lesson=\""
                     << escape(lesson) << "\" data-rationale=\"" << escape(rationale) << "\"><td>"
                     << escape(string(row.at("id").as_string())) << "</td><td>"
                     << escape(string(row.at("status").as_string())) << "</td><td>" << escape(lesson)
                     << "</td></tr>\n";
                if (!rationale.empty())
                    html << "<tr><td colspan=\"3\">" << escape(rationale) << "</td></tr>\n";
            }
        }
        html << "</table><p>Approve, reject, or revoke only in an interactive terminal.</p>\n";
        html << "<script>document.querySelectorAll('[data-decision]').forEach(function(row){"
                "row.addEventListener('click',function(){"
                "document.getElementById('detail').textContent=row.getAttribute('data-decision')+' '+row.getAttribute('data-lesson');"
                "});});</script>\n";
    } else {
        html << "<h2>Evidence</h2><ul>\n";
        if (packet.contains("evidence")) {
            for (const auto& item : packet.at("evidence").as_array()) {
                const auto& span = item.as_object();
                html << "<li>" << escape(string(span.at("path").as_string())) << ":"
                     << span.at("start").as_int64() << " " << escape(string(span.at("text").as_string()))
                     << "</li>\n";
            }
        }
        html << "</ul>\n<div id=\"detail\">Select a node to inspect its path and neighbors.</div>\n";
        html << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"720\" height=\"360\">\n";
        std::map<string, std::pair<int, int>> positions;
        int index = 0;
        auto place = [&](const string& path) {
            if (positions.contains(path)) return;
            positions[path] = {80 + (index % 4) * 160, 60 + (index / 4) * 80};
            ++index;
        };
        if (packet.contains("evidence"))
            for (const auto& item : packet.at("evidence").as_array())
                place(string(item.as_object().at("path").as_string()));
        if (packet.contains("structure") && packet.at("structure").as_object().contains("relationships")) {
            for (const auto& item : packet.at("structure").as_object().at("relationships").as_array()) {
                const auto& rel = item.as_object();
                place(string(rel.at("path").as_string()));
                if (rel.contains("target")) place(string(rel.at("target").as_string()));
            }
            for (const auto& item : packet.at("structure").as_object().at("relationships").as_array()) {
                const auto& rel = item.as_object();
                if (!rel.contains("target")) continue;
                auto from = positions[string(rel.at("path").as_string())];
                auto to = positions[string(rel.at("target").as_string())];
                html << "<line data-edge=\"" << escape(string(rel.at("path").as_string())) << "->"
                     << escape(string(rel.at("target").as_string())) << "\" x1=\"" << from.first
                     << "\" y1=\"" << from.second << "\" x2=\"" << to.first << "\" y2=\"" << to.second
                     << "\" stroke=\"#444\"/>\n";
            }
        }
        for (const auto& [path, point] : positions) {
            html << "<circle class=\"node\" data-node=\"" << escape(path) << "\" cx=\"" << point.first
                 << "\" cy=\"" << point.second << "\" r=\"16\" fill=\"#dbeafe\" stroke=\"#1d4ed8\"/>\n";
            html << "<text x=\"" << point.first + 20 << "\" y=\"" << point.second + 4 << "\">"
                 << escape(path) << "</text>\n";
        }
        html << "</svg>\n";
        html << "<script>document.querySelectorAll('[data-node]').forEach(function(node){"
                "node.addEventListener('click',function(){"
                "var id=node.getAttribute('data-node');"
                "var edges=[...document.querySelectorAll('[data-edge]')].filter(function(edge){"
                "return edge.getAttribute('data-edge').indexOf(id)!==-1;}).map(function(edge){"
                "return edge.getAttribute('data-edge');});"
                "document.getElementById('detail').textContent=id+(edges.length?' | '+edges.join(', '):'');"
                "});});</script>\n";
        if (packet.contains("architecture"))
            html << "<h2>Architecture</h2><pre>" << escape(json::serialize(packet.at("architecture")))
                 << "</pre>\n";
        if (packet.contains("changes"))
            html << "<h2>Changes</h2><pre>" << escape(json::serialize(packet.at("changes"))) << "</pre>\n";
    }
    html << "</body></html>\n";
    return html.str();
}
}
