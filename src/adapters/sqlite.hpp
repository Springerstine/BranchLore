#pragma once
#include "core/project.hpp"

#include <sqlite3.h>
#include <cstring>

namespace lore {
class Database {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{nullptr, sqlite3_close};
    PassedChecks passed;
    // The state to mark as erased once erase() is done, or empty if nothing has to be erased.
    string leftover;
    void load_passed();
public:
    explicit Database(const fs::path& path) {
        sqlite3* raw = nullptr;
        const auto db_path = utf8_path(path);
        int rc = sqlite3_open_v2(db_path.c_str(), &raw,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW, nullptr);
        db.reset(raw);
        if (rc != SQLITE_OK || sqlite3_busy_timeout(raw, 3000) != SQLITE_OK)
            throw Error("storage_unavailable");
        exec("PRAGMA trusted_schema=OFF; PRAGMA secure_delete=ON;"
             "PRAGMA cache_size=-16000; PRAGMA temp_store=MEMORY; PRAGMA mmap_size=268435456;"
             "BEGIN IMMEDIATE");
        migrate();
        // bind() names the folder after the root it belongs to.
        passed.project = utf8_path(path.parent_path().filename());
        load_passed();
    }
    void migrate();
    const PassedChecks& passed_checks() const { return passed; }
    // Keeps the hashes of files this scan found eligible, the metadata of content-filter
    // exclusions, and forgets all others.
    void store_passed(const Inventory&);
    void forget_passed();
    // Whether the last write was by a build that erases, and it finished. Any index write by another build ends this.
    bool erased() const;
    void mark_erased();
    // Asks for erase() to run after COMMIT.
    void request_erase();
    // Rewrites the file, so that no deleted text stays in it. If that fails, the next query tries again.
    void erase();
    sqlite3* get() const { return db.get(); }
    void exec(const char* sql) {
        if (sqlite3_exec(get(), sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
            const int rc = sqlite3_errcode(get());
            if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) throw Error("storage_busy");
            throw Error("storage_unavailable");
        }
    }
};

class Statement {
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt{nullptr, sqlite3_finalize};
    void check(int rc) {
        if (rc != SQLITE_OK) throw Error("storage_unavailable");
    }
public:
    Statement(const Database& db, const char* sql) {
        sqlite3_stmt* raw = nullptr;
        check(sqlite3_prepare_v2(db.get(), sql, -1, &raw, nullptr));
        stmt.reset(raw);
    }
    void bind(int n, string_view s) {
        // A null pointer would store NULL rather than an empty string.
        check(sqlite3_bind_text(stmt.get(), n, s.data() ? s.data() : "", static_cast<int>(s.size()), SQLITE_TRANSIENT));
    }
    void bind(int n, int i) { check(sqlite3_bind_int(stmt.get(), n, i)); }
    void bind(int n, const std::vector<float>& v) {
        check(sqlite3_bind_blob(stmt.get(), n, v.data(), static_cast<int>(v.size() * sizeof(float)),
                                SQLITE_TRANSIENT));
    }
    bool row() {
        int rc = sqlite3_step(stmt.get());
        if (rc == SQLITE_ROW) return true;
        if (rc != SQLITE_DONE) throw Error("storage_unavailable");
        return false;
    }
    void reset() { check(sqlite3_reset(stmt.get())); }
    void write() {
        if (row()) throw Error("storage_unavailable");
        reset();
    }
    string text(int i) {
        auto ptr = sqlite3_column_text(stmt.get(), i);
        if (!ptr) throw Error("storage_corrupt");
        return {reinterpret_cast<const char*>(ptr), static_cast<size_t>(sqlite3_column_bytes(stmt.get(), i))};
    }
    int number(int i) { return sqlite3_column_int(stmt.get(), i); }
    std::vector<float> vector(int i) {
        int bytes = sqlite3_column_bytes(stmt.get(), i);
        if (bytes % sizeof(float)) throw Error("storage_corrupt");
        std::vector<float> result(bytes / sizeof(float));
        if (bytes) std::memcpy(result.data(), sqlite3_column_blob(stmt.get(), i), bytes);
        return result;
    }
};

string scalar(Database&, const char* sql);
json::object object_from(const string&, const char* error = "storage_corrupt");
// Returns whether it removed a file that is now excluded, so that its text must not stay in the database file.
bool update_files(Database&, const Inventory&, Embeddings&, bool replace);
// Removes the files that are now excluded, for a command that reads no index. Returns whether there were any.
bool drop_excluded(Database&, const Inventory&);
void record_facts(Database&, const Inventory&);
json::array history(Database&, const Inventory&, const std::vector<const Span*>&);
}
