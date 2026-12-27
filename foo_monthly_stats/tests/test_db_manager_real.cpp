// test_db_manager_real.cpp – Tests the shipped db_manager.cpp (no SDK)

#include "../catch2/catch_amalgamated.hpp"
#include "../db_manager.h"

#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace fms
{
    void dbLog(const std::string &) {}
}

namespace
{
    namespace fs = std::filesystem;

    struct TempDb
    {
        fs::path dir;
        std::string path;
        TempDb()
        {
            static int counter = 0;
            dir = fs::temp_directory_path() /
                  ("fms_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" + std::to_string(counter++));
            fs::create_directories(dir);
            path = (dir / "t.db").string();
        }
        ~TempDb()
        {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    };

    struct Raw
    {
        sqlite3 *db = nullptr;
        explicit Raw(const std::string &path) { REQUIRE(sqlite3_open(path.c_str(), &db) == SQLITE_OK); }
        ~Raw() { sqlite3_close(db); }
        void run(const std::string &sql)
        {
            const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr);
            INFO(sql << " -> " << sqlite3_errmsg(db));
            REQUIRE(rc == SQLITE_OK);
        }
        int64_t number(const std::string &sql)
        {
            sqlite3_stmt *stmt = nullptr;
            REQUIRE(sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) == SQLITE_OK);
            const int64_t value = sqlite3_step(stmt) == SQLITE_ROW ? sqlite3_column_int64(stmt, 0) : -1;
            sqlite3_finalize(stmt);
            return value;
        }
    };

    int64_t at(int year, int month, int day)
    {
        std::tm tm{};
        tm.tm_year = year - 1900;
        tm.tm_mon = month - 1;
        tm.tm_mday = day;
        tm.tm_hour = 12;
        tm.tm_isdst = -1;
        return static_cast<int64_t>(std::mktime(&tm)) * 1000;
    }

    fms::TrackInfo play(const std::string &crc, int64_t when, double seconds = 0, const std::string &title = "T")
    {
        return {crc, "file://" + crc, title, "Artist", "Album " + crc, seconds, when};
    }

    // Closing waits until every posted play is written
    void record(const std::string &path, const std::vector<fms::TrackInfo> &plays)
    {
        fms::DbManager db;
        REQUIRE(db.open(path.c_str()));
        for (const auto &p : plays)
            db.postPlay(p);
        db.close();
    }

    const char *kOldLog =
        "CREATE TABLE play_log(id INTEGER PRIMARY KEY, track_crc TEXT NOT NULL, path TEXT NOT NULL DEFAULT '',"
        " title TEXT, artist TEXT, album TEXT, length_seconds REAL NOT NULL DEFAULT 0, played_at INTEGER NOT NULL);";
}

TEST_CASE("Plays are counted once and keep their time", "[db]")
{
    TempDb t;
    record(t.path, {play("a", at(2026, 5, 1)), play("a", at(2026, 5, 1), 100), play("a", at(2026, 5, 9)), play("a", at(2026, 5, 9), 50)});
    fms::DbManager db;
    REQUIRE(db.open(t.path.c_str()));
    for (int i = 0; i < 2; ++i) // unchanged by Reset
    {
        const auto month = db.queryMonth("2026-05");
        REQUIRE(month.size() == 1);
        CHECK(month[0].playcount == 2);
        CHECK(month[0].total_time_seconds == 150);
        CHECK(db.queryYear("2026").size() == 1);
        CHECK(db.queryDay("2026-05-09").size() == 1);
        REQUIRE(db.refreshPeriod("2026-05", false));
    }
}

TEST_CASE("Migration from the v1.0-v1.2 schema keeps the counts", "[db]")
{
    TempDb t;
    {
        Raw raw(t.path);
        raw.run(kOldLog);
        raw.run("CREATE TABLE monthly_count(ym TEXT NOT NULL, track_crc TEXT NOT NULL, path TEXT NOT NULL DEFAULT '',"
                " title TEXT, artist TEXT, album TEXT, length_seconds REAL NOT NULL DEFAULT 0,"
                " playcount INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(ym, track_crc));"
                "INSERT INTO monthly_count VALUES('2026-02','a','p','T','A','B',200,5);");
    }
    for (int i = 0; i < 2; ++i) // and again on the next start
    {
        fms::DbManager db;
        REQUIRE(db.open(t.path.c_str()));
        const auto month = db.queryMonth("2026-02");
        REQUIRE(month.size() == 1);
        CHECK(month[0].playcount == 5);
    }
}

TEST_CASE("A failed migration leaves the old table untouched", "[db]")
{
    TempDb t;
    {
        Raw raw(t.path);
        raw.run("CREATE TABLE monthly_count(ym TEXT, track_crc TEXT, playcount INTEGER);" // no title column
                "INSERT INTO monthly_count VALUES('2026-02','a',5);");
    }
    {
        fms::DbManager db;
        CHECK_FALSE(db.open(t.path.c_str()));
    }
    Raw raw(t.path);
    CHECK(raw.number("SELECT playcount FROM monthly_count WHERE ym='2026-02'") == 5);
}

TEST_CASE("Reset counts plays logged by v1.0-v1.2 as well as newer ones", "[db]")
{
    TempDb t;
    {
        Raw raw(t.path);
        raw.run(kOldLog);
        for (int i = 0; i < 5; ++i)
            raw.run("INSERT INTO play_log(track_crc,title,artist,album,length_seconds,played_at) VALUES('a','T','A','B',200," +
                    std::to_string(at(2026, 2, 3)) + ")");
    }
    fms::DbManager db;
    REQUIRE(db.open(t.path.c_str()));
    REQUIRE(db.refreshPeriod("2026-02", false));
    REQUIRE(db.queryMonth("2026-02").size() == 1);
    CHECK(db.queryMonth("2026-02")[0].playcount == 5);
    db.close();

    record(t.path, {play("a", at(2026, 2, 20)), play("a", at(2026, 2, 20), 200)});
    REQUIRE(db.open(t.path.c_str()));
    REQUIRE(db.refreshPeriod("2026-02", false));
    int64_t total = 0;
    for (const auto &e : db.queryMonth("2026-02"))
        total += e.playcount;
    CHECK(total == 6);
}

TEST_CASE("Reset on a new database does not count skipped first tracks", "[db]")
{
    TempDb t;
    // A skipped track, then a short one: its time is logged before its count
    record(t.path, {play("skipped", at(2026, 5, 1), 10), play("a", at(2026, 5, 1), 50), play("a", at(2026, 5, 1))});
    fms::DbManager db;
    REQUIRE(db.open(t.path.c_str()));
    REQUIRE(db.refreshPeriod("2026-05", false));
    const auto month = db.queryMonth("2026-05");
    REQUIRE(month.size() == 1);
    CHECK(month[0].track_crc == "a");
    CHECK(month[0].playcount == 1);
}

TEST_CASE("Reset counts old-format plays logged after v1.2.1 was released", "[db]")
{
    TempDb t;
    {
        Raw raw(t.path);
        raw.run(kOldLog);
        raw.run("CREATE TABLE monthly_count(ym TEXT NOT NULL, track_crc TEXT NOT NULL, path TEXT NOT NULL DEFAULT '',"
                " title TEXT, artist TEXT, album TEXT, length_seconds REAL NOT NULL DEFAULT 0,"
                " playcount INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(ym, track_crc));");
        for (int i = 0; i < 3; ++i) // still using v1.2 in May
            raw.run("INSERT INTO play_log(track_crc,title,artist,album,length_seconds,played_at) VALUES('a','T','A','B',200," +
                    std::to_string(at(2026, 5, 3)) + ")");
    }
    record(t.path, {play("skipped", at(2026, 5, 4), 10), play("b", at(2026, 5, 4))});
    fms::DbManager db;
    REQUIRE(db.open(t.path.c_str()));
    REQUIRE(db.refreshPeriod("2026-05", false));
    int64_t total = 0;
    for (const auto &e : db.queryMonth("2026-05"))
        total += e.playcount;
    CHECK(total == 4);
}

TEST_CASE("Deleting a row removes it from the whole displayed period only", "[db]")
{
    TempDb t;
    record(t.path, {play("a", at(2026, 5, 1)), play("a", at(2026, 5, 10)), play("a", at(2026, 6, 2)), play("b", at(2026, 5, 10))});
    fms::DbManager db;
    REQUIRE(db.open(t.path.c_str()));

    fms::MonthlyEntry a{};
    for (const auto &e : db.queryMonth("2026-05"))
        if (e.track_crc == "a")
            a = e;
    REQUIRE(a.playcount == 2);

    SECTION("day")
    {
        REQUIRE(db.deleteEntry("2026-05-10", "a"));
        REQUIRE(db.queryMonth("2026-05").size() == 2);
        CHECK(db.queryDay("2026-05-01").size() == 1);
        CHECK(db.queryDay("2026-05-10").size() == 1); // only "b" is left
    }
    SECTION("month")
    {
        REQUIRE(db.deleteEntry("2026-05", "a"));
        REQUIRE(db.queryMonth("2026-05").size() == 1);
        CHECK(db.queryMonth("2026-05")[0].track_crc == "b");
        CHECK(db.queryMonth("2026-06").size() == 1);
        REQUIRE(db.refreshPeriod("2026-05", false));
        CHECK(db.queryMonth("2026-05").size() == 2);
    }
    SECTION("year")
    {
        REQUIRE(db.deleteEntry("2026", "a"));
        CHECK(db.queryYear("2026").size() == 1);
    }
}

TEST_CASE("A retagged track is one row with its latest tags and a correct comparison", "[db]")
{
    TempDb t;
    record(t.path, {play("a", at(2025, 5, 1), 0, "Old"), play("a", at(2026, 4, 1), 0, "Old"), play("a", at(2026, 4, 2), 0, "Old"),
                    play("a", at(2026, 5, 2), 0, "Old"), play("a", at(2026, 5, 9), 0, "New"), play("a", at(2026, 5, 9), 30, "New")});
    fms::DbManager db;
    REQUIRE(db.open(t.path.c_str()));

    const auto month = db.queryMonth("2026-05");
    REQUIRE(month.size() == 1);
    CHECK(month[0].title == "New");
    CHECK(month[0].playcount == 2);
    CHECK(month[0].prev_playcount == 2);
    CHECK(month[0].total_time_seconds == 30);

    const auto year = db.queryYear("2026");
    REQUIRE(year.size() == 1);
    CHECK(year[0].title == "New");
    CHECK(year[0].playcount == 4);
    CHECK(year[0].prev_playcount == 1);

    REQUIRE(db.deleteEntry("2026-05", "a"));
    CHECK(db.queryMonth("2026-05").empty());
}

TEST_CASE("Total time includes skipped tracks of the period only", "[db]")
{
    TempDb t;
    record(t.path, {play("a", at(2026, 5, 1)), play("a", at(2026, 5, 1), 200), play("skipped", at(2026, 5, 3), 50), play("b", at(2026, 6, 1), 7)});
    fms::DbManager db;
    REQUIRE(db.open(t.path.c_str()));
    CHECK(db.queryMonth("2026-05").size() == 1);
    CHECK(db.queryTotalSeconds("2026-05") == 250);
    CHECK(db.queryTotalSeconds("2026-05-03") == 50);
    CHECK(db.queryTotalSeconds("2026") == 257);
    CHECK(db.queryTotalSeconds("2025") == 0);
}

TEST_CASE("Restarting merges same-day duplicates without losing other days", "[db]")
{
    TempDb t;
    auto a = play("a", at(2026, 5, 1)), b = play("b", at(2026, 5, 1)), other = play("a", at(2026, 5, 2));
    a.album = b.album = other.album = "Same";
    record(t.path, {a, b, other});
    record(t.path, {});
    Raw raw(t.path);
    CHECK(raw.number("SELECT SUM(playcount) FROM monthly_count") == 3);
    CHECK(raw.number("SELECT COUNT(*) FROM monthly_count") == 2);
}

TEST_CASE("Reset during recording does not change the count", "[db]")
{
    TempDb t;
    fms::DbManager db;
    REQUIRE(db.open(t.path.c_str()));
    for (int i = 0; i < 300; ++i)
    {
        db.postPlay(play("a", at(2026, 5, 1)));
        if (i % 5 == 0)
            CHECK(db.refreshPeriod("2026-05", false));
    }
    db.close();
    Raw raw(t.path);
    CHECK(raw.number("SELECT COUNT(*) FROM play_log") == 300);
    CHECK(raw.number("SELECT SUM(playcount) FROM monthly_count") == 300);
}

TEST_CASE("A play is saved after another program releases the database", "[db]")
{
    TempDb t;
    record(t.path, {});
    fms::DbManager db;
    REQUIRE(db.open(t.path.c_str()));
    Raw raw(t.path);
    raw.run("BEGIN IMMEDIATE");
    db.postPlay(play("a", at(2026, 5, 1)));
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    raw.run("COMMIT");
    db.close();
    CHECK(raw.number("SELECT COUNT(*) FROM play_log") == 1);
    CHECK(raw.number("SELECT SUM(playcount) FROM monthly_count") == 1);
}

TEST_CASE("A file that is not a database is refused", "[db]")
{
    TempDb t;
    std::ofstream(t.path) << std::string(5000, 'x');
    fms::DbManager db;
    CHECK_FALSE(db.open(t.path.c_str()));
}
