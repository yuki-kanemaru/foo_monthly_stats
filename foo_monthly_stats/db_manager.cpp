// Built without the precompiled header: shared with the unit tests.
#include "db_manager.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace fms
{

    // -----------------------------------------------------------------------
    // DbManager
    // -----------------------------------------------------------------------

    static DbManager g_instance;

    static std::string columnText(sqlite3_stmt *stmt, int column)
    {
        const unsigned char *text = sqlite3_column_text(stmt, column);
        return text ? reinterpret_cast<const char *>(text) : "";
    }

    static bool execSql(sqlite3 *db, const char *sql)
    {
        return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
    }

    // Commits, or rolls back if ok is false or the commit itself fails.
    static bool finishTransaction(sqlite3 *db, bool ok, const char *what)
    {
        if (ok && execSql(db, "COMMIT;"))
            return true;
        dbLog(std::string("foo_monthly_stats: ") + what + " failed, rolled back: " + sqlite3_errmsg(db));
        execSql(db, "ROLLBACK;");
        return false;
    }

    DbManager &DbManager::get() { return g_instance; }

    DbManager::DbManager() = default;

    DbManager::~DbManager() { close(); }

    bool DbManager::open(const char *dbPath)
    {
        if (m_opened)
            return true;

        int rc = sqlite3_open(dbPath, &m_db);
        if (rc != SQLITE_OK)
        {
            dbLog(std::string("foo_monthly_stats: sqlite3_open failed: ") + sqlite3_errmsg(m_db));
            sqlite3_close(m_db);
            m_db = nullptr;
            return false;
        }

        // Wait instead of failing at once when another program is using the database
        sqlite3_busy_timeout(m_db, 3000);

        // Performance settings
        sqlite3_exec(m_db, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
        sqlite3_exec(m_db, "PRAGMA synchronous=NORMAL;", nullptr, nullptr, nullptr);

        if (!ensureSchema())
        {
            sqlite3_close(m_db);
            m_db = nullptr;
            return false;
        }

        m_running = true;
        m_thread = std::thread(&DbManager::workerThread, this);
        m_opened = true;
        return true;
    }

    void DbManager::close()
    {
        if (!m_opened)
            return;
        {
            std::unique_lock<std::mutex> lk(m_mutex);
            m_running = false;
            m_cv.notify_all();
        }
        if (m_thread.joinable())
            m_thread.join();
        if (m_db)
        {
            sqlite3_close(m_db);
            m_db = nullptr;
        }
        m_opened = false;
    }

    void DbManager::postPlay(const TrackInfo &info)
    {
        if (!m_opened)
            return;
        {
            std::unique_lock<std::mutex> lk(m_mutex);
            m_queue.push(info);
        }
        m_cv.notify_one();
    }

    bool DbManager::refreshPeriod(const std::string &period, bool isYear)
    {
        std::lock_guard<std::mutex> lock(m_dbMutex);
        if (!m_db)
            return false;

        // Determine mode from period string length: 4=Year, 7=Month, 10=Day
        bool isDay = (period.size() == 10);

        // DELETE と再集計を1トランザクションにまとめ、失敗時は元に戻す
        if (!execSql(m_db, "BEGIN IMMEDIATE;"))
        {
            dbLog(std::string("foo_monthly_stats: refreshPeriod could not start: ") + sqlite3_errmsg(m_db));
            return false;
        }
        bool ok = true;

        // 1. Delete existing monthly_count entries for this period
        {
            sqlite3_stmt *stmt = nullptr;
            const char *sql = isYear
                                  ? "DELETE FROM monthly_count WHERE SUBSTR(ymd, 1, 4) = ?"
                              : isDay
                                  ? "DELETE FROM monthly_count WHERE ymd = ?"
                                  : "DELETE FROM monthly_count WHERE SUBSTR(ymd, 1, 7) = ?";
            if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK)
            {
                // For year/month: period already has the right format for SUBSTR comparison
                sqlite3_bind_text(stmt, 1, period.c_str(), -1, SQLITE_TRANSIENT);
                if (sqlite3_step(stmt) != SQLITE_DONE)
                    ok = false;
                sqlite3_finalize(stmt);
            }
            else
                ok = false;
        }

        // 2. Recalculate from play_log
        //    - (ymd, track_crc) 単位で集計し、主キー重複で INSERT 全体が失敗しないようにする
        //    - 曲情報はその日最後の記録（id 最大）の値を使う
        //    - play_log は1再生につき「回数用(length=0)」と「時間用(length>0)」の2行を持つため、
        //      回数は length=0 の行だけを数える
        //    - v1.0〜v1.2 は1再生を「時間用」の1行だけで記録していたので、その行は1行を1回と数える。
        //      旧形式とみなすのは次のどちらか:
        //        a) 旧スキーマからの移行時に user_version へ記録した id 以下の行
        //        b) 移行済みのDB用: 最初の length=0 の行より前で、かつ v1.2.1 の公開
        //           (2026-02-25 08:39:30 JST) より前の行。日時の条件がないと、新しいDBで
        //           最初に飛ばした曲まで数えてしまう
        if (ok)
        {
            sqlite3_stmt *stmt = nullptr;
            const char *sql =
                "INSERT INTO monthly_count(ymd, track_crc, path, title, artist, album, length_seconds, playcount, total_time_seconds)"
                " SELECT g.ymd, g.track_crc, l.path, l.title, l.artist, l.album,"
                "        g.length_seconds, g.playcount, g.total_time_seconds"
                " FROM (SELECT ymd, track_crc,"
                "              MAX(length_seconds) AS length_seconds,"
                "              SUM(CASE WHEN length_seconds = 0"
                "                OR id <= (SELECT user_version FROM pragma_user_version)"
                "                OR (played_at < 1771976370000 AND id < COALESCE("
                "                  (SELECT MIN(id) FROM play_log WHERE length_seconds = 0), 9223372036854775807))"
                "              THEN 1 ELSE 0 END) AS playcount,"
                "              SUM(length_seconds) AS total_time_seconds,"
                "              MAX(id) AS last_id"
                "       FROM (SELECT id, track_crc, length_seconds, played_at,"
                "                    strftime('%Y-%m-%d', datetime(played_at/1000, 'unixepoch', 'localtime')) AS ymd"
                "             FROM play_log)"
                "       WHERE ymd LIKE ? ESCAPE '\\'"
                "       GROUP BY ymd, track_crc) g"
                " JOIN play_log l ON l.id = g.last_id";

            if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK)
            {
                // Year: "2026-%", Month: "2026-03-%", Day: "2026-03-04" (exact)
                std::string pattern = isYear ? (period + "-%") : isDay ? period
                                                                       : (period + "-%");
                sqlite3_bind_text(stmt, 1, pattern.c_str(), -1, SQLITE_TRANSIENT);
                if (sqlite3_step(stmt) != SQLITE_DONE)
                    ok = false;
                sqlite3_finalize(stmt);
            }
            else
                ok = false;
        }

        return finishTransaction(m_db, ok, "refreshPeriod");
    }

    bool DbManager::deleteEntry(const std::string &period, const std::string &track_crc)
    {
        std::lock_guard<std::mutex> lock(m_dbMutex);
        if (!m_db)
            return false;

        sqlite3_stmt *stmt = nullptr;
        const char *sql =
            "DELETE FROM monthly_count WHERE (ymd = ?1 OR ymd LIKE ?1 || '-%') AND track_crc = ?2";
        bool ok = false;
        if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK)
        {
            sqlite3_bind_text(stmt, 1, period.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, track_crc.c_str(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (!ok)
            dbLog(std::string("foo_monthly_stats: delete failed: ") + sqlite3_errmsg(m_db));
        return ok;
    }

    double DbManager::queryTotalSeconds(const std::string &period)
    {
        std::lock_guard<std::mutex> lock(m_dbMutex);
        if (!m_db)
            return 0;

        double total = 0;
        sqlite3_stmt *stmt = nullptr;
        const char *sql =
            "SELECT SUM(total_time_seconds) FROM monthly_count WHERE ymd = ?1 OR ymd LIKE ?1 || '-%'";
        if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK)
        {
            sqlite3_bind_text(stmt, 1, period.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW)
                total = sqlite3_column_double(stmt, 0);
            sqlite3_finalize(stmt);
        }
        return total;
    }

    void DbManager::workerThread()
    {
        while (true)
        {
            TrackInfo item;
            {
                std::unique_lock<std::mutex> lk(m_mutex);
                m_cv.wait(lk, [this]
                          { return !m_queue.empty() || !m_running; });
                if (!m_running && m_queue.empty())
                    break;
                if (m_queue.empty())
                    continue;
                item = m_queue.front();
                m_queue.pop();
            }
            // Each attempt already waits for the busy timeout
            bool saved = false;
            for (int attempt = 0; attempt < 3 && !saved; ++attempt)
                saved = insertPlay(item);
            if (!saved)
                dbLog("foo_monthly_stats: a play could not be saved: " + item.title);
        }
    }

    bool DbManager::ensureSchema()
    {
        char *errmsg = nullptr;

        // Always ensure play_log exists
        sqlite3_exec(m_db,
                     "CREATE TABLE IF NOT EXISTS play_log ("
                     "  id        INTEGER PRIMARY KEY,"
                     "  track_crc TEXT NOT NULL,"
                     "  path      TEXT NOT NULL DEFAULT '',"
                     "  title     TEXT,"
                     "  artist    TEXT,"
                     "  album     TEXT,"
                     "  length_seconds REAL NOT NULL DEFAULT 0,"
                     "  played_at INTEGER NOT NULL"
                     ");"
                     "CREATE INDEX IF NOT EXISTS ix_played_at ON play_log(played_at);",
                     nullptr, nullptr, &errmsg);
        if (errmsg)
        {
            dbLog(std::string("foo_monthly_stats: play_log schema error: ") + errmsg);
            sqlite3_free(errmsg);
            return false;
        }

        // Add missing columns to play_log (ignore errors if already exists)
        sqlite3_exec(m_db, "ALTER TABLE play_log ADD COLUMN path TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
        sqlite3_exec(m_db, "ALTER TABLE play_log ADD COLUMN length_seconds REAL NOT NULL DEFAULT 0", nullptr, nullptr, nullptr);

        // -----------------------------------------------------------------------
        // Detect old schema: monthly_count with 'ym' column (pre-1.3.4)
        // -----------------------------------------------------------------------
        bool hasYmColumn = false;
        bool hasYmdColumn = false;
        bool hasTotalTime = false; // missing in v1.0-v1.2
        {
            sqlite3_stmt *info = nullptr;
            if (sqlite3_prepare_v2(m_db, "PRAGMA table_info(monthly_count)", -1, &info, nullptr) == SQLITE_OK)
            {
                while (sqlite3_step(info) == SQLITE_ROW)
                {
                    const char *col = reinterpret_cast<const char *>(sqlite3_column_text(info, 1));
                    if (!col)
                        continue;
                    if (strcmp(col, "ym") == 0)
                        hasYmColumn = true;
                    if (strcmp(col, "ymd") == 0)
                        hasYmdColumn = true;
                    if (strcmp(col, "total_time_seconds") == 0)
                        hasTotalTime = true;
                }
                sqlite3_finalize(info);
            }
        }

        if (hasYmColumn && !hasYmdColumn)
        {
            // ---------------------------------------------------------------
            // Migrate from old schema (ym TEXT PRIMARY KEY) to new (ymd TEXT)
            // Strategy: create new table, copy with ym||'-01', swap
            // ---------------------------------------------------------------
            dbLog(std::string("foo_monthly_stats: migrating monthly_count schema (ym -> ymd) ..."));

            // v1.0-v1.2 tables lack some of the columns copied below
            sqlite3_exec(m_db, "ALTER TABLE monthly_count ADD COLUMN path TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
            sqlite3_exec(m_db, "ALTER TABLE monthly_count ADD COLUMN length_seconds REAL NOT NULL DEFAULT 0", nullptr, nullptr, nullptr);
            sqlite3_exec(m_db, "ALTER TABLE monthly_count ADD COLUMN total_time_seconds REAL NOT NULL DEFAULT 0", nullptr, nullptr, nullptr);

            if (!execSql(m_db, "BEGIN IMMEDIATE;"))
            {
                dbLog(std::string("foo_monthly_stats: migration could not start: ") + sqlite3_errmsg(m_db));
                return false;
            }

            // Create new table with ymd column
            sqlite3_exec(m_db,
                         "CREATE TABLE monthly_count_new ("
                         "  ymd       TEXT NOT NULL,"
                         "  track_crc TEXT NOT NULL,"
                         "  path      TEXT NOT NULL DEFAULT '',"
                         "  title     TEXT,"
                         "  artist    TEXT,"
                         "  album     TEXT,"
                         "  length_seconds REAL NOT NULL DEFAULT 0,"
                         "  playcount INTEGER NOT NULL DEFAULT 0,"
                         "  total_time_seconds REAL NOT NULL DEFAULT 0,"
                         "  PRIMARY KEY (ymd, track_crc)"
                         ");",
                         nullptr, nullptr, &errmsg);
            if (errmsg)
            {
                dbLog(std::string("foo_monthly_stats: create new table error: ") + errmsg);
                sqlite3_free(errmsg);
                execSql(m_db, "ROLLBACK;");
                return false;
            }
            else
            {
                // Copy data: ym (YYYY-MM) -> ymd (YYYY-MM-01).
                // The old table is dropped only if every step succeeds.
                // For v1.0-v1.2, remember which play_log rows use the old format (see refreshPeriod).
                std::string markLegacy = "SELECT 1;";
                if (!hasTotalTime)
                {
                    sqlite3_stmt *last = nullptr;
                    if (sqlite3_prepare_v2(m_db, "SELECT COALESCE(MAX(id),0) FROM play_log", -1, &last, nullptr) == SQLITE_OK &&
                        sqlite3_step(last) == SQLITE_ROW)
                        markLegacy = "PRAGMA user_version=" + std::to_string(sqlite3_column_int(last, 0)) + ";";
                    sqlite3_finalize(last);
                }
                const bool ok =
                    execSql(m_db, markLegacy.c_str()) &&
                    execSql(m_db,
                            "INSERT OR IGNORE INTO monthly_count_new "
                            " SELECT ym || '-01', track_crc,"
                            "        COALESCE(path,''), title, artist, album,"
                            "        COALESCE(length_seconds,0), playcount,"
                            "        COALESCE(total_time_seconds,0)"
                            " FROM monthly_count;") &&
                    execSql(m_db, "DROP TABLE monthly_count;") &&
                    execSql(m_db, "ALTER TABLE monthly_count_new RENAME TO monthly_count;");
                if (!finishTransaction(m_db, ok, "schema migration"))
                    return false;
                dbLog("foo_monthly_stats: schema migration complete");
            }
        }
        else if (!hasYmColumn && !hasYmdColumn)
        {
            // Fresh install: create monthly_count with ymd column
            sqlite3_exec(m_db,
                         "CREATE TABLE IF NOT EXISTS monthly_count ("
                         "  ymd       TEXT NOT NULL,"
                         "  track_crc TEXT NOT NULL,"
                         "  path      TEXT NOT NULL DEFAULT '',"
                         "  title     TEXT,"
                         "  artist    TEXT,"
                         "  album     TEXT,"
                         "  length_seconds REAL NOT NULL DEFAULT 0,"
                         "  playcount INTEGER NOT NULL DEFAULT 0,"
                         "  total_time_seconds REAL NOT NULL DEFAULT 0,"
                         "  PRIMARY KEY (ymd, track_crc)"
                         ");",
                         nullptr, nullptr, &errmsg);
            if (errmsg)
            {
                dbLog(std::string("foo_monthly_stats: monthly_count schema error: ") + errmsg);
                sqlite3_free(errmsg);
            }
        }
        // else: hasYmdColumn == true → already on new schema, nothing to do

        // Add missing columns to monthly_count (ignore errors if already exists)
        sqlite3_exec(m_db, "ALTER TABLE monthly_count ADD COLUMN path TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
        sqlite3_exec(m_db, "ALTER TABLE monthly_count ADD COLUMN length_seconds REAL NOT NULL DEFAULT 0", nullptr, nullptr, nullptr);
        sqlite3_exec(m_db, "ALTER TABLE monthly_count ADD COLUMN total_time_seconds REAL NOT NULL DEFAULT 0", nullptr, nullptr, nullptr);

        // Makes the previous-period lookup fast
        execSql(m_db, "CREATE INDEX IF NOT EXISTS ix_mc_track ON monthly_count(track_crc, ymd);");

        // Create temporary table for deduplication (will be cleared after use)
        sqlite3_exec(m_db,
                     "CREATE TABLE IF NOT EXISTS monthly_count_temp ("
                     "  ymd       TEXT NOT NULL,"
                     "  track_crc TEXT NOT NULL,"
                     "  path      TEXT NOT NULL DEFAULT '',"
                     "  title     TEXT,"
                     "  artist    TEXT,"
                     "  album     TEXT,"
                     "  length_seconds REAL NOT NULL DEFAULT 0,"
                     "  playcount INTEGER NOT NULL DEFAULT 0,"
                     "  total_time_seconds REAL NOT NULL DEFAULT 0,"
                     "  PRIMARY KEY (ymd, track_crc)"
                     ");",
                     nullptr, nullptr, nullptr);

        // Remove duplicates on initialization (merge same titles by metadata)
        removeDuplicates();

        // Refuse a database that cannot store plays (e.g. not an SQLite file)
        const bool usable =
            execSql(m_db, "SELECT track_crc, path, length_seconds, played_at FROM play_log LIMIT 0;") &&
            execSql(m_db, "SELECT ymd, track_crc, path, length_seconds, playcount, total_time_seconds FROM monthly_count LIMIT 0;");
        if (!usable)
            dbLog(std::string("foo_monthly_stats: unusable database: ") + sqlite3_errmsg(m_db));
        return usable;
    }

    // Writes play_log and monthly_count together, so they cannot disagree.
    bool DbManager::insertPlay(const TrackInfo &info)
    {
        std::lock_guard<std::mutex> lock(m_dbMutex);
        if (!execSql(m_db, "BEGIN IMMEDIATE;"))
        {
            dbLog(std::string("foo_monthly_stats: could not start saving a play: ") + sqlite3_errmsg(m_db));
            return false;
        }
        bool logged = false;
        bool counted = false;

        // 1. Insert into play_log
        {
            sqlite3_stmt *stmt = nullptr;
            const char *sql =
                "INSERT INTO play_log(track_crc,path,title,artist,album,length_seconds,played_at) VALUES(?,?,?,?,?,?,?)";
            if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK)
            {
                sqlite3_bind_text(stmt, 1, info.track_crc.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, info.path.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, info.title.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 4, info.artist.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 5, info.album.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_double(stmt, 6, info.length_seconds);
                sqlite3_bind_int64(stmt, 7, info.played_at);
                logged = sqlite3_step(stmt) == SQLITE_DONE;
                sqlite3_finalize(stmt);
            }
        }

        // 2. Determine YYYY-MM-DD from played_at (local time)
        time_t t = static_cast<time_t>(info.played_at / 1000);
        struct tm local_tm;
#ifdef _WIN32
        localtime_s(&local_tm, &t);
#else
        localtime_r(&t, &local_tm);
#endif
        char ymd[11];
        strftime(ymd, sizeof(ymd), "%Y-%m-%d", &local_tm);

        // 3. Upsert into monthly_count
        {
            sqlite3_stmt *stmt = nullptr;
            const char *sql =
                "INSERT INTO monthly_count(ymd,track_crc,path,title,artist,album,length_seconds,playcount,total_time_seconds) VALUES(?,?,?,?,?,?,?,?,?)"
                " ON CONFLICT(ymd,track_crc) DO UPDATE SET playcount=playcount+excluded.playcount,"
                "  total_time_seconds=total_time_seconds+excluded.total_time_seconds,"
                "  path=excluded.path, title=excluded.title, artist=excluded.artist, album=excluded.album, length_seconds=excluded.length_seconds";
            if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK)
            {
                sqlite3_bind_text(stmt, 1, ymd, -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, info.track_crc.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, info.path.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 4, info.title.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 5, info.artist.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 6, info.album.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_double(stmt, 7, info.length_seconds);
                // playcount: 1 when on_item_played fires (length=0), 0 when on_playback_stop fires
                sqlite3_bind_int(stmt, 8, (info.length_seconds == 0.0) ? 1 : 0);
                // total_time_seconds: actual played seconds (0 on item_played, real value on stop)
                sqlite3_bind_double(stmt, 9, info.length_seconds);
                int rc = sqlite3_step(stmt);
                counted = rc == SQLITE_DONE;
                if (!counted)
                {
                    dbLog(std::string("foo_monthly_stats: monthly_count insert error: ") + sqlite3_errmsg(m_db) + " (ymd=" + ymd + ")");
                }
                sqlite3_finalize(stmt);
            }
            else
            {
                dbLog(std::string("foo_monthly_stats: monthly_count prepare error: ") + sqlite3_errmsg(m_db));
            }
        }
        return finishTransaction(m_db, logged && counted, "saving a play");
    }

    void DbManager::removeDuplicates()
    {
        if (!m_db)
            return;

        // Detect and consolidate duplicate entries with same title/artist/album but different track_crc
        // This handles the case where files were moved/renamed and acquired different CRCs

        if (!execSql(m_db, "BEGIN IMMEDIATE;"))
            return;

        // Step 1: Create a temporary table with consolidated data
        sqlite3_exec(m_db, "DELETE FROM monthly_count_temp;", nullptr, nullptr, nullptr);

        // For each group of (title, artist, album), use the first encountered track_crc as canonical
        // and sum up all playcounts and times
        const char *consolidateSql =
            "INSERT INTO monthly_count_temp "
            "SELECT ymd, "
            "       MIN(track_crc) AS track_crc,"
            "       MAX(path) AS path,"
            "       title, artist, album,"
            "       MAX(length_seconds) AS length_seconds,"
            "       SUM(playcount) AS playcount,"
            "       SUM(total_time_seconds) AS total_time_seconds"
            " FROM monthly_count"
            " WHERE title != '' AND artist != '' AND album != ''"
            " GROUP BY ymd, title, artist, album"
            " HAVING COUNT(DISTINCT track_crc) > 1";

        if (sqlite3_exec(m_db, consolidateSql, nullptr, nullptr, nullptr) != SQLITE_OK)
        {
            dbLog(std::string("foo_monthly_stats: consolidate duplicates error: ") + sqlite3_errmsg(m_db));
            sqlite3_exec(m_db, "ROLLBACK;", nullptr, nullptr, nullptr);
            return;
        }

        // Check how many duplicates we found
        int dupCount = 0;
        {
            sqlite3_stmt *stmt = nullptr;
            const char *sql = "SELECT COUNT(*) FROM monthly_count_temp;";
            if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK)
            {
                if (sqlite3_step(stmt) == SQLITE_ROW)
                {
                    dupCount = sqlite3_column_int(stmt, 0);
                }
                sqlite3_finalize(stmt);
            }
        }

        if (dupCount > 0)
        {
            // Step 2: Remove old entries for duplicated groups
            // 重複のあった (ymd, title, artist, album) の行だけを削除する。
            // ymd を条件に含めないと、重複のない別の日の同じ曲まで消えてしまう。
            bool ok = sqlite3_exec(m_db,
                                   "DELETE FROM monthly_count "
                                   " WHERE (ymd, title, artist, album) IN "
                                   "   (SELECT ymd, title, artist, album FROM monthly_count_temp);",
                                   nullptr, nullptr, nullptr) == SQLITE_OK;

            // Step 3: Insert consolidated entries
            if (ok)
                ok = sqlite3_exec(m_db,
                                  "INSERT INTO monthly_count "
                                  "  (ymd, track_crc, path, title, artist, album, length_seconds, playcount, total_time_seconds)"
                                  " SELECT ymd, track_crc, path, title, artist, album, "
                                  "        length_seconds, playcount, total_time_seconds"
                                  " FROM monthly_count_temp;",
                                  nullptr, nullptr, nullptr) == SQLITE_OK;

            if (!ok)
            {
                dbLog(std::string("foo_monthly_stats: consolidate duplicates failed, rolled back: ") + sqlite3_errmsg(m_db));
                sqlite3_exec(m_db, "ROLLBACK;", nullptr, nullptr, nullptr);
                return;
            }

            // Step 4: Clear temp table
            sqlite3_exec(m_db, "DELETE FROM monthly_count_temp;", nullptr, nullptr, nullptr);

            dbLog(std::string("foo_monthly_stats: consolidated ") + std::to_string(dupCount) + " duplicate track entries");
        }

        finishTransaction(m_db, true, "consolidating duplicates");
    }

    std::vector<MonthlyEntry> DbManager::queryMonth(const std::string &ym)
    {
        std::vector<MonthlyEntry> result;
        std::lock_guard<std::mutex> lock(m_dbMutex);
        if (!m_db)
            return result;

        // Aggregate daily rows into monthly totals
        // Use correlated subquery for prev_playcount to avoid JOIN cross-multiplication.
        // One row per track. With a single MAX(), SQLite takes the plain columns from the row
        // holding the maximum, so a retagged track shows its latest tags.
        sqlite3_stmt *stmt = nullptr;
        const char *sql =
            "SELECT c.track_crc, c.path, c.title, c.artist, c.album,"
            "       c.length_seconds,"
            "       SUM(c.playcount) AS playcount,"
            "       SUM(c.total_time_seconds) AS total_time_seconds,"
            "       COALESCE((SELECT SUM(p.playcount) FROM monthly_count p"
            "                 WHERE p.track_crc = c.track_crc AND SUBSTR(p.ymd,1,7) = ?), 0) AS prev_pc,"
            "       MAX(c.ymd)"
            " FROM monthly_count c"
            " WHERE SUBSTR(c.ymd, 1, 7) = ?"
            " GROUP BY c.track_crc"
            " HAVING SUM(c.playcount) > 0"
            " ORDER BY playcount DESC";

        // Compute previous month for delta comparison
        int year = std::stoi(ym.substr(0, 4));
        int month = std::stoi(ym.substr(5, 2));
        month--;
        if (month == 0)
        {
            month = 12;
            year--;
        }
        char prevYm[8];
        snprintf(prevYm, sizeof(prevYm), "%04d-%02d", year, month);

        if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK)
        {
            sqlite3_bind_text(stmt, 1, prevYm, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, ym.c_str(), -1, SQLITE_TRANSIENT);
            while (sqlite3_step(stmt) == SQLITE_ROW)
            {
                MonthlyEntry e;
                e.ymd = ym + "-01"; // representative date for monthly aggregate
                e.track_crc = columnText(stmt, 0);
                e.path = columnText(stmt, 1);
                e.title = columnText(stmt, 2);
                e.artist = columnText(stmt, 3);
                e.album = columnText(stmt, 4);
                e.length_seconds = sqlite3_column_double(stmt, 5);
                e.playcount = sqlite3_column_int64(stmt, 6);
                e.total_time_seconds = sqlite3_column_double(stmt, 7);
                e.prev_playcount = sqlite3_column_int64(stmt, 8);
                result.push_back(std::move(e));
            }
            sqlite3_finalize(stmt);
        }
        else
        {
            dbLog(std::string("foo_monthly_stats: queryMonth prepare error: ") + sqlite3_errmsg(m_db));
        }
        return result;
    }

    std::vector<MonthlyEntry> DbManager::queryDay(const std::string &ymd)
    {
        std::vector<MonthlyEntry> result;
        std::lock_guard<std::mutex> lock(m_dbMutex);
        if (!m_db)
            return result;

        // Single day data
        sqlite3_stmt *stmt = nullptr;
        const char *sql =
            "SELECT c.ymd, c.track_crc, c.path, c.title, c.artist, c.album, c.length_seconds, c.playcount, c.total_time_seconds,"
            "       COALESCE(p.playcount, 0) AS prev_pc"
            " FROM monthly_count c"
            " LEFT JOIN monthly_count p"
            "   ON p.track_crc = c.track_crc AND p.ymd = ?"
            " WHERE c.ymd = ? AND c.playcount > 0"
            " ORDER BY c.playcount DESC";

        // Compute previous day for delta
        int year = std::stoi(ymd.substr(0, 4));
        int month = std::stoi(ymd.substr(5, 2));
        int day = std::stoi(ymd.substr(8, 2));
        day--;
        if (day == 0)
        {
            month--;
            if (month == 0)
            {
                month = 12;
                year--;
            }
            // Quick approximation: use last day of previous month
            static const int daysInMonth[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
            int leap = ((year % 4 == 0 && year % 100 != 0) || (year % 400 == 0)) ? 1 : 0;
            day = daysInMonth[month] + (month == 2 ? leap : 0);
        }
        char prevYmd[11];
        snprintf(prevYmd, sizeof(prevYmd), "%04d-%02d-%02d", year, month, day);

        if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK)
        {
            sqlite3_bind_text(stmt, 1, prevYmd, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, ymd.c_str(), -1, SQLITE_TRANSIENT);
            while (sqlite3_step(stmt) == SQLITE_ROW)
            {
                MonthlyEntry e;
                e.ymd = columnText(stmt, 0);
                e.track_crc = columnText(stmt, 1);
                e.path = columnText(stmt, 2);
                e.title = columnText(stmt, 3);
                e.artist = columnText(stmt, 4);
                e.album = columnText(stmt, 5);
                e.length_seconds = sqlite3_column_double(stmt, 6);
                e.playcount = sqlite3_column_int64(stmt, 7);
                e.total_time_seconds = sqlite3_column_double(stmt, 8);
                e.prev_playcount = sqlite3_column_int64(stmt, 9);
                result.push_back(std::move(e));
            }
            sqlite3_finalize(stmt);
        }
        return result;
    }

    std::vector<MonthlyEntry> DbManager::queryYear(const std::string &year)
    {
        std::vector<MonthlyEntry> result;
        std::lock_guard<std::mutex> lock(m_dbMutex);
        if (!m_db)
            return result;

        sqlite3_stmt *stmt = nullptr;
        // Use subquery for prev_playcount to avoid double-counting from cross-JOIN.
        // MAX(c.ymd) selects the latest tags, as in queryMonth.
        const char *sql =
            "SELECT c.track_crc, c.path, c.title, c.artist, c.album,"
            "       c.length_seconds,"
            "       SUM(c.playcount) AS total_plays,"
            "       SUM(c.total_time_seconds) AS total_time,"
            "       COALESCE((SELECT SUM(p.playcount) FROM monthly_count p"
            "                 WHERE p.track_crc = c.track_crc AND SUBSTR(p.ymd,1,4) = ?), 0) AS prev_total,"
            "       MAX(c.ymd)"
            " FROM monthly_count c"
            " WHERE SUBSTR(c.ymd, 1, 4) = ?"
            " GROUP BY c.track_crc"
            " HAVING SUM(c.playcount) > 0"
            " ORDER BY total_plays DESC";

        std::string prevYear = std::to_string(std::stoi(year) - 1);

        if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK)
        {
            sqlite3_bind_text(stmt, 1, prevYear.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, year.c_str(), -1, SQLITE_TRANSIENT);
            while (sqlite3_step(stmt) == SQLITE_ROW)
            {
                MonthlyEntry e;
                e.ymd = year + "-01-01"; // Representative date for yearly aggregate
                e.track_crc = columnText(stmt, 0);
                e.path = columnText(stmt, 1);
                e.title = columnText(stmt, 2);
                e.artist = columnText(stmt, 3);
                e.album = columnText(stmt, 4);
                e.length_seconds = sqlite3_column_double(stmt, 5);
                e.playcount = sqlite3_column_int64(stmt, 6);
                e.total_time_seconds = sqlite3_column_double(stmt, 7);
                e.prev_playcount = sqlite3_column_int64(stmt, 8);
                result.push_back(std::move(e));
            }
            sqlite3_finalize(stmt);
        }
        return result;
    }

    std::string DbManager::currentYM()
    {
        auto now = std::chrono::system_clock::now();
        time_t t = std::chrono::system_clock::to_time_t(now);
        struct tm local_tm;
#ifdef _WIN32
        localtime_s(&local_tm, &t);
#else
        localtime_r(&t, &local_tm);
#endif
        char buf[8];
        strftime(buf, sizeof(buf), "%Y-%m", &local_tm);
        return buf;
    }

    std::string DbManager::currentYMD()
    {
        auto now = std::chrono::system_clock::now();
        time_t t = std::chrono::system_clock::to_time_t(now);
        struct tm local_tm;
#ifdef _WIN32
        localtime_s(&local_tm, &t);
#else
        localtime_r(&t, &local_tm);
#endif
        char buf[11];
        strftime(buf, sizeof(buf), "%Y-%m-%d", &local_tm);
        return buf;
    }

    std::string DbManager::currentYear()
    {
        auto now = std::chrono::system_clock::now();
        time_t t = std::chrono::system_clock::to_time_t(now);
        struct tm local_tm;
#ifdef _WIN32
        localtime_s(&local_tm, &t);
#else
        localtime_r(&t, &local_tm);
#endif
        char buf[5];
        strftime(buf, sizeof(buf), "%Y", &local_tm);
        return buf;
    }

} // namespace fms
