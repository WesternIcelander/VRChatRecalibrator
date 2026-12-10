#include "ipc_client.h"

#include <algorithm>

namespace vrcr::ipc {
namespace {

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

DWORD Remaining(ULONGLONG deadline)
{
    const ULONGLONG now = GetTickCount64();
    return now >= deadline ? 0 : static_cast<DWORD>(deadline - now);
}

} // namespace

bool IpcClient::Connect(std::string* error)
{
    if (IsConnected()) {
        return true;
    }
    if (!event_) {
        event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!event_) {
            if (error) *error = "CreateEvent failed: " + ErrorText(GetLastError());
            return false;
        }
    }
    const ULONGLONG deadline = GetTickCount64() + options_.connect_timeout_ms;
    for (;;) {
        // SECURITY_IDENTIFICATION: the server may identify but not
        // impersonate us.
        HANDLE h = CreateFileW(options_.pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
            OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
            nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            pipe_ = h;
            reader_.Reset();
            return true;
        }
        const DWORD e = GetLastError();
        const DWORD left = Remaining(deadline);
        if (e != ERROR_PIPE_BUSY && e != ERROR_FILE_NOT_FOUND) {
            if (error) *error = "cannot open the driver pipe: " + ErrorText(e);
            return false;
        }
        if (left == 0) {
            if (error) {
                *error = e == ERROR_PIPE_BUSY
                    ? "the driver pipe is busy (another client is connected)"
                    : "the driver pipe does not exist (is SteamVR running with vrchatrecal loaded?)";
            }
            return false;
        }
        if (e == ERROR_PIPE_BUSY) {
            // Returns early when the instance becomes free.
            if (!WaitNamedPipeW(options_.pipe_name.c_str(), std::min<DWORD>(left, 250))) {
                Sleep(std::min<DWORD>(left, 20));
            }
        } else {
            Sleep(std::min<DWORD>(left, 100));
        }
    }
}

void IpcClient::Disconnect()
{
    if (pipe_ != INVALID_HANDLE_VALUE) {
        CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
    }
    if (event_) {
        CloseHandle(event_);
        event_ = nullptr;
    }
    reader_.Reset();
}

bool IpcClient::WaitIo(OVERLAPPED& ov, DWORD timeoutMs, DWORD* n, const char* what, std::string* error)
{
    const DWORD w = WaitForSingleObject(ov.hEvent, timeoutMs);
    if (w == WAIT_OBJECT_0) {
        DWORD bytes = 0;
        if (GetOverlappedResult(pipe_, &ov, &bytes, FALSE)) {
            *n = bytes;
            return true;
        }
        const DWORD e = GetLastError();
        if (error) {
            *error = (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED || e == ERROR_NO_DATA)
                ? std::string("the driver closed the connection")
                : std::string(what) + " failed: " + ErrorText(e);
        }
        return false;
    }
    CancelIoEx(pipe_, &ov);
    DWORD ignored = 0;
    GetOverlappedResult(pipe_, &ov, &ignored, TRUE);
    if (error) {
        *error = w == WAIT_TIMEOUT ? std::string("timeout waiting for the driver (") + what + ")"
                                   : std::string(what) + " wait failed: " + ErrorText(GetLastError());
    }
    return false;
}

bool IpcClient::WriteAll(std::string_view data, std::string* error)
{
    const ULONGLONG deadline = GetTickCount64() + options_.io_timeout_ms;
    std::size_t off = 0;
    while (off < data.size()) {
        OVERLAPPED ov{};
        ov.hEvent = event_;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size() - off, 64 * 1024));
        if (!WriteFile(pipe_, data.data() + off, chunk, nullptr, &ov)) {
            const DWORD e = GetLastError();
            if (e != ERROR_IO_PENDING) {
                if (error) {
                    *error = (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED || e == ERROR_NO_DATA)
                        ? std::string("the driver closed the connection")
                        : "write failed: " + ErrorText(e);
                }
                return false;
            }
        }
        DWORD n = 0;
        if (!WaitIo(ov, Remaining(deadline), &n, "write", error)) {
            return false;
        }
        off += n;
    }
    return true;
}

bool IpcClient::ReadLine(std::string& line, std::string* error)
{
    const ULONGLONG deadline = GetTickCount64() + options_.io_timeout_ms;
    char buf[4096];
    for (;;) {
        const LineReader::Result r = reader_.Next(line);
        if (r == LineReader::Result::Line) {
            return true;
        }
        if (r == LineReader::Result::TooLong) {
            if (error) *error = "response line too long";
            return false;
        }
        OVERLAPPED ov{};
        ov.hEvent = event_;
        if (!ReadFile(pipe_, buf, sizeof(buf), nullptr, &ov)) {
            const DWORD e = GetLastError();
            if (e != ERROR_IO_PENDING) {
                if (error) {
                    *error = (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED)
                        ? std::string("the driver closed the connection")
                        : "read failed: " + ErrorText(e);
                }
                return false;
            }
        }
        DWORD n = 0;
        if (!WaitIo(ov, Remaining(deadline), &n, "response", error)) {
            return false;
        }
        reader_.Append(std::string_view(buf, n));
    }
}

bool IpcClient::SendLine(std::string_view line, std::string& responseLine, std::string* error)
{
    std::string data(line);
    data += '\n';
    const bool reused = IsConnected();
    if (!Connect(error)) {
        return false;
    }
    if (!WriteAll(data, error)) {
        Disconnect();
        if (!reused) {
            return false;
        }
        // The kept-open connection was dead (server restarted or dropped an
        // idle client). Nothing was delivered, so resending is safe.
        if (!Connect(error) || !WriteAll(data, error)) {
            Disconnect();
            return false;
        }
    }
    if (!ReadLine(responseLine, error)) {
        Disconnect();
        return false;
    }
    return true;
}

bool IpcClient::Send(const Request& request, Response& response, std::string* error)
{
    std::string line = EncodeRequest(request);
    if (!line.empty() && line.back() == '\n') {
        line.pop_back();
    }
    std::string reply;
    if (!SendLine(line, reply, error)) {
        return false;
    }
    std::string err;
    if (!ParseResponse(reply, response, &err)) {
        if (error) *error = "bad response from the driver: " + err;
        Disconnect();
        return false;
    }
    return true;
}

} // namespace vrcr::ipc
