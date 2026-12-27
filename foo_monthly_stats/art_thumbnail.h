#pragma once
// art_thumbnail.h
// Shrinks album art before it is embedded in a report, using Windows Imaging Component.
// Must stay independent of the foobar2000 SDK so it can be unit tested.

#include <cstddef>
#include <string>

namespace fms
{
    // Longest side of embedded album art. The largest place it is shown is a
    // desktop card, which is 220 px wide or somewhat more.
    inline constexpr unsigned kArtMaxPixels = 512;

    // Returns a JPEG whose longest side is at most maxPixels, or an empty string if the
    // original should be embedded as is (already small, undecodable, or not made smaller).
    // COM must be initialized on the calling thread.
    std::string makeArtThumbnail(const void *data, std::size_t size, unsigned maxPixels = kArtMaxPixels);
} // namespace fms
