#include "pipe_server.h"

#include <vector>

namespace testrig {

bool PipeServer::Start(const char* pipeName, Handler handler)
{
    Stop();
    m_name = pipeName;
    m_handler = std::move(handler);
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_stopEvent) {
        return false;
    }
    m_thread = std::thread(&PipeServer::ThreadMain, this);
    return true;
}

void PipeServer::Stop()
{
    if (m_stopEvent) {
        SetEvent(m_stopEvent);
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
    if (m_stopEvent) {
        CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
}

bool PipeServer::WaitIo(HANDLE pipe, OVERLAPPED& ov, DWORD& transferred)
{
    const HANDLE handles[2] = {m_stopEvent, ov.hEvent};
    const DWORD r = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    if (r != WAIT_OBJECT_0 + 1) {
        CancelIoEx(pipe, &ov);
        GetOverlappedResult(pipe, &ov, &transferred, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, &ov, &transferred, FALSE) != FALSE;
}

void PipeServer::ThreadMain()
{
    while (WaitForSingleObject(m_stopEvent, 0) != WAIT_OBJECT_0) {
        HANDLE pipe = CreateNamedPipeA(
            m_name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096,
            65536, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            // Another instance owns the name, or a transient error: retry later.
            if (WaitForSingleObject(m_stopEvent, 1000) == WAIT_OBJECT_0) {
                return;
            }
            continue;
        }

        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool connected = false;
        if (ConnectNamedPipe(pipe, &ov)) {
            connected = true;
        } else {
            const DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = true;
            } else if (err == ERROR_IO_PENDING) {
                DWORD dummy = 0;
                connected = WaitIo(pipe, ov, dummy);
            }
        }
        CloseHandle(ov.hEvent);

        if (connected) {
            ServeClient(pipe);
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

void PipeServer::ServeClient(HANDLE pipe)
{
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::string pending;
    char buf[4096];

    for (;;) {
        ResetEvent(ov.hEvent);
        DWORD got = 0;
        if (!ReadFile(pipe, buf, sizeof(buf), nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) {
            break; // client gone
        }
        if (!WaitIo(pipe, ov, got) || got == 0) {
            break;
        }
        pending.append(buf, got);

        size_t nl;
        while ((nl = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, nl);
            pending.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            std::string response = m_handler(line);
            response += '\n';

            size_t off = 0;
            while (off < response.size()) {
                ResetEvent(ov.hEvent);
                DWORD written = 0;
                if (!WriteFile(pipe, response.data() + off, static_cast<DWORD>(response.size() - off),
                               nullptr, &ov) &&
                    GetLastError() != ERROR_IO_PENDING) {
                    CloseHandle(ov.hEvent);
                    return;
                }
                if (!WaitIo(pipe, ov, written)) {
                    CloseHandle(ov.hEvent);
                    return;
                }
                off += written;
            }
        }
        if (pending.size() > 65536) {
            break; // garbage without newlines
        }
    }
    CloseHandle(ov.hEvent);
}

} // namespace testrig
