#pragma once

#include "../Core/pch.h"
#include "../Core/VectorMath.h"

#include <cstdint>
#include <string>

struct SceneNode
{
    static constexpr uint32_t kInvalidIndex = UINT32_MAX;

    int32_t id = 0;
    std::string name;
    uint32_t parentIndex = kInvalidIndex;

    Math::UniformTransform localTransform = Math::UniformTransform(Math::kIdentity);
    Math::UniformTransform worldTransform = Math::UniformTransform(Math::kIdentity);
};
