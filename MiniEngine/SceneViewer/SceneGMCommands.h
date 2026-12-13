#pragma once

#include "GM.h"

namespace Math
{
    class Camera;
}

// SceneViewer GM command registrars.
// RegisterCameraGMCommands mutates camera pose only and requires a controller that reads
// from Camera as its single source of truth (e.g., FlyingFPSCamera, not OrbitCamera).
// The host must call Camera::Update() once per frame after GM::Server::Process() and
// stop GM::Server before destroying the referenced Camera.
void RegisterCameraGMCommands(GM::Registry& registry, Math::Camera& camera);
void RegisterScreenshotGMCommand(GM::Registry& registry);
