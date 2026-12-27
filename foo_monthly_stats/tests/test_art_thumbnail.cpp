// test_art_thumbnail.cpp – Unit tests for album art shrinking (no SDK)

#include "../catch2/catch_amalgamated.hpp"
#include "../art_thumbnail.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <string>

namespace
{
    struct ComScope
    {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        ~ComScope()
        {
            if (SUCCEEDED(hr))
                CoUninitialize();
        }
    };

    // Uncompressed 32-bit BMP with an alpha channel (BITMAPV4HEADER)
    std::string makeBmp(int width, int height, uint32_t argb)
    {
        BITMAPV4HEADER info{};
        info.bV4Size = sizeof(info);
        info.bV4Width = width;
        info.bV4Height = height;
        info.bV4Planes = 1;
        info.bV4BitCount = 32;
        info.bV4V4Compression = BI_BITFIELDS;
        info.bV4RedMask = 0x00FF0000;
        info.bV4GreenMask = 0x0000FF00;
        info.bV4BlueMask = 0x000000FF;
        info.bV4AlphaMask = 0xFF000000;
        info.bV4CSType = LCS_sRGB;

        const std::size_t pixels = static_cast<std::size_t>(width) * height;
        BITMAPFILEHEADER file{};
        file.bfType = 0x4D42;
        file.bfOffBits = sizeof(file) + sizeof(info);
        file.bfSize = static_cast<DWORD>(file.bfOffBits + pixels * 4);

        std::string out(file.bfSize, '\0');
        std::memcpy(&out[0], &file, sizeof(file));
        std::memcpy(&out[sizeof(file)], &info, sizeof(info));
        for (std::size_t i = 0; i < pixels; ++i)
            std::memcpy(&out[file.bfOffBits + i * 4], &argb, 4);
        return out;
    }

    // Reads the dimensions from the JPEG start-of-frame marker
    bool jpegSize(const std::string &jpeg, int &width, int &height)
    {
        const auto at = [&](std::size_t i)
        { return static_cast<unsigned char>(jpeg[i]); };
        if (jpeg.size() < 4 || at(0) != 0xFF || at(1) != 0xD8)
            return false;
        for (std::size_t i = 2; i + 9 < jpeg.size() && at(i) == 0xFF;)
        {
            if (at(i + 1) >= 0xC0 && at(i + 1) <= 0xC2)
            {
                height = at(i + 5) << 8 | at(i + 6);
                width = at(i + 7) << 8 | at(i + 8);
                return true;
            }
            i += 2 + (at(i + 2) << 8 | at(i + 3));
        }
        return false;
    }
}

TEST_CASE("makeArtThumbnail shrinks large art and keeps the aspect ratio", "[art]")
{
    ComScope com;
    const std::string source = makeBmp(1000, 500, 0xFF336699);
    const std::string jpeg = fms::makeArtThumbnail(source.data(), source.size(), 512);

    int width = 0, height = 0;
    REQUIRE(jpegSize(jpeg, width, height));
    CHECK(width == 512);
    CHECK(height == 256);
    CHECK(jpeg.size() < source.size());
}

TEST_CASE("makeArtThumbnail re-encodes heavy art without enlarging it", "[art]")
{
    ComScope com;
    const std::string source = makeBmp(300, 300, 0xFF336699); // 360 KB
    const std::string jpeg = fms::makeArtThumbnail(source.data(), source.size(), 512);

    int width = 0, height = 0;
    REQUIRE(jpegSize(jpeg, width, height));
    CHECK(width == 300);
    CHECK(height == 300);
}

TEST_CASE("makeArtThumbnail keeps the original when shrinking is not possible or useful", "[art]")
{
    ComScope com;
    const std::string smallArt = makeBmp(50, 50, 0xFF336699);
    CHECK(fms::makeArtThumbnail(smallArt.data(), smallArt.size()).empty());

    const std::string garbage(200000, 'x');
    CHECK(fms::makeArtThumbnail(garbage.data(), garbage.size()).empty());
    CHECK(fms::makeArtThumbnail(nullptr, 0).empty());

    const std::string truncated = makeBmp(1000, 1000, 0xFF336699).substr(0, 60);
    CHECK(fms::makeArtThumbnail(truncated.data(), truncated.size()).empty());
}

TEST_CASE("makeArtThumbnail handles extreme aspect ratios", "[art]")
{
    ComScope com;
    const std::string source = makeBmp(4000, 2, 0xFF336699);
    int width = 0, height = 0;
    REQUIRE(jpegSize(fms::makeArtThumbnail(source.data(), source.size(), 512), width, height));
    CHECK(width == 512);
    CHECK(height == 1);
}

TEST_CASE("makeArtThumbnail keeps art that relies on EXIF orientation", "[art]")
{
    ComScope com;
    const std::string bmp = makeBmp(1000, 500, 0xFF336699);
    std::string jpeg = fms::makeArtThumbnail(bmp.data(), bmp.size(), 1000);
    REQUIRE_FALSE(jpeg.empty());
    CHECK_FALSE(fms::makeArtThumbnail(jpeg.data(), jpeg.size(), 512).empty());

    // APP1 segment with a single IFD entry: Orientation = 6
    static const unsigned char exif[] = {
        0xFF, 0xE1, 0x00, 0x22, 'E', 'x', 'i', 'f', 0, 0,
        'I', 'I', 0x2A, 0, 8, 0, 0, 0, 1, 0,
        0x12, 0x01, 3, 0, 1, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0};
    jpeg.insert(2, reinterpret_cast<const char *>(exif), sizeof(exif));
    CHECK(fms::makeArtThumbnail(jpeg.data(), jpeg.size(), 512).empty());
}
