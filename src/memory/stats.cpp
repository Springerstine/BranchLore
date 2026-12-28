#include "memory/stats.hpp"

#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <ctime>
#include <cstdlib>
#include <set>
#include "adapters/posix.hpp"

namespace lore {
using json::array;
using json::object;

namespace {
constexpr int version = 1;
constexpr int64_t pause = 30 * 60;      // Commands with less time than this between them are one session.
constexpr int kept = 20, shown = 5;     // Sessions stored, and listed in a report.
constexpr int64_t most = int64_t{1} << 53;      // No count or time comes near this, and JSON readers keep it exact.

fs::path file_of(const Project& project) { return project.database.parent_path() / "stats.sqlite"; }

bool recording() {
    const char* value = std::getenv("BRANCHLORE_STATS");
    return !value || string_view(value) != "0";
}

struct Failed {};

// Unlike Database, this never waits long and never repairs anything.
class Counts {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{nullptr, sqlite3_close};
public:
    Counts(const fs::path& path, int flags, int wait) {
        std::error_code ec;
        const auto status = fs::symlink_status(path, ec);
        if (fs::exists(status) && !fs::is_regular_file(status)) throw Failed{};
        sqlite3* raw = nullptr;
        const auto db_path = utf8_path(path);
        const int rc = sqlite3_open_v2(db_path.c_str(), &raw, flags | SQLITE_OPEN_NOFOLLOW, nullptr);
        db.reset(raw);
        if (rc != SQLITE_OK || sqlite3_busy_timeout(raw, wait) != SQLITE_OK) throw Failed{};
        exec("PRAGMA trusted_schema=OFF");
    }
    sqlite3* get() const { return db.get(); }
    void exec(const char* sql) {
        if (sqlite3_exec(get(), sql, nullptr, nullptr, nullptr) != SQLITE_OK) throw Failed{};
    }
};

class Row {
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt{nullptr, sqlite3_finalize};
public:
    Row(const Counts& db, const char* sql, std::initializer_list<int64_t> values = {}, string_view name = {}) {
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db.get(), sql, -1, &raw, nullptr) != SQLITE_OK) throw Failed{};
        stmt.reset(raw);
        int n = 0;
        for (auto value : values) if (sqlite3_bind_int64(raw, ++n, value) != SQLITE_OK) throw Failed{};
        if (!name.empty() && sqlite3_bind_text(raw, ++n, name.data(), static_cast<int>(name.size()), SQLITE_STATIC) != SQLITE_OK) throw Failed{};
    }
    bool next() {
        const int rc = sqlite3_step(stmt.get());
        if (rc != SQLITE_ROW && rc != SQLITE_DONE) throw Failed{};
        return rc == SQLITE_ROW;
    }
    int64_t number(int i) const { return sqlite3_column_int64(stmt.get(), i); }
    // For a report. The file can have been changed by something else.
    int64_t count(int i) const {
        const auto value = number(i);
        if (sqlite3_column_type(stmt.get(), i) != SQLITE_INTEGER || value < 0 || value > most) throw Failed{};
        return value;
    }
    string text(int i) const {
        auto* value = sqlite3_column_text(stmt.get(), i);
        return value ? string(reinterpret_cast<const char*>(value), static_cast<size_t>(sqlite3_column_bytes(stmt.get(), i))) : string{};
    }
};

int64_t one(const Counts& db, const char* sql) {
    Row row(db, sql);
    return row.next() ? row.number(0) : 0;
}

#define BRANCHLORE_COUNTS "queries INTEGER NOT NULL DEFAULT 0,errors INTEGER NOT NULL DEFAULT 0,served INTEGER NOT NULL DEFAULT 0," \
                          "whole INTEGER NOT NULL DEFAULT 0,top INTEGER NOT NULL DEFAULT 0"
#define BRANCHLORE_ADD "queries=queries+?1,errors=errors+?2,served=served+?3,whole=whole+?4,top=top+?5"

string iso(int64_t seconds) {
    const auto when = static_cast<std::time_t>(seconds);
    std::tm utc{};
    char out[32];
    if (!gmtime_r(&when, &utc) || !std::strftime(out, sizeof out, "%Y-%m-%dT%H:%M:%SZ", &utc)) return {};
    return out;
}

// The columns queries, errors, served, whole and top from column `at`.
object counts(const Row& row, int at) {
    const auto served = row.count(at + 2), whole = row.count(at + 3), top = row.count(at + 4);
    if (top > whole) throw Failed{};    // It is a part of it.
    return {{"queries", row.count(at)}, {"errors", row.count(at + 1)}, {"served_bytes", served}, {"served_tokens", served / 4},
            {"baseline_bytes", whole}, {"baseline_tokens", whole / 4}, {"saved_tokens", (whole - served) / 4},
            {"top_file_bytes", top}, {"saved_tokens_top_file", (top - served) / 4}};
}
}

bool answers(string_view operation) {
    static constexpr std::array<string_view, 9> names{"context", "search", "explore", "expand", "slice", "impact", "path", "explain", "task_context"};
    return std::ranges::find(names, operation) != names.end();
}

Quoted measure(const Inventory& inv, const object& packet) {
    Quoted out;
    std::set<string, std::less<>> seen;
    auto add = [&](string_view path) {
        auto file = inv.files.find(string(path));
        if (file == inv.files.end() || !seen.emplace(path).second) return;
        const auto size = static_cast<int64_t>(file->second.size());
        out.all += size;
        if (!out.first) out.first = size;
    };
    // Whatever has a path and a text quotes that file. Compact rows are [path, line, text].
    auto walk = [&](auto&& self, const json::value& value, int depth) -> void {
        if (depth > 8) return;
        if (auto* item = value.if_object()) {
            auto *path = item->if_contains("path"), *text = item->if_contains("text");
            if (path && text && path->is_string() && text->is_string()) add(path->as_string());
            for (const auto& [_, part] : *item) if (part.is_structured()) self(self, part, depth + 1);
        } else if (auto* row = value.if_array()) {
            if (row->size() == 3 && (*row)[0].is_string() && (*row)[1].is_number() && (*row)[2].is_string()) add((*row)[0].as_string());
            for (const auto& part : *row) if (part.is_structured()) self(self, part, depth + 1);
        }
    };
    // The first file is the first one in the evidence, and not one that stands before it.
    if (auto* evidence = packet.if_contains("evidence")) walk(walk, *evidence, 0);
    walk(walk, packet, 0);
    return out;
}

Usage::Usage(const Project& project, bool mcp) : file(file_of(project)), mcp(mcp) {}

void Usage::add(string_view operation, size_t served, bool error, Quoted quoted) noexcept try {
    if (!recording()) return;
    std::lock_guard lock(mutex);
    // The answer was already sent. Commands that end at the same time wait for each other, and no longer than this.
    Counts db(file, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, 50);
    // A crash can lose these counts. They are not worth waiting for the disk.
    db.exec("PRAGMA synchronous=OFF; BEGIN IMMEDIATE");
    const auto now = static_cast<int64_t>(std::time(nullptr));
    const auto found = one(db, "PRAGMA user_version");
    if (!found && !one(db, "SELECT count(*) FROM sqlite_master"))
        db.exec("CREATE TABLE total(id INTEGER PRIMARY KEY CHECK(id=1),since INTEGER NOT NULL,sessions INTEGER NOT NULL DEFAULT 0," BRANCHLORE_COUNTS ");"
                "CREATE TABLE operations(name TEXT PRIMARY KEY," BRANCHLORE_COUNTS ");"
                "CREATE TABLE sessions(id INTEGER PRIMARY KEY AUTOINCREMENT,mcp INTEGER NOT NULL,started INTEGER NOT NULL,last INTEGER NOT NULL," BRANCHLORE_COUNTS ");"
                "INSERT INTO total(id,since) VALUES(1,strftime('%s','now'));"
                // A purge deletes this file. A server that still runs must not find its session's number in the next one.
                "INSERT INTO sqlite_sequence(name,seq) SELECT 'sessions',CAST((julianday('now')-2440587.5)*86400000 AS INTEGER)*1000+abs(random()%1000);"
                "PRAGMA user_version=1");
    else if (found != version) return;
    auto current = session;     // Only kept when all of this is stored. Another server can get the number of a row that is not.
    if (mcp) {
        // The row is gone after a purge, or after many newer sessions.
        if (!Row(db, "SELECT 1 FROM sessions WHERE id=?1", {current}).next()) current = 0;
    } else {
        Row last(db, "SELECT id FROM sessions WHERE mcp=0 AND last>?1 ORDER BY id DESC LIMIT 1", {now - pause});
        current = last.next() ? last.number(0) : 0;
    }
    if (!current) {
        Row(db, "INSERT INTO sessions(mcp,started,last) VALUES(?1,?2,?2)", {mcp, now}).next();
        current = sqlite3_last_insert_rowid(db.get());
        db.exec("UPDATE total SET sessions=sessions+1");
        // Old sessions stay part of the totals.
        Row(db, "DELETE FROM sessions WHERE id<=(SELECT max(id) FROM sessions)-?1", {kept}).next();
    }
    const std::initializer_list<int64_t> values{answers(operation), error, static_cast<int64_t>(served), quoted.all, quoted.first};
    Row(db, "UPDATE total SET " BRANCHLORE_ADD, values).next();
    Row(db, "INSERT OR IGNORE INTO operations(name) VALUES(?1)", {}, operation).next();
    Row(db, "UPDATE operations SET " BRANCHLORE_ADD " WHERE name=?6", values, operation).next();
    Row(db, "UPDATE sessions SET last=?6," BRANCHLORE_ADD " WHERE id=?7",
        {answers(operation), error, static_cast<int64_t>(served), quoted.all, quoted.first, now, current}).next();
    db.exec("COMMIT");
    session = current;
} catch (...) {
}

object usage_report(const Project& project) {
    object out{{"schema_version", 1}, {"recording", recording()},
               {"about", "served_bytes: all that answers and errors sent. baseline_bytes: the full size of every file that an answer quotes, once "
                         "for each answer. top_file_bytes: only the first of them. Tokens are bytes / 4. Counts stay on this computer."}};
    const auto file = file_of(project);
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(file, ec))) {
        out["available"] = false;
        out["reason"] = "no_statistics";
        return out;
    }
    try {
        Counts db(file, SQLITE_OPEN_READONLY, 250);
        if (one(db, "PRAGMA user_version") > version) {
            out["available"] = false;
            out["reason"] = "newer_statistics";
            return out;
        }
        Row total(db, "SELECT since,sessions,queries,errors,served,whole,top FROM total");
        if (!total.next()) throw Failed{};
        auto sum = counts(total, 2);
        sum["since"] = iso(total.count(0));
        sum["sessions"] = total.count(1);
        object operations;
        Row by(db, "SELECT name,queries,errors,served,whole,top FROM operations ORDER BY name LIMIT 32");
        while (by.next())
            operations[by.text(0)] = object{{"queries", by.count(1)}, {"errors", by.count(2)}, {"served_bytes", by.count(3)}, {"baseline_bytes", by.count(4)}};
        array sessions;
        Row each(db, "SELECT mcp,started,last,queries,errors,served,whole,top FROM sessions ORDER BY last DESC,id DESC LIMIT ?1", {shown});
        while (each.next()) {
            object row{{"source", each.count(0) ? "mcp" : "cli"}, {"started", iso(each.count(1))}, {"last", iso(each.count(2))}};
            for (auto& [key, value] : counts(each, 3)) row[key] = value;
            sessions.push_back(std::move(row));
        }
        out["available"] = true;
        out["total"] = std::move(sum);
        out["operations"] = std::move(operations);
        out["sessions"] = std::move(sessions);
    } catch (const Failed&) {
        out["available"] = false;
        out["reason"] = "statistics_unreadable";
    }
    return out;
}

void forget_usage(const Project& project) noexcept {
    for (string_view end : {"", "-journal"}) {
        std::error_code ec;
        fs::remove(file_of(project).string() + string(end), ec);
    }
}
}
