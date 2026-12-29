#include "adapters/sqlite.hpp"
#include "core/call_graph.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace lore {
string scalar(Database& db, const char* sql) {
    Statement stmt(db, sql);
    if (!stmt.row()) throw Error("storage_corrupt");
    return stmt.text(0);
}

json::object object_from(const string& text, const char* error) {
    boost::system::error_code ec;
    auto parsed = json::parse(text, ec);
    if (ec || !parsed.is_object()) throw Error(error);
    return std::move(parsed.as_object());
}

namespace {
// Created by schema 5 and never written by the builds that introduced it. Only path and
// content_sha256 are used. The other columns stay null, so older builds can share the database.
constexpr auto passed_table = R"SQL(
            CREATE TABLE stat_cache(
                path TEXT PRIMARY KEY, dev INTEGER, ino INTEGER, size INTEGER,
                mtime_sec INTEGER, mtime_nsec INTEGER, ctime_sec INTEGER, ctime_nsec INTEGER,
                content_sha256 TEXT);
)SQL";
// Kept in meta.staged_digest, a column of schema 5 that is otherwise unused. Every build gives an index write a new
// generation and a purge a new project, so a write by an older build no longer matches.
constexpr auto current_state = "SELECT 'erased:' || project || ':' || generation FROM meta";
// Schema 5 stays. This table is added in place and holds only path, hashes and exclusion labels.
constexpr auto excluded_table = R"SQL(
            CREATE TABLE IF NOT EXISTS excluded_cache(
                path TEXT PRIMARY KEY, content_sha256 TEXT, reason TEXT, rule TEXT,
                line INTEGER, rules_hash TEXT);
)SQL";
}

void Database::migrate() {
    auto version = scalar(*this, "PRAGMA user_version");
    const bool created = version == "0";
    if (version == "0") {
        if (scalar(*this, "SELECT count(*) FROM sqlite_master") != "0") throw Error("storage_corrupt");
        exec("CREATE TABLE meta(project TEXT, snapshot TEXT, model TEXT, generation TEXT);"
             "INSERT INTO meta VALUES(lower(hex(randomblob(16))),'','','');"
             "CREATE VIRTUAL TABLE docs USING fts5(path,body);"
             "CREATE TABLE spans(path TEXT,line INTEGER,body TEXT,handle TEXT PRIMARY KEY,vec BLOB)");
        version = "1";
    }
    if (version == "1") {
        exec(R"SQL(
            ALTER TABLE meta ADD COLUMN changed INTEGER DEFAULT 0;
            UPDATE meta SET snapshot='';
            CREATE INDEX by_location ON spans(path,line);
            CREATE TABLE decisions(id TEXT PRIMARY KEY, status TEXT, lineage TEXT, snapshot TEXT,
                                   proposal TEXT, fingerprints TEXT, created INTEGER DEFAULT (strftime('%s','now')));
            CREATE TABLE events(id TEXT, status TEXT, snapshot TEXT, at INTEGER DEFAULT (strftime('%s','now')));
            CREATE TABLE reports(id TEXT PRIMARY KEY, snapshot TEXT, payload TEXT);
            CREATE TABLE receipts(id TEXT PRIMARY KEY, policy TEXT, expires INTEGER, projection TEXT);
            CREATE TABLE facts(revision INTEGER PRIMARY KEY, lineage TEXT, path TEXT,
                               relation TEXT, value TEXT, snapshot TEXT, superseded_by INTEGER);
            CREATE UNIQUE INDEX active ON facts(lineage,path,relation) WHERE superseded_by IS NULL;
            PRAGMA user_version=2;
        )SQL");
        version = "2";
    }
    if (version == "2") {
        exec(R"SQL(
            CREATE TABLE bindings(snapshot TEXT PRIMARY KEY, digest TEXT, payload TEXT);
            CREATE TABLE syntax_outputs(path TEXT PRIMARY KEY, key TEXT, facts TEXT);
            CREATE TABLE guard_results(id TEXT PRIMARY KEY, inputs TEXT, difference TEXT);
            PRAGMA user_version=3;
        )SQL");
        version = "3";
    }
    if (version == "3") {
        exec(R"SQL(
            ALTER TABLE meta ADD COLUMN prior_snapshot TEXT DEFAULT '';
            PRAGMA user_version=4;
        )SQL");
        version = "4";
    }
    if (version == "4") {
        exec(passed_table);
        exec(R"SQL(
            ALTER TABLE meta ADD COLUMN indexed_at_sec INTEGER DEFAULT 0;
            ALTER TABLE meta ADD COLUMN indexed_at_nsec INTEGER DEFAULT 0;
            ALTER TABLE meta ADD COLUMN index_dev INTEGER DEFAULT 0;
            ALTER TABLE meta ADD COLUMN index_ino INTEGER DEFAULT 0;
            ALTER TABLE meta ADD COLUMN index_size INTEGER DEFAULT 0;
            ALTER TABLE meta ADD COLUMN index_mtime_sec INTEGER DEFAULT 0;
            ALTER TABLE meta ADD COLUMN index_mtime_nsec INTEGER DEFAULT 0;
            ALTER TABLE meta ADD COLUMN index_ctime_sec INTEGER DEFAULT 0;
            ALTER TABLE meta ADD COLUMN index_ctime_nsec INTEGER DEFAULT 0;
            ALTER TABLE meta ADD COLUMN staged_digest TEXT DEFAULT '';
            ALTER TABLE meta ADD COLUMN git_identity TEXT DEFAULT '';
            PRAGMA user_version=5;
        )SQL");
        if (created) mark_erased();
    } else if (version != "5") {
        throw Error("unsupported_schema");
    }
    exec(excluded_table);
}

void Database::load_passed() {
    // These rows only save work. If they cannot be read or the rules differ, every check runs.
    try {
        string rules;
        Statement rows(*this, "SELECT path,COALESCE(content_sha256,'') FROM stat_cache");
        while (rows.row()) {
            // No file has an empty path, so that row names the rules the others passed.
            auto path = rows.text(0);
            if (path.empty()) rules = rows.text(1);
            else passed.hashes.emplace(std::move(path), rows.text(1));
        }
        passed.current = rules == content_rules();
        if (passed.current) {
            Statement excluded(*this, "SELECT path,COALESCE(content_sha256,''),COALESCE(reason,''),"
                                      "COALESCE(rule,''),COALESCE(line,0),COALESCE(rules_hash,'') FROM excluded_cache");
            while (excluded.row()) {
                auto path = excluded.text(0);
                if (path.empty()) continue;
                ExcludedCheck record{excluded.text(1), excluded.text(2), excluded.text(3),
                                     static_cast<size_t>(std::max(excluded.number(4), 0)), excluded.text(5)};
                if (record.sha256.size() == 64 && record.rules == content_rules())
                    passed.excluded.emplace(std::move(path), std::move(record));
            }
        }
    } catch (const Error&) {}
    if (!passed.current) {
        passed.hashes.clear();
        passed.excluded.clear();
    }
}

void Database::forget_passed() {
    // Replacing the table also repairs one that is missing or damaged.
    exec("DROP TABLE IF EXISTS stat_cache");
    exec(passed_table);
    exec("DROP TABLE IF EXISTS excluded_cache");
    exec(excluded_table);
    passed.hashes.clear();
    passed.excluded.clear();
    passed.current = false;
}

bool Database::erased() const {
    Statement mark(*this, "SELECT COALESCE(staged_digest,'') FROM meta");
    Statement state(*this, current_state);
    if (!mark.row() || !state.row()) throw Error("storage_corrupt");
    return mark.text(0) == state.text(0);
}

void Database::mark_erased() {
    exec("UPDATE meta SET staged_digest='erased:' || project || ':' || generation");
}

void Database::request_erase() {
    // Without a condition this would write even if there are none, and fail while another program is reading.
    exec("DELETE FROM receipts WHERE 1");
    leftover = scalar(*this, current_state);
}

void Database::erase() {
    if (leftover.empty()) return;
    bool done = false;
    try {
        // The answer is ready, so do not wait long for another program that is reading the database.
        sqlite3_busy_timeout(get(), 250);
        // Drops the words that deleted rows leave in the search index, then the pages that held them.
        exec("INSERT INTO docs(docs) VALUES('optimize'); VACUUM");
        // Only if something else turned on write-ahead logging: the old pages stay until all of the log is copied.
        {
            Statement log(*this, "PRAGMA wal_checkpoint(TRUNCATE)");
            done = log.row() && !log.number(0);
        }
        if (done) {
            // Not if another process has written since the commit.
            Statement mark(*this, "UPDATE meta SET staged_digest=?1 "
                                  "WHERE 'erased:' || project || ':' || generation=?1");
            mark.bind(1, leftover);
            mark.write();
        }
    } catch (const Error&) {
        done = false;
    }
    leftover.clear();
    if (std::getenv("BRANCHLORE_PROFILE")) std::fprintf(stderr, "profile_erase done=%d\n", done);
}

void Database::store_passed(const Inventory& inv) {
    if (!passed.current) forget_passed();
    Statement put(*this, "INSERT OR REPLACE INTO stat_cache(path,content_sha256) VALUES(?,?)");
    auto save = [&](const string& path, const string& hash) {
        put.bind(1, path);
        put.bind(2, hash);
        put.write();
    };
    if (!passed.current) save("", content_rules());
    for (const auto& [path, hash] : inv.hashes) {
        auto known = passed.hashes.find(path);
        if (known == passed.hashes.end() || known->second != hash) save(path, hash);
    }
    Statement drop(*this, "DELETE FROM stat_cache WHERE path=?");
    for (const auto& [path, _] : passed.hashes) {
        if (inv.hashes.contains(path)) continue;
        drop.bind(1, path);
        drop.write();
    }
    Statement put_excluded(*this, "INSERT OR REPLACE INTO excluded_cache"
                                  "(path,content_sha256,reason,rule,line,rules_hash) VALUES(?,?,?,?,?,?)");
    auto save_excluded = [&](const string& path, const ExcludedCheck& record) {
        put_excluded.bind(1, path);
        put_excluded.bind(2, record.sha256);
        put_excluded.bind(3, record.reason);
        put_excluded.bind(4, record.rule);
        put_excluded.bind(5, static_cast<int>(record.line));
        put_excluded.bind(6, record.rules);
        put_excluded.write();
    };
    for (const auto& [path, record] : inv.excluded_checks) {
        auto known = passed.excluded.find(path);
        if (known == passed.excluded.end() || known->second.sha256 != record.sha256 ||
            known->second.reason != record.reason || known->second.rule != record.rule ||
            known->second.line != record.line || known->second.rules != record.rules)
            save_excluded(path, record);
    }
    Statement drop_excluded(*this, "DELETE FROM excluded_cache WHERE path=?");
    for (const auto& [path, _] : passed.excluded) {
        if (inv.excluded_checks.contains(path)) continue;
        drop_excluded.bind(1, path);
        drop_excluded.write();
    }
}

Index refresh(Database& db, const Inventory& inv, Embeddings& embeddings, const string& match,
              const string& prefix, Spans load) {
    // In the caller's transaction, so a failed verification discards these too.
    db.store_passed(inv);
    Index result;
    string snapshot, model;
    {
        Statement meta(db, "SELECT project,snapshot,model,generation,changed FROM meta");
        if (!meta.row()) throw Error("storage_corrupt");
        result.project = meta.text(0);
        snapshot = meta.text(1);
        model = meta.text(2);
        result.generation = meta.text(3);
        result.changed = meta.number(4);
    }
    bool erase = !db.erased();
    if (snapshot != inv.snapshot || (!embeddings.key.empty() && model != embeddings.key)) {
        if (update_files(db, inv, embeddings, snapshot.empty() || model != embeddings.key)) erase = true;
        if (!erase) db.mark_erased();
        record_facts(db, inv);
        Statement meta(db, "SELECT generation,changed FROM meta");
        if (!meta.row()) throw Error("storage_corrupt");
        result.generation = meta.text(0);
        result.changed = meta.number(1);
    }
    if (erase) db.request_erase();
    ensure_call_graph(db, inv);
    if (!match.empty()) {
        Statement search(db, "SELECT path FROM docs WHERE docs MATCH ? ORDER BY bm25(docs,3,1), path");
        search.bind(1, match);
        while (search.row()) {
            auto path = search.text(0);
            if (path.starts_with(prefix)) result.lexical.push_back(std::move(path));
        }
    }
    if (load == Spans::none) return result;
    if (load == Spans::source) {
        // The inventory holds the same lines in the same order. Rows are compared with it when cited.
        for (auto it = inv.files.lower_bound(prefix); it != inv.files.end() && it->first.starts_with(prefix); ++it)
            each_line(it->second, [&](int number, string_view line) {
                result.spans.push_back({it->first, line, {}, number, {}, &it->second});
            });
        return result;
    }
    string sql = embeddings.key.empty() ? "SELECT path,body,handle,line,NULL FROM spans"
                                        : "SELECT path,body,handle,line,vec FROM spans";
    if (!prefix.empty()) sql += " WHERE path>=? AND path<?";
    sql += " ORDER BY path,line";
    Statement spans(db, sql.c_str());
    if (!prefix.empty()) {
        // Binary range over a checked prefix ending in '/' uses the by_location index.
        string end = prefix;
        ++end.back();
        spans.bind(1, prefix);
        spans.bind(2, end);
    }
    string_view path;
    while (spans.row()) {
        auto name = spans.text(0);
        if (path.data() == nullptr || path != name) path = result.storage.emplace_back(std::move(name));
        string_view body = result.storage.emplace_back(spans.text(1));
        result.spans.push_back({path, body, spans.text(2), spans.number(3), spans.vector(4), nullptr});
    }
    return result;
}
}
