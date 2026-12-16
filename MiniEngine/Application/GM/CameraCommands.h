#pragma once

#include "GM.h"

namespace Math
{
    class Camera;
}

// Registers camera.get and camera.set against the given Camera.
// Mutates camera pose only and requires a controller that reads from Camera as its
// single source of truth (e.g., FlyingFPSCamera, not OrbitCamera).
// The host must call Camera::Update() once per frame after SceneGM::Process() and
// call SceneGM::Shutdown() before destroying the referenced Camera.
void RegisterCameraGMCommands(GM::Registry& registry, Math::Camera& camera);
