#pragma once

// User settings (config.json) plus the storage helpers shared with the
// snapshot: the %APPDATA% folder and atomic file writes.
//
// config.json keys (all optional; missing or invalid values use defaults):
//   auto_end                  "triggers" | "timer"        default "triggers"
//   timer_seconds             (0, 600]                     default 10
//   hard_timeout_seconds      (0, 600]                     default 30
//   arm_timeout_seconds       (0, 3600]                    default 120
//   heading_mode              "auto" | "fixed"             default "auto"
//   fixed_heading_deg         any finite, wrapped to (-180, 180]  default 0
//   trigger_threshold         (0.2, 1]                     default 0.5
//   trigger_confirm_delay_ms  [0, 5000]                    default 100 (after both triggers are let go)
//   record_countdown_seconds  [0, 60]                      default 3
//   record_window_ms          [50, 5000]                   default 500

#include <filesystem>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace vrcr {

// --- Storage helpers ---

// %APPDATA%\VRChatRecalibrator (not created). Empty if APPDATA is unset.
std::filesystem::path AppDataDir();
std::filesystem::path DefaultConfigPath();   // AppDataDir() / "config.json"
std::filesystem::path DefaultSnapshotPath(); // AppDataDir() / "snapshot.json"
// "<dir>/<stem>.prev<ext>", e.g. snapshot.json -> snapshot.prev.json.
std::filesystem::path PreviousFilePath(const std::filesystem::path& path);

enum class LoadStatus {
    Ok,
    Missing, // file doesn't exist
    Corrupt, // unreadable, not JSON, wrong shape or unsupported version
};
const char* LoadStatusName(LoadStatus s); // "ok" / "missing" / "corrupt"

// UTF-8 text of a path, for messages and logs (never throws on non-ASCII).
std::string PathText(const std::filesystem::path& path);

// Reads a whole file. Returns false if it doesn't exist or can't be read.
bool ReadTextFile(const std::filesystem::path& path, std::string& out);

// Writes `content` to "<path>.tmp", then renames it over `path` (atomic
// replace on the same volume), creating parent folders as needed. If
// `backup` is given and `path` exists, `path` is first copied to `backup`
// (failure to back up is not fatal: the write goes ahead and the problem is
// reported in *warning). Returns false and sets *error on failure; the old
// file is left untouched then.
bool WriteTextFileAtomic(const std::filesystem::path& path, std::string_view content,
                         std::string* error = nullptr,
                         const std::filesystem::path* backup = nullptr,
                         std::string* warning = nullptr);

// --- Config ---

enum class AutoEnd { Triggers, Timer };
enum class HeadingMode { Auto, Fixed };

const char* AutoEndName(AutoEnd v);         // "triggers" / "timer"
const char* HeadingModeName(HeadingMode v); // "auto" / "fixed"

struct Config {
    AutoEnd auto_end = AutoEnd::Triggers;
    double timer_seconds = 10;
    double hard_timeout_seconds = 30;
    double arm_timeout_seconds = 120;
    HeadingMode heading_mode = HeadingMode::Auto;
    double fixed_heading_deg = 0;
    double trigger_threshold = 0.5;
    int trigger_confirm_delay_ms = 100;
    double record_countdown_seconds = 3;
    int record_window_ms = 500;

    bool operator==(const Config&) const = default;
};

nlohmann::json ConfigToJson(const Config& c);

// Applies the valid keys of `j` on top of `base` (unknown keys ignored,
// invalid values keep the base value). Used for loading (base = defaults)
// and for partial updates (set_config). Returns false if `j` is not an
// object or any present key had an invalid value; *error then names them.
bool ApplyConfigJson(const nlohmann::json& j, Config& inOut, std::string* error = nullptr);

// Loads config; `out` is always valid afterwards (defaults where the file is
// missing, corrupt or has invalid values). A file with some invalid values
// still returns Ok, with *error describing them.
LoadStatus LoadConfig(const std::filesystem::path& path, Config& out, std::string* error = nullptr);
bool SaveConfig(const std::filesystem::path& path, const Config& c, std::string* error = nullptr);

} // namespace vrcr
