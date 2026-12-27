#pragma once
// report_selection.h
// Decides which tracks and artists appear in an exported report.
// Must stay independent of the foobar2000 SDK so it can be unit tested.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace fms
{
    // Selectable track limits for the desktop report. 0 = all tracks.
    inline constexpr int kTrackLimitChoices[] = {10, 25, 50, 100, 0};

    inline constexpr std::size_t kDesktopArtistLimit = 10;
    inline constexpr std::size_t kSmartphoneArtistLimit = 5;
    inline constexpr std::size_t kSmartphoneTrackLimit = 10;

    // Maps a stored setting to a valid choice; unknown values mean "all".
    inline std::size_t normalizeTrackLimit(int64_t value)
    {
        for (int choice : kTrackLimitChoices)
        {
            if (value == choice)
                return static_cast<std::size_t>(choice);
        }
        return 0;
    }

    // limit == 0: every entry in the given order.
    // Otherwise: the most played entries. Ties are broken by track key, then artist, so the
    // result does not depend on how the list is currently sorted.
    template <typename Entry>
    std::vector<Entry> topTracks(const std::vector<Entry> &entries, std::size_t limit)
    {
        std::vector<Entry> result = entries;
        if (limit == 0)
            return result;

        std::stable_sort(result.begin(), result.end(),
                         [](const Entry &a, const Entry &b)
                         {
                             if (a.playcount != b.playcount)
                                 return a.playcount > b.playcount;
                             if (a.track_crc != b.track_crc)
                                 return a.track_crc < b.track_crc;
                             return a.artist < b.artist;
                         });
        if (result.size() > limit)
            result.erase(result.begin() + static_cast<std::ptrdiff_t>(limit), result.end());
        return result;
    }

    struct ArtistRank
    {
        int64_t totalPlays = 0;
        std::string topTrackCrc; // most played track, used for the artist image
        int64_t topTrackPlays = 0;
    };

    // Artists by total plays (descending), ties in name order.
    template <typename Entry>
    std::vector<std::pair<std::string, ArtistRank>> rankArtists(const std::vector<Entry> &entries)
    {
        std::map<std::string, ArtistRank> byName;
        for (const auto &e : entries)
        {
            auto &info = byName[e.artist];
            info.totalPlays += e.playcount;
            if (info.topTrackCrc.empty() || e.playcount > info.topTrackPlays ||
                (e.playcount == info.topTrackPlays && e.track_crc < info.topTrackCrc))
            {
                info.topTrackPlays = e.playcount;
                info.topTrackCrc = e.track_crc;
            }
        }

        std::vector<std::pair<std::string, ArtistRank>> ranked(byName.begin(), byName.end());
        std::stable_sort(ranked.begin(), ranked.end(),
                         [](const auto &a, const auto &b)
                         { return a.second.totalPlays > b.second.totalPlays; });
        return ranked;
    }

    // Entries whose album art is shown in the report: the listed tracks plus the
    // representative track of each listed artist. Several entries can share a track key;
    // all of them are returned, because art may be found through only one of them.
    template <typename Entry>
    std::vector<Entry> entriesNeedingArt(const std::vector<Entry> &entries,
                                         std::size_t trackLimit, std::size_t artistLimit)
    {
        std::set<std::string> needed;
        for (const auto &e : topTracks(entries, trackLimit))
            needed.insert(e.track_crc);

        std::size_t count = 0;
        for (const auto &ranked : rankArtists(entries))
        {
            if (count++ >= artistLimit)
                break;
            needed.insert(ranked.second.topTrackCrc);
        }

        std::vector<Entry> result;
        for (const auto &e : entries)
        {
            if (needed.count(e.track_crc) != 0)
                result.push_back(e);
        }
        return result;
    }
} // namespace fms
