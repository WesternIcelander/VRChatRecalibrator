#include "log.h"

#include <windows.h>
#include <shlobj.h>

#include <openvr_driver.h>

#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <system_error>

namespace vrcr::log {
namespace {

constexpr LONGLONG kRotateBytes = 1024 * 1024;

std::mutex g_dirMutex; // guards g_dataDir
std::wstring g_dataDir; // override; empty = default

std::mutex g_mutex;
HANDLE g_file = INVALID_HANDLE_VALUE;
LONGLONG g_size = 0;

HANDLE OpenLogFile(const std::wstring& path)
{
    // Shared read/write/delete so tests and editors can read it while vrserver runs.
    return CreateFileW(path.c_str(), FILE_APPEND_DATA,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                       OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

// Caller holds g_mutex.
void OpenLocked()
{
    if (g_file != INVALID_HANDLE_VALUE) {
        return;
    }
    const std::wstring path = LogFilePath();
    if (path.empty()) {
        return;
    }
    g_file = OpenLogFile(path);
    if (g_file == INVALID_HANDLE_VALUE) {
        return;
    }
    LARGE_INTEGER size{};
    g_size = GetFileSizeEx(g_file, &size) ? size.QuadPart : 0;
}

// Caller holds g_mutex.
void RotateIfNeededLocked()
{
    if (g_file == INVALID_HANDLE_VALUE || g_size < kRotateBytes) {
        return;
    }
    const std::wstring path = LogFilePath();
    CloseHandle(g_file);
    g_file = INVALID_HANDLE_VALUE;
    MoveFileExW(path.c_str(), (path + L".1").c_str(), MOVEFILE_REPLACE_EXISTING);
    OpenLocked();
}

} // namespace

std::wstring DefaultDataDirectory()
{
    PWSTR appData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData))) {
        CoTaskMemFree(appData);
        return {};
    }
    std::wstring dir = std::wstring(appData) + L"\\VRChatRecalibrator";
    CoTaskMemFree(appData);
    return dir;
}

void SetDataDirectory(const std::wstring& dir)
{
    std::lock_guard lock(g_dirMutex);
    g_dataDir = dir;
}

std::wstring DataDirectory()
{
    std::wstring dir;
    {
        std::lock_guard lock(g_dirMutex);
        dir = g_dataDir;
    }
    if (dir.empty()) {
        dir = DefaultDataDirectory();
    }
    if (dir.empty()) {
        return {};
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (!std::filesystem::is_directory(dir, ec)) {
        return {};
    }
    return dir;
}

std::wstring LogFilePath()
{
    const std::wstring dir = DataDirectory();
    return dir.empty() ? std::wstring() : dir + L"\\driver.log";
}

void Init()
{
    std::lock_guard lock(g_mutex);
    OpenLocked();
}

void Shutdown()
{
    std::lock_guard lock(g_mutex);
    if (g_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
    }
}

void Write(const char* fmt, ...)
{
    char message[2048];
    va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);
    if (n < 0) {
        return;
    }

    // SteamVR's own log (prefixed with the driver name by vrserver).
    if (vr::VRDriverLog()) {
        vr::VRDriverLog()->Log(message);
    }

    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[2200];
    const int len = std::snprintf(line, sizeof(line),
                                  "%04u-%02u-%02u %02u:%02u:%02u.%03u [%5lu] %s\r\n", t.wYear,
                                  t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
                                  t.wMilliseconds, GetCurrentThreadId(), message);
    if (len <= 0) {
        return;
    }
    const DWORD bytes = static_cast<DWORD>(len < static_cast<int>(sizeof(line))
                                               ? len
                                               : static_cast<int>(sizeof(line)) - 1);

    std::lock_guard lock(g_mutex);
    if (g_file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    if (WriteFile(g_file, line, bytes, &written, nullptr)) {
        g_size += written;
    }
    RotateIfNeededLocked();
}

} // namespace vrcr::log
