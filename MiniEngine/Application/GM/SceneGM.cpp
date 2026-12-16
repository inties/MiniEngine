#include "SceneGM.h"
#include "CameraCommands.h"

#include "Utility.h"
#include "Util/CommandLineArg.h"

#include <string>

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

    uint32_t openConsole = 1;
    CommandLineArgs::GetInteger(L"gm-console", openConsole);
    if (openConsole != 0)
    {
        std::string consoleError;
        if (!m_Console.Launch(&consoleError))
            Utility::Print((consoleError + "\n").c_str());
    }

    return true;
}

void SceneGM::Process()
{
    m_Server.Process();
}

void SceneGM::Shutdown()
{
    m_Console.Close();
    // Stop server first so active reply cancel callbacks clear pending state
    // while feature objects are still valid, then unbind Display callbacks.
    m_Server.Stop();
    m_Screenshot.Shutdown();
}
