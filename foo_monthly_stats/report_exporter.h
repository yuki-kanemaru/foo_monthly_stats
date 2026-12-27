#pragma once
#include "stdafx.h"
#include "db_manager.h"

namespace fms
{

    // report_exporter.h
    // Generates an HTML report from the statistics of one period.

    class ReportExporter
    {
    public:
        // Collect album art for each entry via foobar2000's album_art_manager_v2.
        // Returns a map of track_crc -> "data:image/jpeg;base64,..." string.
        // Must be called on the main (UI) thread.
        static std::map<std::string, std::string> collectArt(
            const std::vector<MonthlyEntry> &entries);

        // Export HTML to the given path.
        // totalSeconds: listening time of the whole period.
        // artMap: optional map of track_crc -> base64 JPEG data URI for album art thumbnails.
        // isSmartphone: if true, generates a 1080x1980px smartphone-optimized HTML (Top 5 artists, Top 10 tracks)
        // trackLimit: desktop only; number of most played tracks to list (0 = all, in the given order).
        // Totals and the artist ranking always cover all entries.
        // Returns an empty string on success, or an error message on failure.
        static std::string exportHtml(
            const std::string &periodLabel,
            const std::vector<MonthlyEntry> &entries,
            double totalSeconds,
            const std::wstring &htmlPath,
            const std::map<std::string, std::string> &artMap = {},
            bool isSmartphone = false,
            size_t trackLimit = 0);
    };

} // namespace fms
