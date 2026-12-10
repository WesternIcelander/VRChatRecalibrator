#include "log.h"

#include <windows.h>

#include <cstdio>
#include <mutex>
#include <system_error>
#include <vector>

namespace vrcr::overlay {

namespace {

std::mutex g_mutex;
FILE* g_file = nullptr;
bool g_opened = false;
bool g_stderr = false;
std::vector<std::string> g_buffer;

std::string Timestamp()
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u:%02u.%03u", t.wYear, t.wMonth, t.wDay, t.wHour,
                  t.wMinute, t.wSecond, t.wMilliseconds);
    return buf;
}

} // namespace

void LogOpen(const std::filesystem::path& path)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file) {
        std::fclose(g_file);
        g_file = nullptr;
    }
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (std::filesystem::exists(path, ec) && std::filesystem::file_size(path, ec) > 1024 * 1024) {
        std::filesystem::path old = path;
        old += ".1";
        std::filesystem::remove(old, ec);
        std::filesystem::rename(path, old, ec);
    }
    g_file = _wfsopen(path.c_str(), L"ab", _SH_DENYWR);
    g_opened = true;
    if (g_file) {
        for (const auto& l : g_buffer)
            std::fwrite(l.data(), 1, l.size(), g_file);
        std::fflush(g_file);
    }
    g_buffer.clear();
}

void Log(const std::string& line)
{
    const std::string text = Timestamp() + " " + line + "\n";
    std::lock_guard<std::mutex> lock(g_mutex);
    OutputDebugStringA(("vrchatrecal_overlay: " + text).c_str());
    if (g_stderr) {
        std::fwrite(text.data(), 1, text.size(), stderr);
        std::fflush(stderr);
    }
    if (g_file) {
        std::fwrite(text.data(), 1, text.size(), g_file);
        std::fflush(g_file);
    } else if (!g_opened && g_buffer.size() < 1000) {
        g_buffer.push_back(text);
    }
}

void LogToStderr(bool on)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_stderr = on;
}

} // namespace vrcr::overlay
