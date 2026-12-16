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

        // Creates a Job Object whose assigned processes terminate automatically when the handle closes
        // (including on normal Close(), host crashes, or debugger termination).
        HANDLE CreateKillOnCloseJob()
        {
            HANDLE job = CreateJobObjectW(nullptr, nullptr);
            if (!job)
                return nullptr;

            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            {
                CloseHandle(job);
                return nullptr;
            }

            return job;
        }
    }

    struct Console::Impl
    {
        HANDLE Job = nullptr;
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
        Close();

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
        HANDLE job = CreateKillOnCloseJob();
        const DWORD creationFlags = CREATE_NEW_CONSOLE | (job ? CREATE_SUSPENDED : 0);
        STARTUPINFOW startup = {};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process = {};
        // The client waits for the first GM response; host startup must finish before Update dispatches it.
        if (!CreateProcessW(python.c_str(), &command[0], nullptr, nullptr, FALSE, creationFlags,
            nullptr, hostDirectory.c_str(), &startup, &process))
        {
            if (job)
                CloseHandle(job);
            SetError(error, "Could not open the GM console (Win32 error " + std::to_string(GetLastError()) + ").");
            return false;
        }

        if (job)
        {
            // Assign before resuming so the child cannot outlive the host even on immediate exit;
            // fall back gracefully if a restricted environment disallows nested jobs.
            if (AssignProcessToJobObject(job, process.hProcess))
                m_Impl->Job = job;
            else
                CloseHandle(job);

            ResumeThread(process.hThread);
        }

        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return true;
    }

    void Console::Close()
    {
        if (m_Impl && m_Impl->Job)
        {
            CloseHandle(m_Impl->Job);
            m_Impl->Job = nullptr;
        }
    }
}
