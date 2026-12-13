#include "SceneGM.h"
#include "CameraCommands.h"

SceneGM::SceneGM()
    : m_Server(m_Registry)
{
}

SceneGM::~SceneGM()
{
    Shutdown();
}

bool SceneGM::Initialize(Math::Camera& camera)
{
    RegisterCameraGMCommands(m_Registry, camera);
    m_Screenshot.Initialize(m_Registry);

    if (!m_Server.Start())
    {
        m_Screenshot.Shutdown();
        return false;
    }

    return true;
}

void SceneGM::Process()
{
    m_Server.Process();
}

void SceneGM::Shutdown()
{
    // Stop server first so active reply cancel callbacks clear pending state
    // while feature objects are still valid, then unbind Display callbacks.
    m_Server.Stop();
    m_Screenshot.Shutdown();
}
