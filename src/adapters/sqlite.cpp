#include "adapters/sqlite.hpp"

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
}

void Database::migrate() {
    auto version = scalar(*this, "PRAGMA user_version");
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
    } else if (version != "5") {
        throw Error("unsupported_schema");
    }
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
    } catch (const Error&) {}
    if (!passed.current) passed.hashes.clear();
}

void Database::forget_passed() {
    // Replacing the table also repairs one that is missing or damaged.
    exec("DROP TABLE IF EXISTS stat_cache");
    exec(passed_table);
    passed.hashes.clear();
    passed.current = false;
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
    if (snapshot != inv.snapshot || (!embeddings.key.empty() && model != embeddings.key)) {
        update_files(db, inv, embeddings, snapshot.empty() || model != embeddings.key);
        record_facts(db, inv);
        Statement meta(db, "SELECT generation,changed FROM meta");
        if (!meta.row()) throw Error("storage_corrupt");
        result.generation = meta.text(0);
        result.changed = meta.number(1);
    }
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
