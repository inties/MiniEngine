// Implements GM::Console by locating the deployed gm\gm.py client beside the host executable
// and launching it in a dedicated console window bound to the current process PID.

#include "GMConsole.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace GM
{
    namespace
    {
        void SetError(std::string* error, std::string message)
        {
            if (error)
                *error = std::move(message);
        }
    }

    struct Console::Impl
    {
    };

    Console::Console()
        : m_Impl(std::make_unique<Impl>())
    {
    }

    Console::~Console()
    {
        Close();
    }

    bool Console::Launch(std::string* error)
    {
        constexpr DWORD kPathCapacity = 32768;
        std::wstring hostPath(kPathCapacity, L'\0');
        const DWORD hostLength = GetModuleFileNameW(nullptr, &hostPath[0], kPathCapacity);
        if (hostLength == 0 || hostLength >= kPathCapacity)
        {
            SetError(error, "Could not locate host executable for the GM console.");
            return false;
        }

        hostPath.resize(hostLength);
        const auto separator = hostPath.find_last_of(L"\\/");
        if (separator == std::wstring::npos)
        {
            SetError(error, "Could not determine host executable directory for the GM console.");
            return false;
        }

        const std::wstring hostDirectory = hostPath.substr(0, separator + 1);
        const std::wstring script = hostDirectory + L"gm\\gm.py";
        const DWORD scriptAttrs = GetFileAttributesW(script.c_str());
        if (scriptAttrs == INVALID_FILE_ATTRIBUTES || (scriptAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0)
        {
            SetError(error, "GM console script (gm\\gm.py) not found beside the executable.");
            return false;
        }

        // Resolve Python from PATH, not from the host's current working directory.
        const DWORD pathSize = GetEnvironmentVariableW(L"PATH", nullptr, 0);
        std::wstring path(pathSize, L'\0');
        const DWORD pathLength = pathSize ? GetEnvironmentVariableW(L"PATH", &path[0], pathSize) : 0;
        std::wstring python(kPathCapacity, L'\0');
        const DWORD pythonLength = pathLength && pathLength < pathSize
            ? SearchPathW(path.c_str(), L"python.exe", nullptr, kPathCapacity, &python[0], nullptr)
            : 0;
        if (pythonLength == 0 || pythonLength >= kPathCapacity)
        {
            SetError(error, "GM console requires python.exe on PATH.");
            return false;
        }

        python.resize(pythonLength);
        std::wstring command = L"\"" + python + L"\" \"" + script + L"\" --interactive --pid " +
            std::to_wstring(GetCurrentProcessId());
        STARTUPINFOW startup = {};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process = {};
        // The client waits for the first GM response; host startup must finish before Update dispatches it.
        if (!CreateProcessW(python.c_str(), &command[0], nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE,
            nullptr, hostDirectory.c_str(), &startup, &process))
        {
            SetError(error, "Could not open the GM console (Win32 error " + std::to_string(GetLastError()) + ").");
            return false;
        }

        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return true;
    }

    void Console::Close()
    {
    }
}
