#pragma once

// Named pipe server of the driver (protocol: common/ipc_protocol.h).
//
// Up to Options::max_clients clients at once (default 4: the overlay keeps a
// connection open while ipc_cli or a test talks to the driver). Each client
// gets its own overlapped pipe instance (byte mode, local clients only:
// PIPE_REJECT_REMOTE_CLIENTS, default DACL) served by its own thread; when
// the client disconnects (or stays idle longer than idle_timeout_ms) the
// instance waits for the next client. A client that finds every instance in
// use gets ERROR_PIPE_BUSY and retries (IpcClient does).
//
// Requests are not executed on the pipe threads. Each parsed request is
// queued and the pipe thread waits (up to response_timeout_ms) until the
// RunFrame thread calls ProcessPending(), which runs the handler and posts the
// response back. Requests of one client are answered in order; requests of
// different clients are handled in arrival order. On timeout the client gets
// {"ok":false,"error":"timeout..."} and the request is withdrawn if it hasn't
// started yet.
//
// Requests the server refuses itself still get a status: malformed lines,
// over-long lines and debug-only commands in builds without debug commands
// are passed to the handler as a plain `status` request, and the response is
// then turned into ok=false with the error.
//
// Stop() signals an event, cancels pending I/O and joins the threads; it never
// waits for the RunFrame thread, so it is safe to call from Cleanup (also while
// clients are connected or requests are waiting). The destructor calls Stop().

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
        int max_clients = 4;              // pipe instances (1..PIPE_UNLIMITED_INSTANCES-1)
        DWORD response_timeout_ms = 2000; // wait for ProcessPending per request
        DWORD idle_timeout_ms = 0;        // drop a silent client after this; 0 = never
        DWORD write_timeout_ms = 2000;    // client not reading -> disconnect it
        // Diagnostics (connects, disconnects, errors). Called from the pipe
        // threads (serialised by the server); must not block. Optional.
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

    // Creates the pipe instances (fails if another server already owns the
    // name) and starts the threads. Returns false with *error on failure.
    bool Start(Options options, std::string* error = nullptr);
    bool Start(std::string* error = nullptr) { return Start(Options{}, error); }
    // Idempotent. Safe from any thread except the handler itself.
    void Stop();

    // Call from the RunFrame thread every frame: executes queued requests.
    // Returns the number of requests handled.
    int ProcessPending(const Handler& handler);

    bool Running() const;
    bool ClientConnected() const { return ConnectedClients() > 0; }
    int ConnectedClients() const;

private:
    struct Instance {
        int number = 0;
        HANDLE pipe = INVALID_HANDLE_VALUE;
        HANDLE io_event = nullptr;
        HANDLE response_event = nullptr; // set when one of its requests is done
        std::thread thread;
    };

    struct Pending {
        Request request;
        std::string refusal; // non-empty: answer with status + ok=false
        bool done = false;
        bool abandoned = false;
        Response response;
        HANDLE response_event = nullptr; // of the instance that waits for it
    };

    void ThreadMain(Instance& inst);
    bool ServeClient(Instance& inst); // false: stop requested
    bool HandleLine(Instance& inst, const std::string& line, bool tooLong); // false: stop or I/O error
    bool WriteAll(Instance& inst, const std::string& data);
    // Waits for overlapped I/O on inst.pipe. 1 = completed (bytes in *n),
    // 0 = failed/timeout (I/O cancelled), -1 = stop requested (I/O cancelled).
    int WaitIo(Instance& inst, OVERLAPPED& ov, DWORD timeoutMs, DWORD* n, DWORD* lastError);
    void Log(const std::string& text);
    void CloseInstances();

    Options options_;
    HANDLE stop_event_ = nullptr;
    std::vector<std::unique_ptr<Instance>> instances_;
    std::mutex stop_mutex_; // serialises Start/Stop
    std::mutex log_mutex_;  // serialises options_.log calls

    mutable std::mutex mutex_; // guards queue_, Pending fields, connected_, running_
    std::vector<std::shared_ptr<Pending>> queue_;
    int connected_ = 0;
    bool running_ = false;
};

} // namespace vrcr::ipc
