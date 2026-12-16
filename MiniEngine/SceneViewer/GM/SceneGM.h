#pragma once

#include "GM.h"
#include "GMConsole.h"
#include "Screenshot.h"

namespace Math
{
    class Camera;
}

// Owns SceneViewer's GM registry, server, and enabled GM feature modules.
class SceneGM
{
public:
    SceneGM();
    ~SceneGM();

    SceneGM(const SceneGM&) = delete;
    SceneGM& operator=(const SceneGM&) = delete;

    bool Initialize(Math::Camera& camera);
    void Process();
    void Shutdown();

private:
    GM::Registry m_Registry;
    Screenshot m_Screenshot;
    GM::Server m_Server;
    GM::Console m_Console;
};
