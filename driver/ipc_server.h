#pragma once

// Named pipe server of the driver (protocol: common/ipc_protocol.h).
//
// A background thread owns one overlapped pipe instance (byte mode, local
// clients only: PIPE_REJECT_REMOTE_CLIENTS, default DACL) and serves one
// client at a time; when the client disconnects (or stays idle longer than
// idle_timeout_ms) the same instance waits for the next client.
//
// Requests are not executed on the pipe thread. Each parsed request is queued
// and the pipe thread waits (up to response_timeout_ms) until the RunFrame
// thread calls ProcessPending(), which runs the handler and posts the
// response back. On timeout the client gets {"ok":false,"error":"timeout..."}
// and the request is withdrawn if it hasn't started yet.
//
// Requests the server refuses itself still get a status: malformed lines,
// over-long lines and debug-only commands in builds without debug commands
// are passed to the handler as a plain `status` request, and the response is
// then turned into ok=false with the error.
//
// Stop() signals an event, cancels pending I/O and joins the thread; it never
// waits for the RunFrame thread, so it is safe to call from Cleanup (also while
// a client is connected or a request is waiting). The destructor calls Stop().

#include <windows.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ipc_protocol.h"

namespace vrcr::ipc {

class IpcServer {
public:
    struct Options {
        std::wstring pipe_name = kPipeName;
        DWORD response_timeout_ms = 2000; // wait for ProcessPending per request
        DWORD idle_timeout_ms = 0;        // drop a silent client after this; 0 = never
        DWORD write_timeout_ms = 2000;    // client not reading -> disconnect it
        // Diagnostics (connects, disconnects, errors). Called from the pipe
        // thread; must be thread-safe. Optional.
        std::function<void(const std::string&)> log;
    };

    // Runs a request on the calling (RunFrame) thread. Should always fill
    // response.status. The server sets response.id itself. Exceptions are
    // caught and turned into ok=false.
    using Handler = std::function<Response(const Request&)>;

    IpcServer() = default;
    ~IpcServer();
    IpcServer(const IpcServer&) = delete;
    IpcServer& operator=(const IpcServer&) = delete;

    // Creates the pipe (fails if another server already owns the name) and
    // starts the thread. Returns false with *error on failure.
    bool Start(Options options, std::string* error = nullptr);
    bool Start(std::string* error = nullptr) { return Start(Options{}, error); }
    // Idempotent. Safe from any thread except the handler itself.
    void Stop();

    // Call from the RunFrame thread every frame: executes queued requests.
    // Returns the number of requests handled.
    int ProcessPending(const Handler& handler);

    bool Running() const;
    bool ClientConnected() const;

private:
    struct Pending {
        Request request;
        std::string refusal; // non-empty: answer with status + ok=false
        bool done = false;
        bool abandoned = false;
        Response response;
    };

    void ThreadMain();
    bool ServeClient();           // false: stop requested
    bool HandleLine(const std::string& line, bool tooLong); // false: stop or I/O error
    bool WriteAll(const std::string& data);
    // Waits for overlapped I/O on pipe_. 1 = completed (bytes in *n),
    // 0 = failed/timeout (I/O cancelled), -1 = stop requested (I/O cancelled).
    int WaitIo(OVERLAPPED& ov, DWORD timeoutMs, DWORD* n, DWORD* lastError);
    void Log(const std::string& text) const;

    Options options_;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE stop_event_ = nullptr;
    HANDLE io_event_ = nullptr;
    HANDLE response_event_ = nullptr;
    std::thread thread_;
    std::mutex stop_mutex_; // serialises Start/Stop

    mutable std::mutex mutex_; // guards queue_, Pending fields, connected_, running_
    std::vector<std::shared_ptr<Pending>> queue_;
    bool connected_ = false;
    bool running_ = false;
};

} // namespace vrcr::ipc
