//
// Copyright (c) Microsoft. All rights reserved.
// This code is licensed under the MIT License (MIT).
// THIS CODE IS PROVIDED *AS IS* WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESS OR IMPLIED, INCLUDING ANY
// IMPLIED WARRANTIES OF FITNESS FOR A PARTICULAR
// PURPOSE, MERCHANTABILITY, OR NON-INFRINGEMENT.
//
// Developed by Minigraph
//
// Author:  James Stanard 
//

#pragma once

#include <cstdint>
#include <dxgiformat.h>
#include <functional>

namespace Display
{
    struct FrameReadback
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t RowPitch = 0;
        DXGI_FORMAT Format = DXGI_FORMAT_UNKNOWN;
        const void* Data = nullptr;
    };

    using CaptureHandle = uint64_t;

    void Initialize(void);
    void Shutdown(void);
    void Resize(uint32_t width, uint32_t height);
    void Present(void);
    CaptureHandle RequestFrameCapture(std::function<void(const FrameReadback*)> callback);
    void CancelFrameCapture(CaptureHandle handle);
    bool IsVSyncEnabled(void);
}

namespace Graphics
{
    extern uint32_t g_DisplayWidth;
    extern uint32_t g_DisplayHeight;
    extern bool g_bEnableHDROutput;

    // Returns the number of elapsed frames since application start
    uint64_t GetFrameCount(void);

    // The amount of time elapsed during the last completed frame.  The CPU and/or
    // GPU may be idle during parts of the frame.  The frame time measures the time
    // between calls to present each frame.
    float GetFrameTime(void);

    // The total number of frames per second
    float GetFrameRate(void);

    extern bool g_bEnableHDROutput;
}
