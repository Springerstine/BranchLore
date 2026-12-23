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
    } else if (version != "5") {
        throw Error("unsupported_schema");
    }
}

StatCache load_stat_cache(Database& db) {
    StatCache cache;
    Statement meta(db, "SELECT indexed_at_sec,indexed_at_nsec,index_dev,index_ino,index_size,"
                       "index_mtime_sec,index_mtime_nsec,index_ctime_sec,index_ctime_nsec,"
                       "staged_digest,git_identity FROM meta");
    if (!meta.row()) throw Error("storage_corrupt");
    cache.indexed_at_sec = meta.number64(0);
    cache.indexed_at_nsec = meta.number64(1);
    cache.index.dev = static_cast<uint64_t>(meta.number64(2));
    cache.index.ino = static_cast<uint64_t>(meta.number64(3));
    cache.index.size = static_cast<uint64_t>(meta.number64(4));
    cache.index.mtime_sec = meta.number64(5);
    cache.index.mtime_nsec = meta.number64(6);
    cache.index.ctime_sec = meta.number64(7);
    cache.index.ctime_nsec = meta.number64(8);
    cache.staged_digest = meta.text(9);
    cache.git_identity = meta.text(10);
    cache.have_index = cache.index.ino != 0 || cache.index.size != 0;
    Statement rows(db, "SELECT path,dev,ino,size,mtime_sec,mtime_nsec,ctime_sec,ctime_nsec,content_sha256 FROM stat_cache");
    while (rows.row()) {
        FileStat st;
        st.dev = static_cast<uint64_t>(rows.number64(1));
        st.ino = static_cast<uint64_t>(rows.number64(2));
        st.size = static_cast<uint64_t>(rows.number64(3));
        st.mtime_sec = rows.number64(4);
        st.mtime_nsec = rows.number64(5);
        st.ctime_sec = rows.number64(6);
        st.ctime_nsec = rows.number64(7);
        st.sha256 = rows.text(8);
        cache.files.emplace(rows.text(0), std::move(st));
    }
    return cache;
}

void save_stat_cache(Database& db, const Inventory& inv) {
    db.exec("DELETE FROM stat_cache");
    Statement put(db, "INSERT INTO stat_cache VALUES(?,?,?,?,?,?,?,?,?)");
    for (const auto& [path, st] : inv.stats) {
        if (!inv.files.contains(path)) continue;
        put.bind(1, path);
        put.bind64(2, static_cast<int64_t>(st.dev));
        put.bind64(3, static_cast<int64_t>(st.ino));
        put.bind64(4, static_cast<int64_t>(st.size));
        put.bind64(5, st.mtime_sec);
        put.bind64(6, st.mtime_nsec);
        put.bind64(7, st.ctime_sec);
        put.bind64(8, st.ctime_nsec);
        put.bind(9, st.sha256.empty() ? digest(inv.files.at(path)) : st.sha256);
        put.write();
    }
    Statement meta(db, "UPDATE meta SET indexed_at_sec=?,indexed_at_nsec=?,index_dev=?,index_ino=?,index_size=?,"
                       "index_mtime_sec=?,index_mtime_nsec=?,index_ctime_sec=?,index_ctime_nsec=?,"
                       "staged_digest=?,git_identity=?");
    meta.bind64(1, inv.scanned_at_sec);
    meta.bind64(2, inv.scanned_at_nsec);
    meta.bind64(3, static_cast<int64_t>(inv.index_stat.dev));
    meta.bind64(4, static_cast<int64_t>(inv.index_stat.ino));
    meta.bind64(5, static_cast<int64_t>(inv.index_stat.size));
    meta.bind64(6, inv.index_stat.mtime_sec);
    meta.bind64(7, inv.index_stat.mtime_nsec);
    meta.bind64(8, inv.index_stat.ctime_sec);
    meta.bind64(9, inv.index_stat.ctime_nsec);
    meta.bind(10, inv.staged_digest);
    meta.bind(11, inv.git_identity);
    meta.write();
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
