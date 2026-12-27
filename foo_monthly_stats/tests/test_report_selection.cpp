// test_report_selection.cpp – Unit tests for the export track selection (no SDK)

#include "../catch2/catch_amalgamated.hpp"
#include "../report_selection.h"

namespace
{
    struct Entry
    {
        std::string track_crc;
        std::string artist;
        int64_t playcount;
    };

    std::vector<std::string> crcs(const std::vector<Entry> &entries)
    {
        std::vector<std::string> out;
        for (const auto &e : entries)
            out.push_back(e.track_crc);
        return out;
    }

    using Crcs = std::vector<std::string>;
}

TEST_CASE("normalizeTrackLimit accepts only the offered choices", "[selection]")
{
    for (int choice : {10, 25, 50, 100, 0})
        CHECK(fms::normalizeTrackLimit(choice) == static_cast<std::size_t>(choice));
    CHECK(fms::normalizeTrackLimit(-1) == 0);
    CHECK(fms::normalizeTrackLimit(7) == 0);
    CHECK(fms::normalizeTrackLimit(4294967306LL) == 0); // 2^32 + 10
}

TEST_CASE("topTracks limits by play count", "[selection]")
{
    // Not in play count order, as when the list is sorted by another column
    const std::vector<Entry> entries = {{"a", "X", 1}, {"b", "X", 5}, {"c", "Y", 3}, {"d", "Y", 5}};

    CHECK(crcs(fms::topTracks(entries, 0)) == Crcs{"a", "b", "c", "d"});
    CHECK(crcs(fms::topTracks(entries, 1)) == Crcs{"b"});
    CHECK(crcs(fms::topTracks(entries, 3)) == Crcs{"b", "d", "c"});
    CHECK(crcs(fms::topTracks(entries, 10)) == Crcs{"b", "d", "c", "a"});
    CHECK(fms::topTracks(std::vector<Entry>{}, 10).empty());

    std::vector<Entry> many;
    for (int i = 0; i < 30; ++i)
        many.push_back({std::to_string(i), "X", i});
    const auto top = fms::topTracks(many, 10);
    REQUIRE(top.size() == 10);
    CHECK(top.front().track_crc == "29");
    CHECK(top.back().track_crc == "20");
}

TEST_CASE("rankArtists totals all entries and breaks ties by name", "[selection]")
{
    const std::vector<Entry> entries = {{"a", "Z", 4}, {"b", "M", 2}, {"c", "M", 3}, {"d", "A", 4}};
    const auto ranked = fms::rankArtists(entries);

    REQUIRE(ranked.size() == 3);
    CHECK(ranked[0].first == "M");
    CHECK(ranked[0].second.totalPlays == 5);
    CHECK(ranked[0].second.topTrackCrc == "c");
    CHECK(ranked[1].first == "A");
    CHECK(ranked[2].first == "Z");
    CHECK(fms::rankArtists(std::vector<Entry>{}).empty());
}

TEST_CASE("entriesNeedingArt adds artist images outside the top tracks", "[selection]")
{
    // M is the top artist (3+3+3), but none of its tracks is the top track
    const std::vector<Entry> entries = {
        {"z", "Z", 5}, {"m1", "M", 3}, {"m2", "M", 3}, {"m3", "M", 3}, {"q", "Q", 1}};

    CHECK(crcs(fms::entriesNeedingArt(entries, 1, 2)) == Crcs{"z", "m1"});
    CHECK(crcs(fms::entriesNeedingArt(entries, 1, 0)) == Crcs{"z"});
    CHECK(crcs(fms::entriesNeedingArt(entries, 0, 10)) == Crcs{"z", "m1", "m2", "m3", "q"});
    CHECK(fms::entriesNeedingArt(std::vector<Entry>{}, 10, 10).empty());

    const std::vector<Entry> duplicated = {{"a", "X", 2}, {"a", "X", 1}};
    CHECK(crcs(fms::entriesNeedingArt(duplicated, 0, 10)) == Crcs{"a", "a"});
}

TEST_CASE("Selection does not depend on the list order when play counts tie", "[selection]")
{
    std::vector<Entry> entries;
    for (int i = 10; i < 60; ++i)
        entries.push_back({std::to_string(i), i % 2 ? "X" : "Y", i < 15 ? 9 : 3});
    entries.push_back({"15", "A", 3}); // same track key, different artist
    std::vector<Entry> reversed(entries.rbegin(), entries.rend());

    const auto a = fms::topTracks(entries, 10);
    const auto b = fms::topTracks(reversed, 10);
    REQUIRE(crcs(a) == crcs(b));
    for (std::size_t i = 0; i < a.size(); ++i)
        CHECK(a[i].artist == b[i].artist);

    const auto ra = fms::rankArtists(entries);
    const auto rb = fms::rankArtists(reversed);
    REQUIRE(ra.size() == rb.size());
    for (std::size_t i = 0; i < ra.size(); ++i)
        CHECK(ra[i].second.topTrackCrc == rb[i].second.topTrackCrc);
}
