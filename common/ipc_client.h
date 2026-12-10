#pragma once

// Client side of the driver pipe (protocol: ipc_protocol.h), shared by the
// overlay and ipc_cli. Windows only (library vrcr_ipc_client).
//
// One request at a time: Send() writes one line and reads one response line.
// Connect() retries until connect_timeout_ms while the pipe doesn't exist yet
// (driver not loaded) or is busy (the server serves one client at a time).
// Every read/write has io_timeout_ms; on a timeout or I/O error the
// connection is closed (the stream may be out of sync) and the next Send()
// reconnects. If the connection turns out to be dead when *writing* a request
// (server restarted, idle disconnect), Send() reconnects once and resends;
// a failure after the request was written is never retried, because the
// command may already have run.
//
// Not thread-safe: use one IpcClient per thread.

#include <windows.h>

#include <string>
#include <string_view>
#include <utility>

#include "ipc_protocol.h"

namespace vrcr::ipc {

class IpcClient {
public:
    struct Options {
        std::wstring pipe_name = kPipeName;
        DWORD connect_timeout_ms = 2000;
        DWORD io_timeout_ms = 5000; // per write and per response
    };

    IpcClient() = default;
    explicit IpcClient(Options options) : options_(std::move(options)) {}
    ~IpcClient() { Disconnect(); }
    IpcClient(const IpcClient&) = delete;
    IpcClient& operator=(const IpcClient&) = delete;

    const Options& GetOptions() const { return options_; }
    void SetOptions(Options options) { Disconnect(); options_ = std::move(options); }

    bool Connect(std::string* error = nullptr);
    void Disconnect();
    bool IsConnected() const { return pipe_ != INVALID_HANDLE_VALUE; }

    // Sends a request and parses the response (connects if needed).
    // false + *error on connection/timeout/protocol failure; a refused
    // command is a successful Send with response.ok == false.
    bool Send(const Request& request, Response& response, std::string* error = nullptr);

    // Raw variant (tests, debugging): `line` without '\n'; returns the
    // response line without '\n'.
    bool SendLine(std::string_view line, std::string& responseLine, std::string* error = nullptr);

private:
    bool WriteAll(std::string_view data, std::string* error);
    bool ReadLine(std::string& line, std::string* error);
    // false: failed or timed out (*error set; pending I/O cancelled).
    bool WaitIo(OVERLAPPED& ov, DWORD timeoutMs, DWORD* n, const char* what, std::string* error);

    Options options_;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE event_ = nullptr;
    LineReader reader_;
};

} // namespace vrcr::ipc
