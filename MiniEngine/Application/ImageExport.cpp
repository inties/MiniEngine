#include "ImageExport.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <wincodec.h>
#include <DirectXTex.h>

#include <cstdio>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace ImageExport
{
    namespace
    {
        std::string FormatHResult(HRESULT hr)
        {
            char code[16];
            std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(hr));
            return code;
        }

        bool Utf8ToWideStrict(const std::string& utf8, std::wstring& wide)
        {
            if (utf8.empty() || utf8.find('\0') != std::string::npos)
                return false;

            const int length = MultiByteToWideChar(
                CP_UTF8, MB_ERR_INVALID_CHARS,
                utf8.data(), static_cast<int>(utf8.size()),
                nullptr, 0);
            if (length <= 0)
                return false;

            wide.resize(static_cast<size_t>(length));
            return MultiByteToWideChar(
                CP_UTF8, MB_ERR_INVALID_CHARS,
                utf8.data(), static_cast<int>(utf8.size()),
                &wide[0], length) == length;
        }
    }

    bool SavePixelsAsPng(
        uint32_t width,
        uint32_t height,
        uint32_t rowPitch,
        DXGI_FORMAT format,
        const void* data,
        const std::string& utf8FilePath,
        std::string& errorMessage)
    {
        std::wstring widePath;
        if (!data || width == 0 || height == 0 || rowPitch == 0 || !Utf8ToWideStrict(utf8FilePath, widePath))
        {
            errorMessage = u8"图像缓冲区或输出路径无效。";
            return false;
        }

        DirectX::Image source = {};
        source.width = width;
        source.height = height;
        source.format = format;
        source.rowPitch = rowPitch;
        source.slicePitch = static_cast<size_t>(rowPitch) * height;
        source.pixels = const_cast<uint8_t*>(static_cast<const uint8_t*>(data));

        // Convert any source DXGI format to opaque 8-bit BGR before PNG encoding.
        DirectX::ScratchImage converted;
        HRESULT hr = DirectX::Convert(
            source,
            DXGI_FORMAT_B8G8R8X8_UNORM,
            DirectX::TEX_FILTER_DEFAULT,
            DirectX::TEX_THRESHOLD_DEFAULT,
            converted);
        if (FAILED(hr))
        {
            errorMessage = u8"像素格式转换失败 (" + FormatHResult(hr) + ")";
            return false;
        }

        const DirectX::Image* image = converted.GetImage(0, 0, 0);
        if (!image)
        {
            errorMessage = u8"无法获取转换后的图像数据。";
            return false;
        }

        // Swap chain pixels are already sRGB-encoded in a non-SRGB DXGI format;
        // force PNG sRGB metadata so viewers do not apply a second gamma lift.
        hr = DirectX::SaveToWICFile(
            *image,
            DirectX::WIC_FLAGS_FORCE_SRGB,
            DirectX::GetWICCodec(DirectX::WIC_CODEC_PNG),
            widePath.c_str(),
            &GUID_WICPixelFormat24bppBGR);
        if (FAILED(hr))
        {
            errorMessage = u8"保存 PNG 失败 (" + FormatHResult(hr) + ")";
            return false;
        }

        return true;
    }
}
