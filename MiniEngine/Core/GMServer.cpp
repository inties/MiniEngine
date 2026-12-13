#include "pch.h"
#include "GM.h"

#include <sddl.h>
#include <mutex>
#include <optional>
#include <thread>

#pragma comment(lib, "advapi32.lib")

namespace
{
    HANDLE s_Pipe = INVALID_HANDLE_VALUE;
    HANDLE s_Stop = nullptr;
    HANDLE s_IO = nullptr;
    HANDLE s_ResponseReady = nullptr;
    std::thread s_Thread;
    std::mutex s_Mutex;
    std::optional<std::string> s_Request;
    std::string s_Response;

    HANDLE CreateUserPipe()
    {
        HANDLE token;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
            return INVALID_HANDLE_VALUE;

        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        std::vector<BYTE> user(size);
        const BOOL gotUser = GetTokenInformation(token, TokenUser, user.data(), size, &size);
        CloseHandle(token);

        LPWSTR sid;
        if (!gotUser || !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &sid))
            return INVALID_HANDLE_VALUE;

        const std::wstring sddl = std::wstring(L"D:P(A;;GA;;;") + sid + L")";
        LocalFree(sid);
        PSECURITY_DESCRIPTOR descriptor;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
            return INVALID_HANDLE_VALUE;

        SECURITY_ATTRIBUTES security = {sizeof(security), descriptor, FALSE};
        const std::wstring name = L"\\\\.\\pipe\\MiniEngine.GM." + std::to_wstring(GetCurrentProcessId());
        HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 0, &security);
        LocalFree(descriptor);
        return pipe;
    }

    template<class Operation>
    bool PipeIO(Operation operation, DWORD& transferred, bool connecting = false)
    {
        OVERLAPPED io = {};
        io.hEvent = s_IO;
        ResetEvent(s_IO);
        if (operation(&io, &transferred))
            return true;

        const DWORD error = GetLastError();
        if (error == ERROR_PIPE_CONNECTED && connecting)
            return true;
        if (error != ERROR_IO_PENDING)
            return false;

        const HANDLE events[] = {s_Stop, s_IO};
        if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
            return GetOverlappedResult(s_Pipe, &io, &transferred, FALSE);

        CancelIoEx(s_Pipe, &io);
        GetOverlappedResult(s_Pipe, &io, &transferred, TRUE);
        return false;
    }

    bool Read(char* buffer, DWORD capacity, DWORD& count)
    {
        return PipeIO([&](OVERLAPPED* io, DWORD* bytes) {
            return ReadFile(s_Pipe, buffer, capacity, bytes, io);
        }, count) && count != 0;
    }

    void ServeRequest()
    {
        std::string request;
        char chunk[4096];
        DWORD count;
        size_t newline;
        do
        {
            if (!Read(chunk, sizeof(chunk), count))
                return;
            request.append(chunk, count);
            newline = request.find('\n');
        }
        while (newline == std::string::npos && request.size() < 65536);

        if (newline == std::string::npos)
            return;

        {
            std::lock_guard<std::mutex> lock(s_Mutex);
            s_Request = request.substr(0, newline);
        }

        const HANDLE events[] = {s_Stop, s_ResponseReady};
        if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1)
            return;

        std::string response;
        {
            std::lock_guard<std::mutex> lock(s_Mutex);
            response.swap(s_Response);
        }
        if (PipeIO([&](OVERLAPPED* io, DWORD* bytes) {
            return WriteFile(s_Pipe, response.data(), static_cast<DWORD>(response.size()), bytes, io);
        }, count))
        {
            // 等待客户端读取响应后断开，退出时仍可取消等待。
            Read(chunk, sizeof(chunk), count);
        }
    }

    void Serve()
    {
        while (WaitForSingleObject(s_Stop, 0) == WAIT_TIMEOUT)
        {
            DWORD count = 0;
            if (PipeIO([](OVERLAPPED* io, DWORD*) { return ConnectNamedPipe(s_Pipe, io); }, count, true))
                ServeRequest();
            DisconnectNamedPipe(s_Pipe);
        }
    }
}

bool GM::Start()
{
    s_Pipe = CreateUserPipe();
    s_Stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s_IO = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s_ResponseReady = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (s_Pipe == INVALID_HANDLE_VALUE || !s_Stop || !s_IO || !s_ResponseReady)
    {
        Stop();
        return false;
    }
    s_Thread = std::thread(Serve);
    return true;
}

void GM::Stop()
{
    if (s_Thread.joinable())
    {
        SetEvent(s_Stop);
        s_Thread.join();
    }
    if (s_Pipe != INVALID_HANDLE_VALUE)
        CloseHandle(s_Pipe);
    if (s_Stop)
        CloseHandle(s_Stop);
    if (s_IO)
        CloseHandle(s_IO);
    if (s_ResponseReady)
        CloseHandle(s_ResponseReady);
    s_Pipe = INVALID_HANDLE_VALUE;
    s_Stop = s_IO = s_ResponseReady = nullptr;
    s_Request.reset();
    s_Response.clear();
}

void GM::Process()
{
    std::optional<std::string> request;
    {
        std::lock_guard<std::mutex> lock(s_Mutex);
        request.swap(s_Request);
    }
    if (!request)
        return;

    Execute(*request, [](Json response)
    {
        {
            std::lock_guard<std::mutex> lock(s_Mutex);
            s_Response = response.dump(-1, ' ', false, Json::error_handler_t::replace) + '\n';
        }
        SetEvent(s_ResponseReady);
    });
}

