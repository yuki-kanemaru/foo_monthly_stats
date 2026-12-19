// test_db_manager.cpp – Unit tests for DbManager (uses in-memory SQLite)
// These tests are standalone and do NOT depend on the foobar2000 SDK.

#include "../catch2/catch_amalgamated.hpp"

// ---- Minimal stubs to isolate DbManager from foobar2000 SDK ----

// We need to pull in sqlite3 directly. Provide a minimal build environment.
#include "../../third_party/sqlite/sqlite3.h"

#include <string>
#include <vector>
#include <chrono>
#include <ctime>
#include <sstream>
#include <iomanip>
#include <cstring>
#include <cstdio>

// ---- Standalone re-implementation of only the DB logic (no SDK) ----
// Copy the essential logic from db_manager.cpp for isolated testing.

struct TrackInfoTest
{
    std::string track_crc;
    std::string title;
    std::string artist;
    std::string album;
    int64_t played_at;
};

struct MonthlyEntryTest
{
    std::string ym;
    std::string track_crc;
    std::string title;
    std::string artist;
    std::string album;
    int64_t playcount;
    int64_t prev_playcount;
};

class TestDb
{
public:
    sqlite3 *db = nullptr;

    bool open(const char *path = ":memory:")
    {
        return sqlite3_open(path, &db) == SQLITE_OK && ensureSchema();
    }
    void close()
    {
        if (db)
        {
            sqlite3_close(db);
            db = nullptr;
        }
    }
    ~TestDb() { close(); }

    bool ensureSchema()
    {
        const char *ddl =
            "CREATE TABLE IF NOT EXISTS play_log ("
            "  id INTEGER PRIMARY KEY, track_crc TEXT, title TEXT,"
            "  artist TEXT, album TEXT, played_at INTEGER);"
            "CREATE INDEX IF NOT EXISTS ix_pa ON play_log(played_at);"
            "CREATE TABLE IF NOT EXISTS monthly_count ("
            "  ym TEXT, track_crc TEXT, title TEXT, artist TEXT, album TEXT,"
            "  playcount INTEGER DEFAULT 0, PRIMARY KEY(ym,track_crc));";
        return sqlite3_exec(db, ddl, nullptr, nullptr, nullptr) == SQLITE_OK;
    }

    void insertPlay(const TrackInfoTest &ti)
    {
        time_t t = static_cast<time_t>(ti.played_at / 1000);
        struct tm lm;
#ifdef _WIN32
        localtime_s(&lm, &t);
#else
        localtime_r(&t, &lm);
#endif
        char ym[8];
        strftime(ym, sizeof(ym), "%Y-%m", &lm);

        // play_log
        sqlite3_stmt *s1 = nullptr;
        sqlite3_prepare_v2(db,
                           "INSERT INTO play_log(track_crc,title,artist,album,played_at) VALUES(?,?,?,?,?)",
                           -1, &s1, nullptr);
        sqlite3_bind_text(s1, 1, ti.track_crc.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(s1, 2, ti.title.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(s1, 3, ti.artist.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(s1, 4, ti.album.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(s1, 5, ti.played_at);
        sqlite3_step(s1);
        sqlite3_finalize(s1);

        // monthly_count upsert
        sqlite3_stmt *s2 = nullptr;
        sqlite3_prepare_v2(db,
                           "INSERT INTO monthly_count(ym,track_crc,title,artist,album,playcount) VALUES(?,?,?,?,?,1)"
                           " ON CONFLICT(ym,track_crc) DO UPDATE SET playcount=playcount+1,"
                           "  title=excluded.title,artist=excluded.artist,album=excluded.album",
                           -1, &s2, nullptr);
        sqlite3_bind_text(s2, 1, ym, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(s2, 2, ti.track_crc.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(s2, 3, ti.title.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(s2, 4, ti.artist.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(s2, 5, ti.album.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(s2);
        sqlite3_finalize(s2);
    }

    std::vector<MonthlyEntryTest> queryMonth(const std::string &ym)
    {
        std::vector<MonthlyEntryTest> res;
        sqlite3_stmt *s = nullptr;
        sqlite3_prepare_v2(db,
                           "SELECT c.ym,c.track_crc,c.title,c.artist,c.album,c.playcount,0"
                           " FROM monthly_count c WHERE c.ym=? ORDER BY c.playcount DESC",
                           -1, &s, nullptr);
        sqlite3_bind_text(s, 1, ym.c_str(), -1, SQLITE_TRANSIENT);
        while (sqlite3_step(s) == SQLITE_ROW)
        {
            MonthlyEntryTest e;
            e.ym = (const char *)sqlite3_column_text(s, 0);
            e.track_crc = (const char *)sqlite3_column_text(s, 1);
            e.title = (const char *)sqlite3_column_text(s, 2);
            e.artist = (const char *)sqlite3_column_text(s, 3);
            e.album = (const char *)sqlite3_column_text(s, 4);
            e.playcount = sqlite3_column_int64(s, 5);
            res.push_back(e);
        }
        sqlite3_finalize(s);
        return res;
    }

    int64_t rowCount(const char *table)
    {
        sqlite3_stmt *s = nullptr;
        std::string sql = "SELECT COUNT(*) FROM ";
        sql += table;
        sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr);
        sqlite3_step(s);
        int64_t n = sqlite3_column_int64(s, 0);
        sqlite3_finalize(s);
        return n;
    }
};

// Helper: ms timestamp for "2025-07-01 12:00:00 UTC"
static int64_t ts(int year, int mon, int day)
{
    struct tm t{};
    t.tm_year = year - 1900;
    t.tm_mon = mon - 1;
    t.tm_mday = day;
    t.tm_hour = 12;
#ifdef _WIN32
    time_t ut = _mkgmtime(&t);
#else
    time_t ut = timegm(&t);
#endif
    return static_cast<int64_t>(ut) * 1000;
}

// =====================================================================
// Tests
// =====================================================================

TEST_CASE("Database schema creation", "[db]")
{
    TestDb db;
    REQUIRE(db.open());
    REQUIRE(db.rowCount("play_log") == 0);
    REQUIRE(db.rowCount("monthly_count") == 0);
}

TEST_CASE("Single play inserted into play_log", "[db]")
{
    TestDb db;
    REQUIRE(db.open());
    TrackInfoTest ti{"abc123", "Track A", "Artist X", "Album 1", ts(2025, 7, 15)};
    db.insertPlay(ti);
    REQUIRE(db.rowCount("play_log") == 1);
}

TEST_CASE("Play count increments for same track same month", "[db]")
{
    TestDb db;
    REQUIRE(db.open());
    TrackInfoTest ti{"abc123", "Track A", "Artist X", "Album 1", ts(2025, 7, 15)};
    db.insertPlay(ti);
    db.insertPlay(ti);
    db.insertPlay(ti);
    REQUIRE(db.rowCount("play_log") == 3);
    auto rows = db.queryMonth("2025-07");
    REQUIRE(rows.size() == 1);
    REQUIRE(rows[0].playcount == 3);
}

TEST_CASE("Multiple tracks – sorted by playcount desc", "[db]")
{
    TestDb db;
    REQUIRE(db.open());
    TrackInfoTest a{"aaa", "Song A", "Artist", "Album", ts(2025, 7, 1)};
    TrackInfoTest b{"bbb", "Song B", "Artist", "Album", ts(2025, 7, 1)};
    db.insertPlay(a);
    db.insertPlay(b);
    db.insertPlay(b);
    auto rows = db.queryMonth("2025-07");
    REQUIRE(rows.size() == 2);
    REQUIRE(rows[0].track_crc == "bbb"); // 2 plays
    REQUIRE(rows[1].track_crc == "aaa"); // 1 play
}

TEST_CASE("Plays in different months are separated", "[db]")
{
    TestDb db;
    REQUIRE(db.open());
    TrackInfoTest ti{"ccc", "Track C", "Artist", "Album", ts(2025, 7, 1)};
    TrackInfoTest ti2{"ccc", "Track C", "Artist", "Album", ts(2025, 8, 1)};
    db.insertPlay(ti);
    db.insertPlay(ti2);
    auto jul = db.queryMonth("2025-07");
    auto aug = db.queryMonth("2025-08");
    REQUIRE(jul.size() == 1);
    REQUIRE(aug.size() == 1);
    REQUIRE(jul[0].playcount == 1);
    REQUIRE(aug[0].playcount == 1);
}

TEST_CASE("Empty month returns empty vector", "[db]")
{
    TestDb db;
    REQUIRE(db.open());
    auto rows = db.queryMonth("2000-01");
    REQUIRE(rows.empty());
}

TEST_CASE("Metadata (title/artist/album) stored correctly", "[db]")
{
    TestDb db;
    REQUIRE(db.open());
    TrackInfoTest ti{"ddd", "My Title", "My Artist", "My Album", ts(2025, 7, 10)};
    db.insertPlay(ti);
    auto rows = db.queryMonth("2025-07");
    REQUIRE(rows.size() == 1);
    REQUIRE(rows[0].title == "My Title");
    REQUIRE(rows[0].artist == "My Artist");
    REQUIRE(rows[0].album == "My Album");
}

// =====================================================================
// Regression tests for issue #4 (current schema, SQL copied from db_manager.cpp)
// =====================================================================

namespace issue4
{
    static const char *kSchema =
        "CREATE TABLE play_log ("
        "  id INTEGER PRIMARY KEY, track_crc TEXT NOT NULL, path TEXT NOT NULL DEFAULT '',"
        "  title TEXT, artist TEXT, album TEXT, length_seconds REAL NOT NULL DEFAULT 0,"
        "  played_at INTEGER NOT NULL);"
        "CREATE TABLE monthly_count ("
        "  ymd TEXT NOT NULL, track_crc TEXT NOT NULL, path TEXT NOT NULL DEFAULT '',"
        "  title TEXT, artist TEXT, album TEXT, length_seconds REAL NOT NULL DEFAULT 0,"
        "  playcount INTEGER NOT NULL DEFAULT 0, total_time_seconds REAL NOT NULL DEFAULT 0,"
        "  PRIMARY KEY (ymd, track_crc));"
        "CREATE TABLE monthly_count_temp ("
        "  ymd TEXT NOT NULL, track_crc TEXT NOT NULL, path TEXT NOT NULL DEFAULT '',"
        "  title TEXT, artist TEXT, album TEXT, length_seconds REAL NOT NULL DEFAULT 0,"
        "  playcount INTEGER NOT NULL DEFAULT 0, total_time_seconds REAL NOT NULL DEFAULT 0,"
        "  PRIMARY KEY (ymd, track_crc));";

    struct Db
    {
        sqlite3 *db = nullptr;
        Db()
        {
            sqlite3_open(":memory:", &db);
            sqlite3_exec(db, kSchema, nullptr, nullptr, nullptr);
        }
        ~Db() { sqlite3_close(db); }

        bool exec(const std::string &sql)
        {
            return sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
        }
        int64_t scalar(const std::string &sql)
        {
            sqlite3_stmt *s = nullptr;
            sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr);
            int64_t v = (sqlite3_step(s) == SQLITE_ROW) ? sqlite3_column_int64(s, 0) : -1;
            sqlite3_finalize(s);
            return v;
        }
        std::string text(const std::string &sql)
        {
            sqlite3_stmt *s = nullptr;
            sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr);
            std::string v;
            if (sqlite3_step(s) == SQLITE_ROW && sqlite3_column_text(s, 0))
                v = (const char *)sqlite3_column_text(s, 0);
            sqlite3_finalize(s);
            return v;
        }

        // db_manager.cpp removeDuplicates() と同じ SQL
        bool removeDuplicates()
        {
            exec("BEGIN TRANSACTION;");
            exec("DELETE FROM monthly_count_temp;");
            if (!exec("INSERT INTO monthly_count_temp "
                      "SELECT ymd, MIN(track_crc) AS track_crc, MAX(path) AS path, title, artist, album,"
                      "       MAX(length_seconds) AS length_seconds, SUM(playcount) AS playcount,"
                      "       SUM(total_time_seconds) AS total_time_seconds"
                      " FROM monthly_count"
                      " WHERE title != '' AND artist != '' AND album != ''"
                      " GROUP BY ymd, title, artist, album"
                      " HAVING COUNT(DISTINCT track_crc) > 1"))
            {
                exec("ROLLBACK;");
                return false;
            }
            if (scalar("SELECT COUNT(*) FROM monthly_count_temp") > 0)
            {
                bool ok = exec("DELETE FROM monthly_count "
                               " WHERE (ymd, title, artist, album) IN "
                               "   (SELECT ymd, title, artist, album FROM monthly_count_temp);");
                if (ok)
                    ok = exec("INSERT INTO monthly_count "
                              "  (ymd, track_crc, path, title, artist, album, length_seconds, playcount, total_time_seconds)"
                              " SELECT ymd, track_crc, path, title, artist, album, "
                              "        length_seconds, playcount, total_time_seconds"
                              " FROM monthly_count_temp;");
                if (!ok)
                {
                    exec("ROLLBACK;");
                    return false;
                }
                exec("DELETE FROM monthly_count_temp;");
            }
            return exec("COMMIT;");
        }

        // db_manager.cpp refreshPeriod() と同じ SQL（月指定）
        bool refreshMonth(const std::string &ym)
        {
            exec("BEGIN TRANSACTION;");
            bool ok = exec("DELETE FROM monthly_count WHERE SUBSTR(ymd, 1, 7) = '" + ym + "'");
            if (ok)
                ok = exec(
                    "INSERT INTO monthly_count(ymd, track_crc, path, title, artist, album, length_seconds, playcount, total_time_seconds)"
                    " SELECT g.ymd, g.track_crc, l.path, l.title, l.artist, l.album,"
                    "        g.length_seconds, g.playcount, g.total_time_seconds"
                    " FROM (SELECT ymd, track_crc,"
                    "              MAX(length_seconds) AS length_seconds,"
                    "              SUM(CASE WHEN length_seconds = 0 THEN 1 ELSE 0 END) AS playcount,"
                    "              SUM(length_seconds) AS total_time_seconds,"
                    "              MAX(id) AS last_id"
                    "       FROM (SELECT id, track_crc, length_seconds,"
                    "                    strftime('%Y-%m-%d', datetime(played_at/1000, 'unixepoch', 'localtime')) AS ymd"
                    "             FROM play_log)"
                    "       WHERE ymd LIKE '" + ym + "-%' ESCAPE '\\'"
                    "       GROUP BY ymd, track_crc) g"
                    " JOIN play_log l ON l.id = g.last_id");
            exec(ok ? "COMMIT;" : "ROLLBACK;");
            return ok;
        }
    };

    // play_recorder.cpp と同じ CRC64 / キー生成
    static uint64_t crc64(const char *data, size_t len)
    {
        static const uint64_t POLY = 0xad93d23594c935a9ULL;
        uint64_t crc = 0;
        for (size_t i = 0; i < len; ++i)
        {
            crc ^= static_cast<uint8_t>(data[i]);
            for (int j = 0; j < 8; ++j)
                crc = (crc & 1) ? (crc >> 1) ^ POLY : (crc >> 1);
        }
        return crc;
    }
    static std::string make_track_crc(const char *path, unsigned subsong)
    {
        std::string key = path;
        if (subsong != 0)
        {
            key += "|";
            key += std::to_string(subsong);
        }
        char buf[17];
        snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)crc64(key.c_str(), key.size()));
        return buf;
    }
}

TEST_CASE("removeDuplicates keeps same track on other days", "[issue4]")
{
    issue4::Db d;
    // 12-05: 同じ曲が別 CRC で2行（本当の重複）
    d.exec("INSERT INTO monthly_count VALUES('2026-12-05','aaa','p1','T','A','L',100,2,200)");
    d.exec("INSERT INTO monthly_count VALUES('2026-12-05','bbb','p2','T','A','L',100,1,100)");
    // 12-04: 同じ曲だが重複なし → 消えてはいけない
    d.exec("INSERT INTO monthly_count VALUES('2026-12-04','bbb','p2','T','A','L',100,3,300)");
    // 別の曲
    d.exec("INSERT INTO monthly_count VALUES('2026-12-05','ccc','p3','U','A','L',50,1,50)");

    REQUIRE(d.removeDuplicates());
    REQUIRE(d.scalar("SELECT COUNT(*) FROM monthly_count") == 3);
    REQUIRE(d.scalar("SELECT playcount FROM monthly_count WHERE ymd='2026-12-05' AND title='T'") == 3);
    REQUIRE(d.scalar("SELECT total_time_seconds FROM monthly_count WHERE ymd='2026-12-05' AND title='T'") == 300);
    REQUIRE(d.scalar("SELECT playcount FROM monthly_count WHERE ymd='2026-12-04'") == 3);
    REQUIRE(d.scalar("SELECT playcount FROM monthly_count WHERE track_crc='ccc'") == 1);

    // 2回目（再起動相当）でも変化しない
    REQUIRE(d.removeDuplicates());
    REQUIRE(d.scalar("SELECT SUM(playcount) FROM monthly_count") == 7);
}

TEST_CASE("refreshPeriod counts plays once and survives CRC with multiple titles", "[issue4]")
{
    issue4::Db d;
    int64_t t = ts(2026, 12, 5);
    // 同一 CRC（旧形式の内部CUE）で曲名が違う再生。1再生=回数行(0)+時間行(>0)
    d.exec("INSERT INTO play_log(track_crc,path,title,artist,album,length_seconds,played_at) VALUES"
           "('cue','f.flac','Song1','A','L',0," + std::to_string(t) + "),"
           "('cue','f.flac','Song1','A','L',180," + std::to_string(t + 1000) + "),"
           "('cue','f.flac','Song2','A','L',0," + std::to_string(t + 2000) + "),"
           "('cue','f.flac','Song2','A','L',200," + std::to_string(t + 3000) + "),"
           "('mp3','a.mp3','Other','B','M',0," + std::to_string(t + 4000) + "),"
           "('mp3','a.mp3','Other','B','M',240," + std::to_string(t + 5000) + ")");
    d.exec("INSERT INTO monthly_count VALUES('2026-12-05','mp3','a.mp3','Other','B','M',240,1,240)");

    REQUIRE(d.refreshMonth("2026-12"));
    REQUIRE(d.scalar("SELECT COUNT(*) FROM monthly_count") == 2);
    REQUIRE(d.scalar("SELECT playcount FROM monthly_count WHERE track_crc='cue'") == 2);
    REQUIRE(d.scalar("SELECT total_time_seconds FROM monthly_count WHERE track_crc='cue'") == 380);
    REQUIRE(d.text("SELECT title FROM monthly_count WHERE track_crc='cue'") == "Song2");
    REQUIRE(d.scalar("SELECT playcount FROM monthly_count WHERE track_crc='mp3'") == 1);
}

TEST_CASE("track key distinguishes CUE subsongs and keeps legacy key", "[issue4]")
{
    const char *path = "file://C:\\Music\\album.flac";
    REQUIRE(issue4::make_track_crc(path, 0) == issue4::make_track_crc(path, 0));
    REQUIRE(issue4::make_track_crc(path, 1) != issue4::make_track_crc(path, 2));
    REQUIRE(issue4::make_track_crc(path, 1) != issue4::make_track_crc(path, 0));
    // サブソング 0 は従来（パスのみ）と同じ値
    char legacy[17];
    snprintf(legacy, sizeof(legacy), "%016llx", (unsigned long long)issue4::crc64(path, strlen(path)));
    REQUIRE(issue4::make_track_crc(path, 0) == legacy);
}
