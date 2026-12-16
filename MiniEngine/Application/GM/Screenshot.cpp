#include "Screenshot.h"
#include "../ImageExport.h"

#include "CommandContext.h"
#include "ColorBuffer.h"
#include "CommandListManager.h"
#include "Display.h"
#include "GraphicsCore.h"
#include "ReadbackBuffer.h"

#include <dxgiformat.h>
#include <string>

struct Screenshot::PendingRequest
{
    std::string Path;
    GM::Reply Reply;
    ReadbackBuffer Readback;
    uint32_t Width = 0;
    uint32_t Height = 0;
    uint32_t RowPitch = 0;
    DXGI_FORMAT Format = DXGI_FORMAT_UNKNOWN;
};

Screenshot::Screenshot() = default;

Screenshot::~Screenshot()
{
    Shutdown();
}

void Screenshot::Initialize(GM::Registry& registry)
{
    registry.Register("screenshot", u8"将当前帧保存为 PNG。",
        { { "path", GM::ParameterType::Path, u8"PNG 保存路径。", true, true } },
        [this](const GM::Value& args, GM::Reply reply)
        {
            HandleCommand(args, std::move(reply));
        });

    Display::SetOnPresent([this](GraphicsContext& context, ColorBuffer& backBuffer)
    {
        OnPresent(context, backBuffer);
    });
    Display::SetOnAfterPresent([this](uint64_t fenceValue)
    {
        OnAfterPresent(fenceValue);
    });
    m_Bound = true;
}

void Screenshot::Shutdown()
{
    if (m_Bound)
    {
        Display::SetOnPresent(nullptr);
        Display::SetOnAfterPresent(nullptr);
        m_Bound = false;
    }
    m_Pending.reset();
}

void Screenshot::HandleCommand(const GM::Value& args, GM::Reply reply)
{
    std::string path;
    if (!args.TryGetString("path", path))
    {
        reply.Fail(u8"缺少有效的截图路径参数。");
        return;
    }

    if (m_Pending)
    {
        reply.Fail(u8"已有正在处理的截图请求。");
        return;
    }

    auto request = std::make_unique<PendingRequest>();
    request->Path = std::move(path);
    request->Reply = reply;
    m_Pending = std::move(request);

    reply.SetCancelCallback([this]()
    {
        m_Pending.reset();
    });
}

void Screenshot::OnPresent(GraphicsContext& context, ColorBuffer& backBuffer)
{
    if (!m_Pending)
        return;

    m_Pending->Width = backBuffer.GetWidth();
    m_Pending->Height = backBuffer.GetHeight();
    m_Pending->Format = backBuffer.GetFormat();
    m_Pending->RowPitch = context.ReadbackTexture(m_Pending->Readback, backBuffer);
}

void Screenshot::OnAfterPresent(uint64_t fenceValue)
{
    if (!m_Pending)
        return;

    auto request = std::move(m_Pending);
    Graphics::g_CommandManager.WaitForFence(fenceValue);

    const void* pixels = request->Readback.Map();
    std::string errorMessage;
    const bool saved = ImageExport::SavePixelsAsPng(
        request->Width, request->Height, request->RowPitch,
        request->Format, pixels, request->Path, errorMessage);
    request->Readback.Unmap();

    if (!saved)
    {
        request->Reply.Fail(errorMessage + " " + request->Path);
        return;
    }

    request->Reply.Succeed(GM::Value::MakeObject({
        { "path", request->Path },
        { "width", request->Width },
        { "height", request->Height }
    }));
}
