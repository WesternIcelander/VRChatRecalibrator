#include "overlay_launcher.h"

#include <windows.h>

#include <exception>
#include <filesystem>
#include <string>

#include "log.h"

namespace vrcr::overlay_launcher {
namespace {

constexpr wchar_t kOverlayExe[] = L"vrchatrecal_overlay.exe";
constexpr wchar_t kOverlayMutex[] = L"Local\\VRChatRecalibratorOverlay";

HANDLE g_job = nullptr;
HANDLE g_process = nullptr;
DWORD g_pid = 0;

std::string Narrow(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// Folder of driver_vrchatrecal.dll (bin/win64 of the driver folder).
std::filesystem::path DriverDllDir()
{
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&DriverDllDir), &self)) {
        return {};
    }
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(self, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0 || n >= buf.size())
        return {};
    buf.resize(n);
    return std::filesystem::path(buf).parent_path();
}

bool OverlayMutexExists()
{
    HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, kOverlayMutex);
    if (m) {
        CloseHandle(m);
        return true;
    }
    // ERROR_ACCESS_DENIED also means it exists (created by another user/integrity level).
    return GetLastError() == ERROR_ACCESS_DENIED;
}

void CloseHandles()
{
    if (g_process) {
        CloseHandle(g_process);
        g_process = nullptr;
    }
    if (g_job) {
        CloseHandle(g_job); // kills whatever is still in the job
        g_job = nullptr;
    }
    g_pid = 0;
}

bool StartImpl()
{
    if (g_process) {
        VRCR_LOG("overlay: already started (pid %lu)", g_pid);
        return false;
    }
    if (OverlayMutexExists()) {
        VRCR_LOG("overlay: another vrchatrecal_overlay is already running, not starting one");
        return false;
    }
    const std::filesystem::path dir = DriverDllDir();
    if (dir.empty()) {
        VRCR_LOG("overlay: cannot locate the driver DLL (error %lu)", GetLastError());
        return false;
    }
    const std::filesystem::path exe = dir / kOverlayExe;
    std::error_code ec;
    if (!std::filesystem::exists(exe, ec)) {
        VRCR_LOG("overlay: %s not found, not starting it", Narrow(exe.wstring()).c_str());
        return false;
    }

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) {
        VRCR_LOG("overlay: CreateJobObject failed (error %lu); starting it without a job", GetLastError());
    } else {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits)) {
            VRCR_LOG("overlay: SetInformationJobObject failed (error %lu)", GetLastError());
        }
    }

    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                        nullptr, dir.c_str(), &si, &pi)) {
        VRCR_LOG("overlay: CreateProcess %s failed (error %lu)", Narrow(exe.wstring()).c_str(), GetLastError());
        if (job)
            CloseHandle(job);
        return false;
    }
    bool inJob = false;
    if (job) {
        inJob = AssignProcessToJobObject(job, pi.hProcess) != FALSE;
        if (!inJob)
            VRCR_LOG("overlay: AssignProcessToJobObject failed (error %lu); it is stopped at Cleanup only",
                     GetLastError());
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    g_process = pi.hProcess;
    g_pid = pi.dwProcessId;
    g_job = job;
    VRCR_LOG("overlay: started %s (pid %lu%s)", Narrow(exe.wstring()).c_str(), g_pid,
             inJob ? ", job: kill on close" : "");
    return true;
}

void StopImpl(const std::function<void()>& pump, unsigned waitMs)
{
    if (!g_process)
        return;
    DWORD code = STILL_ACTIVE;
    if (WaitForSingleObject(g_process, 0) == WAIT_OBJECT_0) {
        GetExitCodeProcess(g_process, &code);
        VRCR_LOG("overlay: had already exited (pid %lu, exit code %lu)", g_pid, code);
        CloseHandles();
        return;
    }
    const ULONGLONG start = GetTickCount64();
    bool exited = false;
    while (GetTickCount64() - start < waitMs) {
        if (pump) {
            try {
                pump();
            } catch (...) {
            }
        }
        if (WaitForSingleObject(g_process, 20) == WAIT_OBJECT_0) {
            exited = true;
            break;
        }
    }
    if (exited) {
        GetExitCodeProcess(g_process, &code);
        VRCR_LOG("overlay: exited after %llu ms (pid %lu, exit code %lu)", GetTickCount64() - start, g_pid, code);
    } else {
        VRCR_LOG("overlay: still running after %u ms, terminating it (pid %lu)", waitMs, g_pid);
        TerminateProcess(g_process, 1);
        WaitForSingleObject(g_process, 1000);
    }
    CloseHandles();
}

} // namespace

bool Start()
{
    try {
        return StartImpl();
    } catch (const std::exception& ex) {
        VRCR_LOG("overlay: start: exception: %s", ex.what());
    } catch (...) {
        VRCR_LOG("overlay: start: exception");
    }
    return false;
}

bool Running()
{
    return g_process && WaitForSingleObject(g_process, 0) == WAIT_TIMEOUT;
}

void Stop(const std::function<void()>& pump, unsigned waitMs)
{
    try {
        StopImpl(pump, waitMs);
    } catch (...) {
        VRCR_LOG("overlay: stop: exception");
        CloseHandles();
    }
}

} // namespace vrcr::overlay_launcher
