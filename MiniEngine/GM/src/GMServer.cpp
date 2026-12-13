#include "GM.h"
#include "GMProtocol.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <sddl.h>

#include <mutex>
#include <thread>
#include <vector>

#pragma comment(lib, "advapi32.lib")

namespace GM
{
    namespace
    {
        constexpr DWORD kPipeBufferBytes = 65536;

        std::wstring Utf8ToWide(const std::string& text)
        {
            if (text.empty())
                return {};
            const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            if (length <= 0)
                return {};
            std::wstring wide(static_cast<size_t>(length), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &wide[0], length);
            return wide;
        }

        HANDLE CreateUserOnlyPipe(const std::string& pipePrefix)
        {
            HANDLE token = nullptr;
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
                return INVALID_HANDLE_VALUE;

            DWORD size = 0;
            GetTokenInformation(token, TokenUser, nullptr, 0, &size);
            std::vector<BYTE> user(size);
            const BOOL gotUser = GetTokenInformation(token, TokenUser, user.data(), size, &size);
            CloseHandle(token);

            LPWSTR sid = nullptr;
            if (!gotUser || !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &sid))
                return INVALID_HANDLE_VALUE;

            const std::wstring sddl = std::wstring(L"D:P(A;;GA;;;") + sid + L")";
            LocalFree(sid);

            PSECURITY_DESCRIPTOR descriptor = nullptr;
            if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
                return INVALID_HANDLE_VALUE;

            SECURITY_ATTRIBUTES security = { sizeof(security), descriptor, FALSE };
            const std::wstring name = L"\\\\.\\pipe\\" + Utf8ToWide(pipePrefix) + std::to_wstring(GetCurrentProcessId());
            HANDLE pipe = CreateNamedPipeW(
                name.c_str(),
                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                1,
                kPipeBufferBytes,
                kPipeBufferBytes,
                0,
                &security);
            LocalFree(descriptor);
            return pipe;
        }

        // Per-request context isolating decoded arguments, structured response, and completion event.
        struct RequestSession
        {
            std::string Command;
            Value Args;
            ReplyHandle ReplyControl;
            HANDLE ResponseEvent = nullptr;
            std::mutex ResponseMutex;
            bool ResponseOk = false;
            Value ResponsePayload;

            ~RequestSession()
            {
                if (ResponseEvent)
                    CloseHandle(ResponseEvent);
            }
        };
    }

    struct Server::Impl
    {
        Registry& CommandRegistry;
        std::string PipePrefix;
        HANDLE Pipe = INVALID_HANDLE_VALUE;
        HANDLE StopEvent = nullptr;
        HANDLE IOEvent = nullptr;
        std::thread WorkerThread;

        std::mutex QueueMutex;
        std::shared_ptr<RequestSession> PendingSession;
        ReplyHandle ActiveReply;

        Impl(Registry& registry, std::string pipePrefix)
            : CommandRegistry(registry), PipePrefix(std::move(pipePrefix))
        {
        }

        template<class Operation>
        bool PipeIO(Operation operation, DWORD& transferred, bool connecting = false)
        {
            OVERLAPPED io = {};
            io.hEvent = IOEvent;
            ResetEvent(IOEvent);
            if (operation(&io, &transferred))
                return true;

            const DWORD error = GetLastError();
            if (error == ERROR_PIPE_CONNECTED && connecting)
                return true;
            if (error != ERROR_IO_PENDING)
                return false;

            const HANDLE events[] = { StopEvent, IOEvent };
            if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
                return GetOverlappedResult(Pipe, &io, &transferred, FALSE) != FALSE;

            CancelIoEx(Pipe, &io);
            GetOverlappedResult(Pipe, &io, &transferred, TRUE);
            return false;
        }

        bool ReadPipe(char* buffer, DWORD capacity, DWORD& count)
        {
            return PipeIO([&](OVERLAPPED* io, DWORD* bytes)
            {
                return ReadFile(Pipe, buffer, capacity, bytes, io);
            }, count) && count != 0;
        }

        void WriteResponseAndDrain(const std::string& responseLine)
        {
            DWORD count = 0;
            if (PipeIO([&](OVERLAPPED* io, DWORD* bytes)
            {
                return WriteFile(Pipe, responseLine.data(), static_cast<DWORD>(responseLine.size()), bytes, io);
            }, count))
            {
                // Wait for the client to finish reading and close the connection; still cancellable on Stop().
                char drain[256];
                ReadPipe(drain, sizeof(drain), count);
            }
        }

        void ServeRequest()
        {
            std::string request;
            char chunk[4096];
            DWORD count = 0;
            size_t newline = std::string::npos;
            do
            {
                if (!ReadPipe(chunk, sizeof(chunk), count))
                    return;
                request.append(chunk, count);
                newline = request.find('\n');
            }
            while (newline == std::string::npos && request.size() < kPipeBufferBytes);

            if (newline == std::string::npos)
                return;

            std::string command;
            Value args;
            std::string decodeError;
            if (!Protocol::DecodeRequest(request.substr(0, newline), command, args, decodeError))
            {
                WriteResponseAndDrain(Protocol::EncodeResponse(false, Value(std::move(decodeError))) + '\n');
                return;
            }

            auto session = std::make_shared<RequestSession>();
            session->Command = std::move(command);
            session->Args = std::move(args);
            session->ResponseEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!session->ResponseEvent)
                return;

            std::weak_ptr<RequestSession> weakSession = session;
            session->ReplyControl = ReplyHandle::Create([weakSession](bool ok, Value payload)
            {
                if (auto locked = weakSession.lock())
                {
                    {
                        std::lock_guard<std::mutex> lock(locked->ResponseMutex);
                        locked->ResponseOk = ok;
                        locked->ResponsePayload = std::move(payload);
                    }
                    SetEvent(locked->ResponseEvent);
                }
            });

            {
                std::lock_guard<std::mutex> lock(QueueMutex);
                PendingSession = session;
                ActiveReply = session->ReplyControl;
            }

            const HANDLE events[] = { StopEvent, session->ResponseEvent };
            const DWORD waited = WaitForMultipleObjects(2, events, FALSE, INFINITE);
            if (waited != WAIT_OBJECT_0 + 1)
                return;

            bool ok = false;
            Value payload;
            {
                std::lock_guard<std::mutex> lock(session->ResponseMutex);
                ok = session->ResponseOk;
                payload = std::move(session->ResponsePayload);
            }

            WriteResponseAndDrain(Protocol::EncodeResponse(ok, payload) + '\n');
        }

        void ServeLoop()
        {
            while (WaitForSingleObject(StopEvent, 0) == WAIT_TIMEOUT)
            {
                DWORD count = 0;
                if (PipeIO([this](OVERLAPPED* io, DWORD*) { return ConnectNamedPipe(Pipe, io); }, count, true))
                    ServeRequest();
                DisconnectNamedPipe(Pipe);
            }
        }
    };

    Server::Server(Registry& registry, std::string pipePrefix)
        : m_Impl(std::make_unique<Impl>(registry, std::move(pipePrefix)))
    {
    }

    Server::~Server()
    {
        Stop();
    }

    bool Server::Start()
    {
        if (m_Impl->WorkerThread.joinable())
            return true;

        m_Impl->Pipe = CreateUserOnlyPipe(m_Impl->PipePrefix);
        m_Impl->StopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        m_Impl->IOEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (m_Impl->Pipe == INVALID_HANDLE_VALUE || !m_Impl->StopEvent || !m_Impl->IOEvent)
        {
            Stop();
            return false;
        }

        m_Impl->WorkerThread = std::thread([impl = m_Impl.get()]() { impl->ServeLoop(); });
        return true;
    }

    void Server::Stop()
    {
        if (!m_Impl)
            return;

        if (m_Impl->StopEvent)
            SetEvent(m_Impl->StopEvent);

        // Wait for the I/O thread to exit first so all Reply/OnCancel callbacks run strictly on the host thread.
        if (m_Impl->WorkerThread.joinable())
            m_Impl->WorkerThread.join();

        if (auto pending = std::move(m_Impl->PendingSession))
            pending->ReplyControl.Cancel();
        if (m_Impl->ActiveReply.IsActive())
            m_Impl->ActiveReply.Cancel();
        m_Impl->ActiveReply = ReplyHandle();

        if (m_Impl->Pipe != INVALID_HANDLE_VALUE)
            CloseHandle(m_Impl->Pipe);
        if (m_Impl->StopEvent)
            CloseHandle(m_Impl->StopEvent);
        if (m_Impl->IOEvent)
            CloseHandle(m_Impl->IOEvent);

        m_Impl->Pipe = INVALID_HANDLE_VALUE;
        m_Impl->StopEvent = nullptr;
        m_Impl->IOEvent = nullptr;
    }

    void Server::Process()
    {
        std::shared_ptr<RequestSession> session;
        {
            std::lock_guard<std::mutex> lock(m_Impl->QueueMutex);
            session = std::move(m_Impl->PendingSession);
        }

        if (!session || !session->ReplyControl.IsActive())
            return;

        m_Impl->CommandRegistry.Dispatch(session->Command, session->Args, session->ReplyControl.GetReply());
    }
}
