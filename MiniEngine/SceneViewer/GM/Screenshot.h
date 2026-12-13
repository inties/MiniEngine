#pragma once

#include "GM.h"

#include <cstdint>
#include <memory>

class ColorBuffer;
class GraphicsContext;

// Registers the screenshot GM command, binds Display Present callbacks, and owns
// the single pending capture request and GPU readback lifecycle.
class Screenshot
{
public:
    Screenshot();
    ~Screenshot();

    Screenshot(const Screenshot&) = delete;
    Screenshot& operator=(const Screenshot&) = delete;

    void Initialize(GM::Registry& registry);
    void Shutdown();

private:
    struct PendingRequest;

    void HandleCommand(const GM::Value& args, GM::Reply reply);
    void OnPresent(GraphicsContext& context, ColorBuffer& backBuffer);
    void OnAfterPresent(uint64_t fenceValue);

    std::unique_ptr<PendingRequest> m_Pending;
    bool m_Bound = false;
};
