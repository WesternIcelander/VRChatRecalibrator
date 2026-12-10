#include "ipc_server.h"

#include <algorithm>
#include <exception>
#include <utility>

namespace vrcr::ipc {
namespace {

constexpr DWORD kBufferBytes = 64 * 1024;

std::string ErrorText(DWORD code)
{
    char* buf = nullptr;
    const DWORD n = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<char*>(&buf), 0, nullptr);
    std::string text = n && buf ? std::string(buf, n) : std::string();
    if (buf) {
        LocalFree(buf);
    }
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' || text.back() == '.')) {
        text.pop_back();
    }
    return "error " + std::to_string(code) + (text.empty() ? "" : " (" + text + ")");
}

std::string Narrow(const std::wstring& w)
{
    std::string s;
    for (wchar_t c : w) {
        s += (c < 128) ? static_cast<char>(c) : '?';
    }
    return s;
}

// Best effort: the "id" of a request that failed to parse, so the error
// response can still be matched by the client.
std::optional<long long> TryExtractId(const std::string& line)
{
    const nlohmann::json j = nlohmann::json::parse(line, nullptr, false);
    if (j.is_object()) {
        const auto it = j.find("id");
        if (it != j.end() && it->is_number_integer()) {
            return it->get<long long>();
        }
    }
    return std::nullopt;
}

} // namespace

IpcServer::~IpcServer()
{
    Stop();
}

void IpcServer::Log(const std::string& text) const
{
    if (options_.log) {
        try {
            options_.log("ipc: " + text);
        } catch (...) {
        }
    }
}

bool IpcServer::Start(Options options, std::string* error)
{
    std::lock_guard<std::mutex> startLock(stop_mutex_);
    if (thread_.joinable()) {
        if (error) *error = "already running";
        return false;
    }
    options_ = std::move(options);

    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    io_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    response_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!stop_event_ || !io_event_ || !response_event_) {
        const DWORD e = GetLastError();
        if (error) *error = "CreateEvent failed: " + ErrorText(e);
        for (HANDLE* h : {&stop_event_, &io_event_, &response_event_}) {
            if (*h) CloseHandle(*h);
            *h = nullptr;
        }
        return false;
    }

    // One instance only: a second client gets ERROR_PIPE_BUSY and retries.
    // FILE_FLAG_FIRST_PIPE_INSTANCE: fail if another process already serves
    // this name instead of silently sharing it. Default DACL (creator, SYSTEM,
    // admins full access); remote clients are rejected.
    pipe_ = CreateNamedPipeW(options_.pipe_name.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, kBufferBytes, kBufferBytes, 0, nullptr);
    if (pipe_ == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        if (error) *error = "CreateNamedPipe(" + Narrow(options_.pipe_name) + ") failed: " + ErrorText(e);
        for (HANDLE* h : {&stop_event_, &io_event_, &response_event_}) {
            CloseHandle(*h);
            *h = nullptr;
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = true;
        connected_ = false;
        queue_.clear();
    }
    try {
        thread_ = std::thread([this] { ThreadMain(); });
    } catch (const std::exception& ex) {
        if (error) *error = std::string("thread start failed: ") + ex.what();
        CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
        for (HANDLE* h : {&stop_event_, &io_event_, &response_event_}) {
            CloseHandle(*h);
            *h = nullptr;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = false;
        return false;
    }
    Log("listening on " + Narrow(options_.pipe_name));
    return true;
}

void IpcServer::Stop()
{
    std::lock_guard<std::mutex> startLock(stop_mutex_);
    if (!thread_.joinable()) {
        return;
    }
    SetEvent(stop_event_);
    thread_.join();

    CloseHandle(pipe_);
    pipe_ = INVALID_HANDLE_VALUE;
    for (HANDLE* h : {&stop_event_, &io_event_, &response_event_}) {
        CloseHandle(*h);
        *h = nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& p : queue_) {
        p->abandoned = true;
    }
    queue_.clear();
    running_ = false;
    connected_ = false;
    Log("stopped");
}

bool IpcServer::Running() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return running_;
}

bool IpcServer::ClientConnected() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return connected_;
}

int IpcServer::ProcessPending(const Handler& handler)
{
    std::vector<std::shared_ptr<Pending>> items;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) {
            return 0;
        }
        items.swap(queue_);
    }
    int handled = 0;
    for (const auto& p : items) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (p->abandoned) {
                continue;
            }
        }
        Response r;
        try {
            r = handler(p->request);
        } catch (const std::exception& ex) {
            r = Response{};
            r.ok = false;
            r.error = std::string("internal error: ") + ex.what();
        } catch (...) {
            r = Response{};
            r.ok = false;
            r.error = "internal error";
        }
        if (!p->refusal.empty()) {
            r.ok = false;
            r.error = p->refusal;
        }
        r.id = p->request.id;
        ++handled;

        std::lock_guard<std::mutex> lock(mutex_);
        if (!p->abandoned) {
            p->response = std::move(r);
            p->done = true;
            SetEvent(response_event_);
        }
    }
    return handled;
}

int IpcServer::WaitIo(OVERLAPPED& ov, DWORD timeoutMs, DWORD* n, DWORD* lastError)
{
    HANDLE handles[2] = {stop_event_, ov.hEvent};
    const DWORD w = WaitForMultipleObjects(2, handles, FALSE, timeoutMs);
    if (w == WAIT_OBJECT_0 + 1) {
        DWORD bytes = 0;
        if (GetOverlappedResult(pipe_, &ov, &bytes, FALSE)) {
            if (n) *n = bytes;
            return 1;
        }
        if (lastError) *lastError = GetLastError();
        return 0;
    }
    // Stop, timeout or wait failure: cancel and wait for the cancellation so
    // the OVERLAPPED (on the caller's stack) is no longer in use.
    CancelIoEx(pipe_, &ov);
    DWORD ignored = 0;
    GetOverlappedResult(pipe_, &ov, &ignored, TRUE);
    if (w == WAIT_OBJECT_0) {
        return -1;
    }
    if (lastError) *lastError = (w == WAIT_TIMEOUT) ? WAIT_TIMEOUT : GetLastError();
    return 0;
}

void IpcServer::ThreadMain()
{
    while (ServeClient()) {
    }
}

bool IpcServer::ServeClient()
{
    // --- Wait for a client ---
    OVERLAPPED ov{};
    ov.hEvent = io_event_;
    ResetEvent(io_event_);
    bool connected = false;
    if (!ConnectNamedPipe(pipe_, &ov)) {
        const DWORD e = GetLastError();
        if (e == ERROR_PIPE_CONNECTED) {
            connected = true;
        } else if (e == ERROR_IO_PENDING) {
            DWORD n = 0, err = 0;
            const int w = WaitIo(ov, INFINITE, &n, &err);
            if (w < 0) {
                return false;
            }
            connected = (w == 1);
            if (!connected) {
                Log("ConnectNamedPipe failed: " + ErrorText(err));
            }
        } else if (e == ERROR_NO_DATA) {
            // A client connected and already closed its end.
            DisconnectNamedPipe(pipe_);
            return true;
        } else {
            Log("ConnectNamedPipe failed: " + ErrorText(e));
        }
    } else {
        connected = true;
    }
    if (!connected) {
        DisconnectNamedPipe(pipe_);
        // Don't spin on a persistent error.
        return WaitForSingleObject(stop_event_, 500) != WAIT_OBJECT_0;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        connected_ = true;
    }
    Log("client connected");

    // --- Serve it until it disconnects ---
    LineReader reader;
    std::string why = "client disconnected";
    bool stop = false;
    char buf[4096];
    for (;;) {
        OVERLAPPED rov{};
        rov.hEvent = io_event_;
        if (!ReadFile(pipe_, buf, sizeof(buf), nullptr, &rov)) {
            const DWORD e = GetLastError();
            if (e != ERROR_IO_PENDING) {
                if (e != ERROR_BROKEN_PIPE && e != ERROR_PIPE_NOT_CONNECTED) {
                    why = "read failed: " + ErrorText(e);
                }
                break;
            }
        }
        DWORD n = 0, err = 0;
        const DWORD timeout = options_.idle_timeout_ms ? options_.idle_timeout_ms : INFINITE;
        const int w = WaitIo(rov, timeout, &n, &err);
        if (w < 0) {
            stop = true;
            break;
        }
        if (w == 0) {
            if (err == WAIT_TIMEOUT) {
                why = "client idle, disconnected";
            } else if (err != ERROR_BROKEN_PIPE && err != ERROR_PIPE_NOT_CONNECTED &&
                       err != ERROR_OPERATION_ABORTED) {
                why = "read failed: " + ErrorText(err);
            }
            break;
        }
        if (n == 0) {
            continue;
        }
        reader.Append(std::string_view(buf, n));
        std::string line;
        bool ok = true;
        for (;;) {
            const LineReader::Result r = reader.Next(line);
            if (r == LineReader::Result::None) {
                break;
            }
            if (!HandleLine(line, r == LineReader::Result::TooLong)) {
                ok = false;
                break;
            }
        }
        if (!ok) {
            if (WaitForSingleObject(stop_event_, 0) == WAIT_OBJECT_0) {
                stop = true;
            } else {
                why = "write failed, client disconnected";
            }
            break;
        }
    }

    DisconnectNamedPipe(pipe_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        connected_ = false;
    }
    Log(stop ? "client disconnected (server stopping)" : why);
    return !stop;
}

bool IpcServer::HandleLine(const std::string& line, bool tooLong)
{
    auto p = std::make_shared<Pending>();
    if (tooLong) {
        p->refusal = "request line too long (max " + std::to_string(kMaxLineBytes) + " bytes)";
    } else {
        std::string err;
        if (!ParseRequest(line, p->request, &err)) {
            p->request = Request{};
            p->request.id = TryExtractId(line);
            p->refusal = "bad request: " + err;
        } else if (IsDebugOnly(p->request.command) && !kDebugCommandsEnabled) {
            p->refusal = std::string("'") + CommandName(p->request.command) +
                         "' is only available in debug builds";
            const auto id = p->request.id;
            p->request = Request{};
            p->request.id = id;
        }
    }
    if (!p->refusal.empty()) {
        Log(p->refusal);
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        ResetEvent(response_event_);
        queue_.push_back(p);
    }

    // Wait for ProcessPending on the RunFrame thread.
    Response response;
    const ULONGLONG deadline = GetTickCount64() + options_.response_timeout_ms;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (p->done) {
                response = std::move(p->response);
                break;
            }
        }
        const ULONGLONG now = GetTickCount64();
        const DWORD remaining = now >= deadline ? 0 : static_cast<DWORD>(deadline - now);
        HANDLE handles[2] = {stop_event_, response_event_};
        const DWORD w = remaining ? WaitForMultipleObjects(2, handles, FALSE, remaining) : WAIT_TIMEOUT;
        if (w == WAIT_OBJECT_0 + 1) {
            continue;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (p->done) { // finished just in time
            response = std::move(p->response);
            break;
        }
        p->abandoned = true;
        queue_.erase(std::remove(queue_.begin(), queue_.end(), p), queue_.end());
        if (w == WAIT_OBJECT_0) {
            return false; // stopping
        }
        response = Response{};
        response.ok = false;
        response.id = p->request.id;
        response.error = "timeout: the driver did not handle the request within " +
                         std::to_string(options_.response_timeout_ms) + " ms";
        break;
    }
    return WriteAll(EncodeResponse(response));
}

bool IpcServer::WriteAll(const std::string& data)
{
    std::size_t off = 0;
    while (off < data.size()) {
        OVERLAPPED ov{};
        ov.hEvent = io_event_;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size() - off, kBufferBytes));
        if (!WriteFile(pipe_, data.data() + off, chunk, nullptr, &ov)) {
            const DWORD e = GetLastError();
            if (e != ERROR_IO_PENDING) {
                return false;
            }
        }
        DWORD n = 0, err = 0;
        if (WaitIo(ov, options_.write_timeout_ms ? options_.write_timeout_ms : INFINITE, &n, &err) != 1) {
            return false;
        }
        off += n;
    }
    return true;
}

} // namespace vrcr::ipc
