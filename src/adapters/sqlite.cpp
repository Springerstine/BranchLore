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
void create_stat_cache(Database& db) {
    db.exec("DROP TABLE IF EXISTS stat_cache;"
            "CREATE TABLE stat_cache("
            "path TEXT PRIMARY KEY, dev INTEGER, ino INTEGER, size INTEGER,"
            "mtime_sec INTEGER, mtime_nsec INTEGER, ctime_sec INTEGER, ctime_nsec INTEGER,"
            "indexed_sec INTEGER, indexed_nsec INTEGER, content_sha256 TEXT)");
}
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
        exec(R"SQL(
            CREATE TABLE stat_cache(
                path TEXT PRIMARY KEY, dev INTEGER, ino INTEGER, size INTEGER,
                mtime_sec INTEGER, mtime_nsec INTEGER, ctime_sec INTEGER, ctime_nsec INTEGER,
                content_sha256 TEXT);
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
        version = "5";
    }
    if (version == "5") {
        // Version 5 created the table but nothing filled it. Its meta columns stay unused.
        create_stat_cache(*this);
        exec("ALTER TABLE meta ADD COLUMN stat_policy TEXT DEFAULT ''; PRAGMA user_version=6");
    } else if (version != "6") {
        throw Error("unsupported_schema");
    }
}

StatCache load_stat_cache(Database& db) {
    StatCache cache;
    // The cache only saves work. Rows that cannot be read are dropped and every file is read again.
    try {
        if (scalar(db, "SELECT COALESCE(stat_policy,'') FROM meta") != stat_policy()) {
            cache.replace = true;
            return cache;
        }
        Statement rows(db, "SELECT path,dev,ino,size,mtime_sec,mtime_nsec,ctime_sec,ctime_nsec,"
                           "indexed_sec,indexed_nsec,COALESCE(content_sha256,'') FROM stat_cache");
        while (rows.row()) {
            Reading reading;
            reading.stat.dev = static_cast<uint64_t>(rows.number64(1));
            reading.stat.ino = static_cast<uint64_t>(rows.number64(2));
            reading.stat.size = static_cast<uint64_t>(rows.number64(3));
            reading.stat.mtime = {rows.number64(4), rows.number64(5)};
            reading.stat.ctime = {rows.number64(6), rows.number64(7)};
            reading.indexed = {rows.number64(8), rows.number64(9)};
            reading.sha256 = rows.text(10);
            cache.files[rows.text(0)].reading = std::move(reading);
        }
        Statement docs(db, "SELECT path,body FROM docs");
        while (docs.row())
            if (auto row = cache.files.find(docs.text(0)); row != cache.files.end())
                row->second.text = docs.text(1);
    } catch (const Error&) {
        create_stat_cache(db);
        cache.files.clear();
        cache.replace = true;
    }
    return cache;
}

StatWrites save_stat_cache(Database& db, const Inventory& inv, const StatCache& cache) {
    StatWrites writes;
    if (cache.replace) {
        db.exec("DELETE FROM stat_cache");
        Statement policy(db, "UPDATE meta SET stat_policy=?");
        policy.bind(1, stat_policy());
        policy.write();
    }
    // A file that is still racy gets no row, so it costs a read but never a repeated write.
    Statement put(db, "INSERT OR REPLACE INTO stat_cache VALUES(?,?,?,?,?,?,?,?,?,?,?)");
    for (const auto& [path, reading] : inv.readings) {
        auto row = cache.files.find(path);
        if (row != cache.files.end() && row->second.reading.indexed == reading.indexed) continue;
        if (!settled(reading)) continue;
        put.bind(1, path);
        put.bind64(2, static_cast<int64_t>(reading.stat.dev));
        put.bind64(3, static_cast<int64_t>(reading.stat.ino));
        put.bind64(4, static_cast<int64_t>(reading.stat.size));
        put.bind64(5, reading.stat.mtime.sec);
        put.bind64(6, reading.stat.mtime.nsec);
        put.bind64(7, reading.stat.ctime.sec);
        put.bind64(8, reading.stat.ctime.nsec);
        put.bind64(9, reading.indexed.sec);
        put.bind64(10, reading.indexed.nsec);
        put.bind(11, reading.sha256);
        put.write();
        ++writes.stored;
    }
    Statement drop(db, "DELETE FROM stat_cache WHERE path=?");
    for (const auto& [path, _] : cache.files) {
        auto reading = inv.readings.find(path);
        if (reading != inv.readings.end() && settled(reading->second)) continue;
        drop.bind(1, path);
        drop.write();
        ++writes.dropped;
    }
    return writes;
}

Index refresh(Database& db, const Inventory& inv, Embeddings& embeddings, const string& match,
              const string& prefix, bool defer_spans) {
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
    if (defer_spans) return result;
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
    while (spans.row())
        result.spans.push_back({spans.text(0), spans.text(1), spans.text(2), spans.number(3), spans.vector(4)});
    return result;
}
}
