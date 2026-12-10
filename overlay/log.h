#pragma once

// Overlay log: timestamped lines in overlay.log (thread-safe), also sent to
// OutputDebugString. Lines logged before Open() are buffered and written
// when the file is opened (the data folder is only known after VR_Init).

#include <filesystem>
#include <string>

namespace vrcr::overlay {

// Opens (appends to) `path`; a file over ~1 MB is first renamed to
// "<path>.1". Flushes the buffered lines.
void LogOpen(const std::filesystem::path& path);
void Log(const std::string& line);
// Also echo every line to stderr (offline mode, when a console is attached).
void LogToStderr(bool on);

} // namespace vrcr::overlay
