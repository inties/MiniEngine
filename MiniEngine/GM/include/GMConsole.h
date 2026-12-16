#pragma once

// Launches and manages the external Python GM interactive console for the current process.
// Kept independent from GM::Server so the IPC server stays agnostic to client launchers.

#include <memory>
#include <string>

namespace GM
{
    class Console
    {
    public:
        Console();
        ~Console();

        Console(const Console&) = delete;
        Console& operator=(const Console&) = delete;

        bool Launch(std::string* error = nullptr);
        void Close();

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
