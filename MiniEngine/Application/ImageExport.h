#pragma once

#include <cstdint>
#include <dxgiformat.h>
#include <string>

namespace ImageExport
{
    bool SavePixelsAsPng(
        uint32_t width,
        uint32_t height,
        uint32_t rowPitch,
        DXGI_FORMAT format,
        const void* data,
        const std::string& utf8FilePath,
        std::string& errorMessage);
}
