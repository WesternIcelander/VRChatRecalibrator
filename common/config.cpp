#include "config.h"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>

namespace fs = std::filesystem;
using nlohmann::json;

namespace vrcr {

// --- Storage helpers ---

fs::path AppDataDir()
{
    const wchar_t* appData = _wgetenv(L"APPDATA");
    if (!appData || !*appData)
        return {};
    return fs::path(appData) / L"VRChatRecalibrator";
}

fs::path DefaultConfigPath()
{
    const fs::path dir = AppDataDir();
    return dir.empty() ? fs::path{} : dir / L"config.json";
}

fs::path DefaultSnapshotPath()
{
    const fs::path dir = AppDataDir();
    return dir.empty() ? fs::path{} : dir / L"snapshot.json";
}

fs::path PreviousFilePath(const fs::path& path)
{
    fs::path name = path.stem();
    name += L".prev";
    name += path.extension();
    return path.parent_path() / name;
}

const char* LoadStatusName(LoadStatus s)
{
    switch (s) {
    case LoadStatus::Ok: return "ok";
    case LoadStatus::Missing: return "missing";
    case LoadStatus::Corrupt: return "corrupt";
    }
    return "corrupt";
}

std::string PathText(const fs::path& path)
{
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

bool ReadTextFile(const fs::path& path, std::string& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    if (in.bad())
        return false;
    out = std::move(ss).str();
    return true;
}

namespace {

void SetText(std::string* dst, const std::string& text)
{
    if (dst)
        *dst = text;
}

} // namespace

bool WriteTextFileAtomic(const fs::path& path, std::string_view content, std::string* error,
                         const fs::path* backup, std::string* warning)
{
    std::error_code ec;
    if (path.has_parent_path()) {
        fs::create_directories(path.parent_path(), ec);
        if (ec) {
            SetText(error, "cannot create folder " + PathText(path.parent_path()) + ": " + ec.message());
            return false;
        }
    }

    fs::path tmp = path;
    tmp += L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            SetText(error, "cannot open " + PathText(tmp) + " for writing");
            return false;
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) {
            out.close();
            fs::remove(tmp, ec);
            SetText(error, "cannot write " + PathText(tmp));
            return false;
        }
    }

    if (backup && fs::exists(path, ec)) {
        fs::copy_file(path, *backup, fs::copy_options::overwrite_existing, ec);
        if (ec)
            SetText(warning, "cannot back up to " + PathText(*backup) + ": " + ec.message());
    }

    // std::filesystem::rename replaces an existing target (MoveFileExW with
    // MOVEFILE_REPLACE_EXISTING on Windows), so `path` is never missing.
    fs::rename(tmp, path, ec);
    if (ec) {
        SetText(error, "cannot replace " + PathText(path) + ": " + ec.message());
        std::error_code ignored;
        fs::remove(tmp, ignored);
        return false;
    }
    return true;
}

// --- Config ---

const char* AutoEndName(AutoEnd v) { return v == AutoEnd::Timer ? "timer" : "triggers"; }
const char* HeadingModeName(HeadingMode v) { return v == HeadingMode::Fixed ? "fixed" : "auto"; }

json ConfigToJson(const Config& c)
{
    return json{
        {"auto_end", AutoEndName(c.auto_end)},
        {"timer_seconds", c.timer_seconds},
        {"hard_timeout_seconds", c.hard_timeout_seconds},
        {"arm_timeout_seconds", c.arm_timeout_seconds},
        {"heading_mode", HeadingModeName(c.heading_mode)},
        {"fixed_heading_deg", c.fixed_heading_deg},
        {"trigger_threshold", c.trigger_threshold},
        {"trigger_confirm_delay_ms", c.trigger_confirm_delay_ms},
        {"record_countdown_seconds", c.record_countdown_seconds},
        {"record_window_ms", c.record_window_ms},
    };
}

namespace {

// Reads a finite number; returns false if absent-or-invalid is to be
// reported (present but wrong), sets `present`.
bool GetNumber(const json& j, const char* key, double& out, bool& present)
{
    const auto it = j.find(key);
    present = it != j.end();
    if (!present)
        return true;
    if (!it->is_number())
        return false;
    const double v = it->get<double>();
    if (!std::isfinite(v))
        return false;
    out = v;
    return true;
}

struct Problems {
    std::string text;
    void Add(const char* key)
    {
        if (!text.empty())
            text += ", ";
        text += key;
    }
};

void ApplyRange(const json& j, const char* key, double& field, double lo, bool loInclusive, double hi,
                Problems& p)
{
    double v = 0;
    bool present = false;
    if (!GetNumber(j, key, v, present)) {
        p.Add(key);
        return;
    }
    if (!present)
        return;
    const bool aboveLo = loInclusive ? v >= lo : v > lo;
    if (!aboveLo || v > hi) {
        p.Add(key);
        return;
    }
    field = v;
}

void ApplyRangeInt(const json& j, const char* key, int& field, int lo, int hi, Problems& p)
{
    double v = 0;
    bool present = false;
    if (!GetNumber(j, key, v, present)) {
        p.Add(key);
        return;
    }
    if (!present)
        return;
    if (v < lo || v > hi || v != std::floor(v)) {
        p.Add(key);
        return;
    }
    field = static_cast<int>(v);
}

template <class E>
void ApplyEnum(const json& j, const char* key, E& field, const char* name0, E v0, const char* name1, E v1,
               Problems& p)
{
    const auto it = j.find(key);
    if (it == j.end())
        return;
    if (it->is_string()) {
        const std::string& s = it->get_ref<const std::string&>();
        if (s == name0) {
            field = v0;
            return;
        }
        if (s == name1) {
            field = v1;
            return;
        }
    }
    p.Add(key);
}

} // namespace

bool ApplyConfigJson(const json& j, Config& c, std::string* error)
{
    if (!j.is_object()) {
        SetText(error, "config is not a JSON object");
        return false;
    }
    Problems p;
    ApplyEnum(j, "auto_end", c.auto_end, "triggers", AutoEnd::Triggers, "timer", AutoEnd::Timer, p);
    ApplyRange(j, "timer_seconds", c.timer_seconds, 0, false, 600, p);
    ApplyRange(j, "hard_timeout_seconds", c.hard_timeout_seconds, 0, false, 600, p);
    ApplyRange(j, "arm_timeout_seconds", c.arm_timeout_seconds, 0, false, 3600, p);
    ApplyEnum(j, "heading_mode", c.heading_mode, "auto", HeadingMode::Auto, "fixed", HeadingMode::Fixed, p);
    {
        double v = 0;
        bool present = false;
        if (!GetNumber(j, "fixed_heading_deg", v, present)) {
            p.Add("fixed_heading_deg");
        } else if (present) {
            // Wrap to (-180, 180].
            double r = std::fmod(v + 180.0, 360.0);
            if (r <= 0)
                r += 360.0;
            c.fixed_heading_deg = r - 180.0;
        }
    }
    ApplyRange(j, "trigger_threshold", c.trigger_threshold, 0.2, false, 1.0, p);
    ApplyRangeInt(j, "trigger_confirm_delay_ms", c.trigger_confirm_delay_ms, 0, 5000, p);
    ApplyRange(j, "record_countdown_seconds", c.record_countdown_seconds, 0, true, 60, p);
    ApplyRangeInt(j, "record_window_ms", c.record_window_ms, 50, 5000, p);

    if (!p.text.empty()) {
        SetText(error, "invalid config values: " + p.text);
        return false;
    }
    return true;
}

LoadStatus LoadConfig(const fs::path& path, Config& out, std::string* error)
{
    out = Config{};
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        SetText(error, "");
        return LoadStatus::Missing;
    }
    std::string text;
    if (!ReadTextFile(path, text)) {
        SetText(error, "cannot read " + PathText(path));
        return LoadStatus::Corrupt;
    }
    const json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        SetText(error, "not a JSON object: " + PathText(path));
        return LoadStatus::Corrupt;
    }
    std::string problems;
    if (!ApplyConfigJson(j, out, &problems)) {
        SetText(error, problems);
        return LoadStatus::Ok;
    }
    SetText(error, "");
    return LoadStatus::Ok;
}

bool SaveConfig(const fs::path& path, const Config& c, std::string* error)
{
    const std::string text = ConfigToJson(c).dump(2) + "\n";
    return WriteTextFileAtomic(path, text, error);
}

} // namespace vrcr
