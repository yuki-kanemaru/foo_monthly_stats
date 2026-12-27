#pragma once
// Must stay independent of the foobar2000 SDK so the real code can be unit tested.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#include <sqlite3.h>

namespace fms
{

    // -----------------------------------------------------------------------
    // TrackInfo – data recorded for each play event
    // -----------------------------------------------------------------------
    struct TrackInfo
    {
        std::string track_crc; // CRC64 of track path (hex string)
        std::string path;      // original file path (for album art lookup)
        std::string title;
        std::string artist;
        std::string album;
        double length_seconds; // track length in seconds
        int64_t played_at;     // UNIX epoch milliseconds
    };

    // -----------------------------------------------------------------------
    // MonthlyEntry – one row from daily_count JOIN data (aggregated at day/month/year level)
    // -----------------------------------------------------------------------
    struct MonthlyEntry
    {
        std::string ymd; // "2025-07-01" (YYYY-MM-DD, aggregated per view mode)
        std::string track_crc;
        std::string path; // original file path (for album art lookup)
        std::string title;
        std::string artist;
        std::string album;
        double length_seconds; // track length in seconds
        int64_t playcount;
        int64_t prev_playcount;    // same month previous year (for delta)
        double total_time_seconds; // actual total played time
    };

    // -----------------------------------------------------------------------
    // Reports a database problem. Defined by the host: the foobar2000 console in the
    // component, a stub in the unit tests.
    // -----------------------------------------------------------------------
    void dbLog(const std::string &message);

    // -----------------------------------------------------------------------
    // DbManager – thread-safe SQLite wrapper
    // Plays are written by a worker thread; everything else runs on the caller's thread.
    // m_dbMutex serializes all use of the connection.
    // -----------------------------------------------------------------------
    class DbManager
    {
    public:
        DbManager();
        ~DbManager();

        // Open (or create) the database at the given UTF-8 path.
        // Must be called once before any other method.
        bool open(const char *dbPath);

        // Close and join the worker thread.
        void close();

        // Post a play event (non-blocking, returns immediately)
        void postPlay(const TrackInfo &info);

        // Refresh a specific period by deleting and recalculating from play_log
        // period: "YYYY-MM" for month or "YYYY" for year
        // Returns false if nothing was changed because of an error.
        bool refreshPeriod(const std::string &period, bool isYear);

        // Delete a track from the given period of monthly_count.
        // period: "YYYY", "YYYY-MM" or "YYYY-MM-DD". play_log is kept.
        bool deleteEntry(const std::string &period, const std::string &track_crc);

        // Query monthly data synchronously (called on main thread for UI)
        std::vector<MonthlyEntry> queryMonth(const std::string &ym);

        // Query daily data synchronously (shows play stats for a specific day)
        std::vector<MonthlyEntry> queryDay(const std::string &ymd);

        // Query yearly data synchronously (aggregates all months in a year)
        std::vector<MonthlyEntry> queryYear(const std::string &year);

        // Total listening time of a period in seconds, including tracks that were skipped
        // before they counted as a play. period: same format as deleteEntry.
        double queryTotalSeconds(const std::string &period);

        // Compute current "YYYY-MM" string
        static std::string currentYM();

        // Compute current "YYYY-MM-DD" string
        static std::string currentYMD();

        // Compute current "YYYY" string
        static std::string currentYear();

        // Singleton access
        static DbManager &get();

    private:
        void workerThread();
        bool ensureSchema();
        bool insertPlay(const TrackInfo &info);

        // Remove duplicate entries in monthly_count (same title/artist/album with different paths)
        // Consolidates entries with identical metadata into a single track_crc
        void removeDuplicates();

        sqlite3 *m_db{nullptr};
        std::thread m_thread;
        std::queue<TrackInfo> m_queue;
        std::mutex m_mutex;   // guards m_queue
        std::mutex m_dbMutex; // guards m_db; never taken while holding m_mutex
        std::condition_variable m_cv;
        std::atomic<bool> m_running{false};
        bool m_opened{false};
    };

} // namespace fms
