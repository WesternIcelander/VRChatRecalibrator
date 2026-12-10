// Driver logging: every message goes to SteamVR's driver log (vrserver.txt,
// via IVRDriverLog) and to <data dir>\driver.log with a local timestamp
// (data dir: %APPDATA%\VRChatRecalibrator, or the driver_vrchatrecal.data_dir
// setting, see SetDataDirectory). The file is rotated to driver.log.1 at ~1 MB.
// All functions are thread-safe and never throw.
#pragma once

#include <string>

namespace vrcr::log {

// Opens the log file. Call after VR_INIT_SERVER_DRIVER_CONTEXT so messages
// also reach VRDriverLog(). Safe to call more than once.
void Init();

// Flushes and closes the log file. Later messages only go to VRDriverLog().
void Shutdown();

// printf-style message. A trailing newline is added.
void Write(const char* fmt, ...)
#if defined(__clang__) || defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

// Folder for driver.log (and, by the driver, config/snapshot). Overrides the
// default %APPDATA%\VRChatRecalibrator; empty = back to the default. Call
// before Init (or call Shutdown + Init again to move the file).
void SetDataDirectory(const std::wstring& dir);

// The data folder (created if missing). Empty on failure.
std::wstring DataDirectory();

// %APPDATA%\VRChatRecalibrator, not created. Empty on failure.
std::wstring DefaultDataDirectory();

// Full path of driver.log. Empty on failure.
std::wstring LogFilePath();

} // namespace vrcr::log

#define VRCR_LOG(...) ::vrcr::log::Write(__VA_ARGS__)
