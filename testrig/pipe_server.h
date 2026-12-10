// TEST ONLY. A minimal line-based named pipe server: one client at a time,
// each request is one line (LF or CRLF terminated), each response is one line.
// Runs on its own thread; Stop() returns promptly (overlapped I/O + stop event).
#pragma once

#include <windows.h>

#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace testrig {

class PipeServer {
public:
    // handler: request line (without line terminator) -> response line (without '\n').
    using Handler = std::function<std::string(const std::string&)>;

    PipeServer() = default;
    ~PipeServer() { Stop(); }
    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;

    bool Start(const char* pipeName, Handler handler);
    void Stop();

private:
    void ThreadMain();
    // Waits for an overlapped operation or the stop event. false = stopped or failed.
    bool WaitIo(HANDLE pipe, OVERLAPPED& ov, DWORD& transferred);
    void ServeClient(HANDLE pipe);

    std::string m_name;
    Handler m_handler;
    HANDLE m_stopEvent = nullptr;
    std::thread m_thread;
};

} // namespace testrig
