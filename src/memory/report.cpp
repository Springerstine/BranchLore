#include "memory/memory.hpp"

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

string render_report(const json::object& packet, const string& kind) {
    std::ostringstream html;
    html << "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>BranchLore "
         << escape(kind) << " report</title></head><body>\n";
    html << "<h1>BranchLore " << escape(kind) << " report</h1>\n";
    if (packet.contains("snapshot"))
        html << "<p>Snapshot " << escape(string(packet.at("snapshot").as_string())) << "</p>\n";
    if (kind == "review") {
        html << "<h2>Decisions</h2><table><tr><th>ID</th><th>Status</th></tr>\n";
        if (packet.contains("decisions")) {
            for (const auto& item : packet.at("decisions").as_array()) {
                const auto& row = item.as_object();
                html << "<tr><td>" << escape(string(row.at("id").as_string())) << "</td><td>"
                     << escape(string(row.at("status").as_string())) << "</td></tr>\n";
            }
        }
        html << "</table><p>Approve, reject, or revoke only in an interactive terminal.</p>\n";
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
        html << "</ul>\n<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"640\" height=\"240\">\n";
        int y = 20;
        if (packet.contains("structure") && packet.at("structure").as_object().contains("relationships")) {
            for (const auto& item : packet.at("structure").as_object().at("relationships").as_array()) {
                const auto& rel = item.as_object();
                html << "<text x=\"10\" y=\"" << y << "\">" << escape(string(rel.at("path").as_string()));
                if (rel.contains("target")) html << " -&gt; " << escape(string(rel.at("target").as_string()));
                html << "</text>\n";
                y += 16;
                if (y > 220) break;
            }
        } else if (packet.contains("evidence")) {
            for (const auto& item : packet.at("evidence").as_array()) {
                html << "<text x=\"10\" y=\"" << y << "\">"
                     << escape(string(item.as_object().at("path").as_string())) << "</text>\n";
                y += 16;
                if (y > 220) break;
            }
        }
        html << "</svg>\n";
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
