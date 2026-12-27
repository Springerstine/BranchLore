#include "memory/memory.hpp"

namespace lore {
namespace {
using json::object;
using json::array;

object projection(const object& packet) {
    object result;
    for (const auto& item : packet) {
        if (item.key() == "receipt") continue;
        if (!item.value().is_array()) {
            result[item.key()] = digest(json::serialize(item.value()));
            continue;
        }
        array hashes;
        for (const auto& entry : item.value().as_array()) {
            object hash{{"full",digest(json::serialize(entry))}};
            if (item.key() == "evidence") {
                const auto& span = entry.as_object();
                hash["body"] = digest(json::serialize(array{span.at("path"),span.at("text"),span.at("kind")}));
            }
            hashes.emplace_back(hash);
        }
        result[item.key()] = hashes;
    }
    return result;
}

array changes(const object& before, const object& after, const object& packet) {
    array ops;
    for (const auto& old : before) {
        auto* now = after.if_contains(old.key());
        if (!now) {
            ops.emplace_back(object{{"op","retract"},{"field",old.key()}});
        } else if (old.value().is_array()) {
            for (auto i = old.value().as_array().size(); i > 0; --i) {
                bool retired = old.key() == "decisions" &&
                    (i > now->as_array().size() || old.value().as_array()[i-1] != now->as_array()[i-1]);
                if (retired || i > now->as_array().size())
                    ops.emplace_back(object{{"op","retract"},{"field",old.key()},{"index",i-1}});
            }
        }
    }
    for (const auto& item : after) {
        auto key = item.key();
        const auto* old = before.if_contains(key);
        if (old && *old == item.value()) continue;
        if (!old || !item.value().is_array()) {
            ops.emplace_back(object{{"op",old ? "replace" : "add"},{"field",key},{"value",packet.at(key)}});
            continue;
        }
        const auto& previous = old->as_array();
        const auto& current = item.value().as_array();
        for (size_t i = 0; i < current.size(); ++i) {
            if (i < previous.size() && previous[i] == current[i]) continue;
            bool add = i >= previous.size() || key == "decisions";
            auto entry = packet.at(key).as_array()[i];
            bool citation = !add && key == "evidence" &&
                previous[i].as_object().at("body") == current[i].as_object().at("body");
            if (citation) {
                for (auto field : {"path","text","kind"}) entry.as_object().erase(field);
            }
            ops.emplace_back(object{{"op",add ? "add" : citation ? "citation" : "replace"},
                                    {"field",key},{"index",i},{"value",entry}});
        }
    }
    return ops;
}
}

json::object continuation(Database& db, const Project& project, const object& args, object packet) {
    object query;
    for (auto key : {"task","view","to","anchors","budget","phase","proposed_changes","since","since_mode","records"})
        if (auto* value = args.if_contains(key)) query[key] = *value;
    auto policy = digest(json::serialize(array{"delta-v1",query,project.retrieval,project.graph,project.memory,
                                               project.contrast,project.traces}));
    auto current = projection(packet);
    db.exec("DELETE FROM receipts WHERE expires<=strftime('%s','now') OR rowid IN "
            "(SELECT rowid FROM receipts ORDER BY rowid DESC LIMIT -1 OFFSET 63)");
    auto id = scalar(db,"SELECT lower(hex(randomblob(16)))");
    packet["receipt"] = id;
    // CLI and MCP append a trailing newline, so a full packet or a delta must leave one byte.
    const auto budget = static_cast<size_t>(args.at("budget").as_object().at("bytes").as_int64());
    auto fits = [&](const object& result) { return json::serialize(result).size() + 1 <= budget; };
    if (!fits(packet))
        throw Error("budget_too_small");
    if (args.contains("prior_receipt")) {
        Statement find(db,"SELECT projection FROM receipts WHERE id=? AND policy=?");
        find.bind(1,field(args,"prior_receipt",128));
        find.bind(2,policy);
        if (find.row()) {
            object delta{{"type","delta"}, {"schema_version",1}, {"receipt",id}, {"cost",packet.at("cost")},
                         {"operations",changes(object_from(find.text(0)),current,packet)}};
            if (fits(delta))
                packet = std::move(delta);
        }
    }
    Statement save(db,"INSERT INTO receipts VALUES(?,?,strftime('%s','now')+900,?)");
    save.bind(1,id);
    save.bind(2,policy);
    save.bind(3,json::serialize(current));
    save.write();
    return packet;
}
}
