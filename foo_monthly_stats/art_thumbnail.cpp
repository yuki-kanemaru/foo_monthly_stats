// Built without the precompiled header: shared with the unit tests.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "art_thumbnail.h"

#include <windows.h>
#include <atlbase.h>
#include <wincodec.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")

namespace fms
{
    namespace
    {
        constexpr std::size_t kKeepOriginalBytes = 100 * 1024;
        constexpr float kJpegQuality = 0.85f;

        // Browsers apply the EXIF orientation, which would be lost by re-encoding.
        bool isRotatedByExif(IWICBitmapFrameDecode *frame)
        {
            CComPtr<IWICMetadataQueryReader> reader;
            if (FAILED(frame->GetMetadataQueryReader(&reader)))
                return false;
            PROPVARIANT value;
            PropVariantInit(&value);
            const HRESULT hr = reader->GetMetadataByName(L"System.Photo.Orientation", &value);
            const bool rotated = SUCCEEDED(hr) && value.vt == VT_UI2 && value.uiVal > 1;
            PropVariantClear(&value);
            return rotated;
        }

        std::string encodeJpeg(IWICImagingFactory *factory, UINT width, UINT height, std::vector<BYTE> &bgr)
        {
            CComPtr<IStream> stream;
            CComPtr<IWICBitmapEncoder> encoder;
            CComPtr<IWICBitmapFrameEncode> frame;
            CComPtr<IPropertyBag2> options;
            if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
                FAILED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) ||
                FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) ||
                FAILED(encoder->CreateNewFrame(&frame, &options)))
                return {};

            PROPBAG2 option{};
            option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
            CComVariant quality(kJpegQuality);
            if (FAILED(options->Write(1, &option, &quality)))
                return {};

            WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
            if (FAILED(frame->Initialize(options)) ||
                FAILED(frame->SetSize(width, height)) ||
                FAILED(frame->SetPixelFormat(&format)) ||
                !IsEqualGUID(format, GUID_WICPixelFormat24bppBGR) ||
                FAILED(frame->WritePixels(height, width * 3, static_cast<UINT>(bgr.size()), bgr.data())) ||
                FAILED(frame->Commit()) ||
                FAILED(encoder->Commit()))
                return {};

            STATSTG stat{};
            if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)) || stat.cbSize.HighPart != 0)
                return {};
            std::string result(stat.cbSize.LowPart, '\0');
            ULONG read = 0;
            if (FAILED(stream->Seek({}, STREAM_SEEK_SET, nullptr)) ||
                FAILED(stream->Read(&result[0], stat.cbSize.LowPart, &read)) ||
                read != stat.cbSize.LowPart)
                return {};
            return result;
        }
    }

    std::string makeArtThumbnail(const void *data, std::size_t size, unsigned maxPixels)
    {
        if (data == nullptr || size == 0 || size > MAXDWORD || maxPixels == 0)
            return {};

        CComPtr<IWICImagingFactory> factory;
        CComPtr<IWICStream> input;
        CComPtr<IWICBitmapDecoder> decoder;
        CComPtr<IWICBitmapFrameDecode> frame;
        UINT width = 0, height = 0;
        if (FAILED(factory.CoCreateInstance(CLSID_WICImagingFactory)) ||
            FAILED(factory->CreateStream(&input)) ||
            FAILED(input->InitializeFromMemory(static_cast<BYTE *>(const_cast<void *>(data)), static_cast<DWORD>(size))) ||
            FAILED(factory->CreateDecoderFromStream(input, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
            FAILED(decoder->GetFrame(0, &frame)) ||
            FAILED(frame->GetSize(&width, &height)) ||
            width == 0 || height == 0)
            return {};

        const UINT longest = std::max(width, height);
        if ((longest <= maxPixels && size <= kKeepOriginalBytes) || isRotatedByExif(frame))
            return {};

        UINT outWidth = width, outHeight = height;
        if (longest > maxPixels)
        {
            outWidth = std::max<UINT>(1, static_cast<UINT>(static_cast<uint64_t>(width) * maxPixels / longest));
            outHeight = std::max<UINT>(1, static_cast<UINT>(static_cast<uint64_t>(height) * maxPixels / longest));
        }

        CComPtr<IWICBitmapSource> converted;
        CComPtr<IWICBitmapScaler> scaler;
        if (FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, frame, &converted)) ||
            FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(converted, outWidth, outHeight, WICBitmapInterpolationModeFant)))
            return {};

        const std::size_t pixelCount = static_cast<std::size_t>(outWidth) * outHeight;
        std::vector<BYTE> bgra(pixelCount * 4);
        if (FAILED(scaler->CopyPixels(nullptr, outWidth * 4, static_cast<UINT>(bgra.size()), bgra.data())))
            return {};

        // JPEG has no transparency: blend onto white (the pixels are premultiplied)
        std::vector<BYTE> bgr(pixelCount * 3);
        for (std::size_t i = 0; i < pixelCount; ++i)
        {
            const int background = 255 - bgra[i * 4 + 3];
            for (std::size_t c = 0; c < 3; ++c)
                bgr[i * 3 + c] = static_cast<BYTE>(std::min(255, bgra[i * 4 + c] + background));
        }

        std::string jpeg = encodeJpeg(factory, outWidth, outHeight, bgr);
        return jpeg.size() < size ? jpeg : std::string();
    }
} // namespace fms
