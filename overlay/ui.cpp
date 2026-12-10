#include "ui.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "config.h"
#include "snapshot.h"

namespace vrcr::overlay {

using nlohmann::json;

namespace {

// --- Look -------------------------------------------------------------------

constexpr float kW = static_cast<float>(kTextureWidth);
constexpr float kH = static_cast<float>(kTextureHeight);
constexpr float kMargin = 28;

constexpr float kFontSmall = 24;
constexpr float kFontBody = 28;
constexpr float kFontHeading = 34;
constexpr float kFontTitle = 40;
constexpr float kFontButton = 42;
constexpr float kFontBanner = 46;
constexpr float kFontBig = 96;

namespace col {
constexpr ImU32 Bg = IM_COL32(17, 20, 26, 255);
constexpr ImU32 Panel = IM_COL32(31, 36, 45, 255);
constexpr ImU32 PanelBorder = IM_COL32(58, 65, 79, 255);
constexpr ImU32 Text = IM_COL32(240, 242, 246, 255);
constexpr ImU32 Dim = IM_COL32(165, 173, 186, 255);
constexpr ImU32 Dark = IM_COL32(22, 18, 6, 255);
constexpr ImU32 Green = IM_COL32(67, 176, 71, 255);
constexpr ImU32 Amber = IM_COL32(255, 183, 0, 255);
constexpr ImU32 Red = IM_COL32(229, 57, 53, 255);
constexpr ImU32 Grey = IM_COL32(110, 118, 132, 255);
constexpr ImU32 ButtonBlue = IM_COL32(30, 118, 214, 255);
constexpr ImU32 ButtonRed = IM_COL32(205, 45, 45, 255);
constexpr ImU32 ButtonOrange = IM_COL32(222, 110, 20, 255);
constexpr ImU32 ButtonDisabled = IM_COL32(52, 58, 70, 255);
constexpr ImU32 TextDisabled = IM_COL32(120, 128, 142, 255);
constexpr ImU32 SegmentOff = IM_COL32(48, 55, 68, 255);
constexpr ImU32 SegmentOn = IM_COL32(30, 118, 214, 255);
// Banner backgrounds
constexpr ImU32 BannerReady = IM_COL32(30, 110, 40, 255);
constexpr ImU32 BannerNeutral = IM_COL32(58, 74, 86, 255);
constexpr ImU32 BannerArmed = IM_COL32(255, 183, 0, 255);
constexpr ImU32 BannerActive = IM_COL32(120, 36, 170, 255);
constexpr ImU32 BannerRecording = IM_COL32(190, 30, 30, 255);
constexpr ImU32 BannerError = IM_COL32(125, 28, 28, 255);
} // namespace col

ImU32 Lighten(ImU32 c, float f)
{
    ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
    v.x += (1 - v.x) * f;
    v.y += (1 - v.y) * f;
    v.z += (1 - v.z) * f;
    return ImGui::ColorConvertFloat4ToU32(v);
}

ImU32 Darken(ImU32 c, float f)
{
    ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
    v.x *= 1 - f;
    v.y *= 1 - f;
    v.z *= 1 - f;
    return ImGui::ColorConvertFloat4ToU32(v);
}

std::string Fmt(const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return buf;
}

ImDrawList* DL() { return ImGui::GetWindowDrawList(); }

ImVec2 Measure(ImFont* f, float size, const std::string& s, float wrap = 0)
{
    return f->CalcTextSizeA(size, FLT_MAX, wrap, s.c_str(), s.c_str() + s.size());
}

// Draws text; returns its height.
float Text(ImFont* f, float size, ImVec2 pos, ImU32 c, const std::string& s, float wrap = 0)
{
    DL()->AddText(f, size, pos, c, s.c_str(), s.c_str() + s.size(), wrap);
    return Measure(f, size, s, wrap).y;
}

// Shortens `s` with "..." so it fits `width`.
std::string Ellipsize(ImFont* f, float size, std::string s, float width)
{
    if (Measure(f, size, s).x <= width)
        return s;
    while (!s.empty() && Measure(f, size, s + "...").x > width) {
        s.pop_back();
        while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80)
            s.pop_back(); // don't cut a UTF-8 sequence
    }
    return s + "...";
}

enum class Mark { Ok, Bad, Warn, Off };

// A round status icon drawn with primitives (no icon font needed).
void DrawMark(ImVec2 c, float r, Mark m)
{
    ImDrawList* d = DL();
    const float t = std::max(2.5f, r * 0.26f);
    switch (m) {
    case Mark::Ok:
        d->AddCircleFilled(c, r, col::Green);
        d->AddPolyline(std::array<ImVec2, 3>{ImVec2(c.x - 0.48f * r, c.y + 0.02f * r),
                                             ImVec2(c.x - 0.12f * r, c.y + 0.38f * r),
                                             ImVec2(c.x + 0.5f * r, c.y - 0.36f * r)}
                           .data(),
                       3, IM_COL32_WHITE, t);
        break;
    case Mark::Bad:
        d->AddCircleFilled(c, r, col::Red);
        d->AddLine(ImVec2(c.x - 0.4f * r, c.y - 0.4f * r), ImVec2(c.x + 0.4f * r, c.y + 0.4f * r), IM_COL32_WHITE, t);
        d->AddLine(ImVec2(c.x - 0.4f * r, c.y + 0.4f * r), ImVec2(c.x + 0.4f * r, c.y - 0.4f * r), IM_COL32_WHITE, t);
        break;
    case Mark::Warn:
        d->AddCircleFilled(c, r, col::Amber);
        d->AddLine(ImVec2(c.x, c.y - 0.55f * r), ImVec2(c.x, c.y + 0.12f * r), col::Dark, t);
        d->AddCircleFilled(ImVec2(c.x, c.y + 0.45f * r), t * 0.65f, col::Dark);
        break;
    case Mark::Off:
        d->AddCircle(c, r - 1.5f, col::Grey, 0, 3.0f);
        d->AddLine(ImVec2(c.x - 0.45f * r, c.y), ImVec2(c.x + 0.45f * r, c.y), col::Grey, 3.0f);
        break;
    }
}

void Panel(ImVec2 pos, ImVec2 size)
{
    DL()->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), col::Panel, 14);
    DL()->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), col::PanelBorder, 14.0f, 2.0f);
}

// --- Data helpers -------------------------------------------------------------

std::string TrackerRoleLabel(const std::string& role)
{
    static const std::pair<const char*, const char*> kRoles[] = {
        {"TrackerRole_Waist", "Hip"},
        {"TrackerRole_Chest", "Chest"},
        {"TrackerRole_LeftFoot", "Left foot"},
        {"TrackerRole_RightFoot", "Right foot"},
        {"TrackerRole_LeftKnee", "Left knee"},
        {"TrackerRole_RightKnee", "Right knee"},
        {"TrackerRole_LeftElbow", "Left elbow"},
        {"TrackerRole_RightElbow", "Right elbow"},
        {"TrackerRole_LeftShoulder", "Left shoulder"},
        {"TrackerRole_RightShoulder", "Right shoulder"},
        {"TrackerRole_LeftWrist", "Left wrist"},
        {"TrackerRole_RightWrist", "Right wrist"},
        {"TrackerRole_LeftAnkle", "Left ankle"},
        {"TrackerRole_RightAnkle", "Right ankle"},
        {"TrackerRole_Camera", "Camera"},
        {"TrackerRole_Keyboard", "Keyboard"},
        {"TrackerRole_Handed", "Held in hand"},
    };
    for (const auto& [key, label] : kRoles) {
        if (role == key)
            return label;
    }
    return {};
}

// Readable device name: role, else SteamVR tracker role, else class.
std::string DeviceLabel(const ipc::DeviceSummary& d, const std::map<std::string, std::string>& trackerRoles)
{
    if (d.role == "hmd")
        return "Headset";
    if (d.role == "left_hand")
        return "Left controller";
    if (d.role == "right_hand")
        return "Right controller";
    if (auto it = trackerRoles.find(d.serial); it != trackerRoles.end()) {
        const std::string label = TrackerRoleLabel(it->second);
        if (!label.empty())
            return label;
    }
    switch (d.device_class) {
    case 1: return "Headset";
    case 2: return "Controller";
    case 3: return "Tracker";
    case 4: return "Base station";
    default: return "Device";
    }
}

int SortKey(const ipc::DeviceSummary& d)
{
    if (d.role == "hmd" || d.device_class == 1)
        return 0;
    if (d.role == "left_hand")
        return 1;
    if (d.role == "right_hand")
        return 2;
    if (d.device_class == 2)
        return 3;
    return 4;
}

// "2026-12-10T21:04:05Z" -> time_t (UTC); 0 if unparsable.
std::time_t ParseIsoUtc(const std::string& s)
{
    std::tm tm{};
    if (std::sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min,
                    &tm.tm_sec) != 6)
        return 0;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    const std::time_t t = _mkgmtime(&tm);
    return t == static_cast<std::time_t>(-1) ? 0 : t;
}

std::string RecordedText(const std::string& iso, std::time_t now)
{
    const std::time_t t = ParseIsoUtc(iso);
    if (t == 0)
        return iso.empty() ? "unknown time" : iso;
    std::tm local{};
    localtime_s(&local, &t);
    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &local);
    std::string out = buf;
    if (now > 0 && now >= t) {
        const long long sec = static_cast<long long>(now - t);
        if (sec < 120)
            out += " (just now)";
        else if (sec < 2 * 3600)
            out += Fmt(" (%lld min ago)", sec / 60);
        else if (sec < 2 * 86400)
            out += Fmt(" (%lld h ago)", sec / 3600);
        else
            out += Fmt(" (%lld days ago)", sec / 86400);
    }
    return out;
}

int CeilSeconds(double s) { return static_cast<int>(std::ceil(std::max(0.0, s) - 1e-6)); }

// ACTIVE ends by the triggers (else by the timer, also as the fallback when
// trigger detection is unavailable at activation).
bool ActiveUsesTriggers(const ipc::Status& s)
{
    return s.config.auto_end == AutoEnd::Triggers && s.triggers.available &&
           s.last_message.find("ending by timer") == std::string::npos;
}

bool ReadFile(const char* path, std::vector<char>& out)
{
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || !f)
        return false;
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
    const bool ok = n > 0 && std::fread(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    return ok;
}

} // namespace

ipc::Request ToRequest(const UiAction& action)
{
    ipc::Request r;
    switch (action.type) {
    case UiAction::Type::Arm: r.command = ipc::Command::Arm; break;
    case UiAction::Type::Cancel: r.command = ipc::Command::Cancel; break;
    case UiAction::Type::Record: r.command = ipc::Command::Record; break;
    case UiAction::Type::SetConfig:
        r.command = ipc::Command::SetConfig;
        r.config = action.config;
        break;
    }
    return r;
}

// --- Setup ----------------------------------------------------------------------

bool Ui::Setup(std::string* warning)
{
    ImGuiStyle& style = ImGui::GetStyle();
    ImGui::StyleColorsDark(&style);
    style.WindowPadding = ImVec2(0, 0);
    style.WindowBorderSize = 0;
    style.WindowRounding = 0;
    style.ScrollbarSize = 28;
    style.ScrollbarRounding = 8;
    style.Colors[ImGuiCol_WindowBg] = ImGui::ColorConvertU32ToFloat4(col::Bg);
    style.Colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    style.FontSizeBase = kFontBody;

    ImGuiIO& io = ImGui::GetIO();
    char windir[MAX_PATH] = {};
    if (GetWindowsDirectoryA(windir, MAX_PATH) == 0)
        std::snprintf(windir, sizeof(windir), "C:\\Windows");
    const std::string fonts = std::string(windir) + "\\Fonts\\";

    // The atlas needs the TTF data for its whole lifetime (dynamic glyphs):
    // hand it over (FontDataOwnedByAtlas, freed with IM_FREE).
    auto add = [&](const std::string& file) -> ImFont* {
        std::vector<char> data;
        if (!ReadFile((fonts + file).c_str(), data))
            return nullptr;
        void* mem = IM_ALLOC(data.size());
        std::memcpy(mem, data.data(), data.size());
        ImFontConfig cfg;
        cfg.FontDataOwnedByAtlas = true;
        std::snprintf(cfg.Name, sizeof(cfg.Name), "%s", file.c_str());
        return io.Fonts->AddFontFromMemoryTTF(mem, static_cast<int>(data.size()), kFontBody, &cfg);
    };
    regular_ = add("segoeui.ttf");
    bold_ = add("segoeuib.ttf");
    bool ok = regular_ && bold_;
    if (!regular_)
        regular_ = io.Fonts->AddFontDefault();
    if (!bold_)
        bold_ = regular_;
    io.FontDefault = regular_;
    if (!ok && warning)
        *warning = "Segoe UI fonts not found in " + fonts + "; using the ImGui default font";
    return ok;
}

// --- Widgets -----------------------------------------------------------------------

bool Ui::Button(const char* id, const char* label, ImVec2 pos, ImVec2 size, ImU32 color, bool enabled, float fontSize,
                const char* sublabel)
{
    ImGui::SetCursorScreenPos(pos);
    ImGui::BeginDisabled(!enabled);
    const bool clicked = ImGui::InvisibleButton(id, size);
    const bool hovered = enabled && ImGui::IsItemHovered();
    const bool held = enabled && ImGui::IsItemActive();
    ImGui::EndDisabled();
    layout_[id] = {pos, ImVec2(pos.x + size.x, pos.y + size.y), enabled};

    ImU32 fill = enabled ? color : col::ButtonDisabled;
    if (held)
        fill = Darken(fill, 0.2f);
    else if (hovered)
        fill = Lighten(fill, 0.15f);
    const ImVec2 max(pos.x + size.x, pos.y + size.y);
    DL()->AddRectFilled(pos, max, fill, 16);
    if (hovered)
        DL()->AddRect(pos, max, IM_COL32_WHITE, 16.0f, 4.0f);
    const ImU32 textCol = enabled ? (color == col::BannerArmed ? col::Dark : col::Text) : col::TextDisabled;

    const ImVec2 ls = Measure(bold_, fontSize, label);
    float sublabelH = 0;
    if (sublabel && *sublabel)
        sublabelH = Measure(regular_, kFontSmall, sublabel, size.x - 24).y + 4;
    const float top = pos.y + (size.y - ls.y - sublabelH) * 0.5f;
    Text(bold_, fontSize, ImVec2(pos.x + (size.x - ls.x) * 0.5f, top), textCol, label);
    if (sublabelH > 0) {
        const std::string sub = sublabel;
        const ImVec2 ss = Measure(regular_, kFontSmall, sub);
        const float x = ss.x <= size.x - 24 ? pos.x + (size.x - ss.x) * 0.5f : pos.x + 12;
        Text(regular_, kFontSmall, ImVec2(x, top + ls.y + 4), textCol, sub,
             size.x - 24);
    }
    return clicked && enabled;
}

bool Ui::Segment(const char* id, const char* label, ImVec2 pos, ImVec2 size, bool selected, bool enabled)
{
    return Button(id, label, pos, size, selected ? col::SegmentOn : col::SegmentOff, enabled, kFontBody) && !selected;
}

bool Ui::FindWidget(const std::string& id, float& x, float& y) const
{
    auto it = layout_.find(id);
    if (it == layout_.end())
        return false;
    x = (it->second.min.x + it->second.max.x) * 0.5f;
    y = (it->second.min.y + it->second.max.y) * 0.5f;
    return true;
}

json Ui::LayoutJson() const
{
    json j = json::object();
    for (const auto& [id, w] : layout_) {
        j[id] = {{"x", w.min.x},
                 {"y", w.min.y},
                 {"w", w.max.x - w.min.x},
                 {"h", w.max.y - w.min.y},
                 {"enabled", w.enabled}};
    }
    return j;
}

// --- Page ----------------------------------------------------------------------------

void Ui::Draw(const UiInput& in, std::vector<UiAction>& actions)
{
    layout_.clear();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(kW, kH));
    ImGui::Begin("##page", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PushFont(regular_, kFontBody);

    const ipc::Status* st = in.driver_connected && in.status ? &*in.status : nullptr;
    if (st && st->state != DriverState::Idle)
        recordConfirmUntil_ = -1;

    DrawHeader(in, st);
    DrawBanner(in, st, 84, 156);
    DrawMainButtons(st, 258, 116, actions);
    DrawNotice(in, st, 384, 44);

    const float top = 440;
    const float bottom = kH - kMargin;
    const float leftW = 880;
    DrawDevices(in, st, ImVec2(kMargin, top), ImVec2(leftW, bottom - top));
    const float rx = kMargin + leftW + 20;
    const float rw = kW - kMargin - rx;
    const float settingsH = 372;
    const float gap = 16;
    DrawHealth(st, ImVec2(rx, top), ImVec2(rw, bottom - top - settingsH - gap));
    DrawSettings(st, ImVec2(rx, bottom - settingsH), ImVec2(rw, settingsH), actions);

    ImGui::PopFont();
    ImGui::End();
}

void Ui::DrawHeader(const UiInput& in, const ipc::Status* st)
{
    Text(bold_, kFontTitle, ImVec2(kMargin, 18), col::Text, "T-Pose Calibrator");
    const float titleW = Measure(bold_, kFontTitle, "T-Pose Calibrator").x;
    Text(regular_, kFontSmall, ImVec2(kMargin + titleW + 18, 32), col::Dim, "fake T-pose for VRChat full-body calibration");

    std::string conn;
    Mark mark;
    if (st) {
        conn = "Driver connected";
        mark = Mark::Ok;
    } else {
        conn = in.driver_connected ? "Driver: waiting for status" : "Driver not connected";
        mark = Mark::Bad;
    }
    const ImVec2 cs = Measure(bold_, kFontBody, conn);
    float x = kW - kMargin - cs.x;
    if (st) {
        const std::string version = (st->driver_version.empty() ? std::string("?") : st->driver_version) +
                                    (st->debug_commands ? " debug" : "");
        const ImVec2 vs = Measure(regular_, kFontSmall, version);
        Text(regular_, kFontSmall, ImVec2(kW - kMargin - vs.x, 26 + cs.y - vs.y + 2), col::Dim, version);
        x -= vs.x + 14;
    }
    Text(bold_, kFontBody, ImVec2(x, 26), st ? col::Text : Lighten(col::Red, 0.3f), conn);
    DrawMark(ImVec2(x - 26, 26 + cs.y * 0.5f), 15, mark);
}

void Ui::DrawBanner(const UiInput& /*in*/, const ipc::Status* st, float y, float h)
{
    ImU32 bg = col::BannerNeutral;
    ImU32 fg = col::Text;
    std::string title, detail, big, bigLabel;

    if (!st) {
        bg = col::BannerError;
        title = "Driver not connected";
        detail = "The vrchatrecal SteamVR driver is not answering. Check that it is installed and "
                 "enabled in SteamVR (Settings > Startup / Shutdown > Manage Add-ons), then restart SteamVR.";
    } else {
        const Config& c = st->config;
        switch (st->state) {
        case DriverState::Idle:
            if (!st->hooks.pose_hook) {
                bg = col::BannerError;
                title = "Pose hook unavailable";
                detail = "The driver couldn't hook SteamVR's pose updates, so the fake T-pose can't work. " +
                         (st->hooks.error.empty() ? std::string() : "(" + st->hooks.error + ") ") +
                         "See driver.log; a SteamVR update may have changed the interface.";
            } else if (!st->snapshot.exists) {
                bg = col::BannerNeutral;
                title = st->snapshot.load_error.empty() ? "No T-pose recorded yet" : "Saved T-pose can't be read";
                detail = (st->snapshot.load_error.empty() ? std::string() : st->snapshot.load_error + ". ") +
                         "Stand up, hold a T-pose (arms straight out to the sides, look straight ahead) and "
                         "press Record T-pose. You only need to do this once.";
            } else {
                bg = col::BannerReady;
                title = "Ready";
                detail = "In VRChat press Calibrate. Then press Fake T-pose here and close the dashboard with the "
                         "System button. ";
                if (c.auto_end == AutoEnd::Triggers && st->triggers.available)
                    detail += "Pull both triggers to confirm.";
                else
                    detail += Fmt("It ends by itself after %d s.", CeilSeconds(c.timer_seconds));
            }
            break;
        case DriverState::Armed:
            bg = col::BannerArmed;
            fg = col::Dark;
            title = "ARMED: now close the dashboard";
            detail = "Press the System button on your controller (don't use the pointer). The fake T-pose "
                     "starts as soon as the dashboard closes.";
            big = Fmt("%d s", CeilSeconds(st->remaining_seconds));
            bigLabel = "arm expires in";
            break;
        case DriverState::Active:
            bg = col::BannerActive;
            title = "FAKE T-POSE ACTIVE";
            if (ActiveUsesTriggers(*st)) {
                detail = "Pull BOTH triggers to confirm the calibration (release them first if held). "
                         "The laser pointer can't be used while the T-pose is faked.";
                bigLabel = "safety stop in";
            } else {
                detail = "Ends by itself when the timer runs out. Confirm the calibration in VRChat before that. "
                         "The laser pointer can't be used while the T-pose is faked.";
                bigLabel = "ends in";
            }
            big = Fmt("%d s", CeilSeconds(st->remaining_seconds));
            break;
        case DriverState::Recording:
            bg = col::BannerRecording;
            if (st->countdown_seconds > 0) {
                title = "Get into your T-pose";
                detail = "Arms straight out to the sides, look straight ahead and hold still. "
                         "Recording starts when the countdown ends.";
                big = Fmt("%d", CeilSeconds(st->countdown_seconds));
                bigLabel = "recording in";
            } else {
                title = "Recording: hold still";
                detail = "Keep your T-pose for a moment.";
                big = "REC";
            }
            break;
        }
    }

    const ImVec2 p0(kMargin, y), p1(kW - kMargin, y + h);
    DL()->AddRectFilled(p0, p1, bg, 18);
    const float bigW = big.empty() ? 0.0f : 300.0f;
    const float textW = (p1.x - p0.x) - 64 - bigW;
    float ty = y + 24;
    ty += Text(bold_, kFontBanner, ImVec2(p0.x + 32, ty), fg, title, textW) + 10;
    Text(regular_, kFontBody, ImVec2(p0.x + 32, ty), fg, detail, textW);

    if (!big.empty()) {
        const float cx = p1.x - 32 - bigW * 0.5f;
        const ImVec2 ls = Measure(regular_, kFontSmall, bigLabel);
        const ImVec2 bs = Measure(bold_, kFontBig, big);
        const float total = ls.y + bs.y;
        const float by = y + (h - total) * 0.5f;
        Text(regular_, kFontSmall, ImVec2(cx - ls.x * 0.5f, by), fg, bigLabel);
        Text(bold_, kFontBig, ImVec2(cx - bs.x * 0.5f, by + ls.y), fg, big);
    }
}

void Ui::DrawMainButtons(const ipc::Status* st, float y, float h, std::vector<UiAction>& actions)
{
    const float gap = 20;
    const float w = (kW - 2 * kMargin - 2 * gap) / 3;
    const bool idle = st && st->state == DriverState::Idle;
    const bool hook = st && st->hooks.pose_hook;
    const double now = ImGui::GetTime();

    // Fake T-pose (arm)
    const bool canArm = idle && hook && st->snapshot.exists;
    const char* armSub = "then close the dashboard";
    if (st && !st->hooks.pose_hook)
        armSub = "pose hook unavailable";
    else if (st && !st->snapshot.exists)
        armSub = "record a T-pose first";
    else if (st && st->state == DriverState::Armed)
        armSub = "armed: close the dashboard";
    else if (st && st->state == DriverState::Active)
        armSub = "active now";
    if (Button("arm", "Fake T-pose", ImVec2(kMargin, y), ImVec2(w, h), col::ButtonBlue, canArm, kFontButton, armSub))
        actions.push_back({UiAction::Type::Arm, {}});

    // Cancel
    const bool canCancel = st && st->state != DriverState::Idle;
    if (Button("cancel", "Cancel", ImVec2(kMargin + w + gap, y), ImVec2(w, h), col::ButtonRed, canCancel, kFontButton,
               "back to real tracking"))
        actions.push_back({UiAction::Type::Cancel, {}});

    // Record T-pose (needs a second click to overwrite an existing snapshot)
    const bool canRecord = idle && hook;
    const bool confirming = canRecord && now < recordConfirmUntil_;
    std::string recSub;
    if (confirming)
        recSub = "click again to overwrite the saved pose";
    else if (st && !st->floor_warning.empty())
        recSub = "play space is offset: reset it first";
    else if (st)
        recSub = Fmt("%d s countdown, then hold still", CeilSeconds(st->config.record_countdown_seconds));
    if (Button("record", confirming ? "Overwrite?" : "Record T-pose", ImVec2(kMargin + 2 * (w + gap), y), ImVec2(w, h),
               confirming ? col::BannerArmed : col::ButtonOrange, canRecord, kFontButton, recSub.c_str())) {
        if (confirming || !st->snapshot.exists) {
            actions.push_back({UiAction::Type::Record, {}});
            recordConfirmUntil_ = -1;
        } else {
            recordConfirmUntil_ = now + 5.0;
        }
    }
}

void Ui::DrawNotice(const UiInput& in, const ipc::Status* st, float y, float h)
{
    std::string text;
    Mark mark = Mark::Off;
    ImU32 c = col::Dim;
    if (!in.notice.empty()) {
        text = in.notice;
        mark = Mark::Warn;
        c = col::Amber;
    } else if (!st && !in.link_error.empty()) {
        text = "Connection: " + in.link_error;
        mark = Mark::Bad;
        c = Lighten(col::Red, 0.3f);
    } else if (st && !st->last_message.empty()) {
        text = "Last event: " + st->last_message;
    }
    if (text.empty())
        return;
    const float x = kMargin + 4;
    if (mark != Mark::Off)
        DrawMark(ImVec2(x + 14, y + h * 0.5f), 14, mark);
    const float tx = mark != Mark::Off ? x + 40 : x;
    const std::string shown = Ellipsize(regular_, kFontBody, text, kW - kMargin - tx);
    Text(regular_, kFontBody, ImVec2(tx, y + (h - Measure(regular_, kFontBody, shown).y) * 0.5f), c, shown);
}

void Ui::DrawDevices(const UiInput& in, const ipc::Status* st, ImVec2 pos, ImVec2 size)
{
    Panel(pos, size);
    const float pad = 24;
    float y = pos.y + 18;
    y += Text(bold_, kFontHeading, ImVec2(pos.x + pad, y), col::Text, "Recorded T-pose") + 6;

    if (!st) {
        Text(regular_, kFontBody, ImVec2(pos.x + pad, y), col::Dim, "No information without the driver.");
        return;
    }
    const auto& snap = st->snapshot;
    std::string info;
    if (snap.exists) {
        info = "Recorded " + RecordedText(snap.recorded_at, in.now) + Fmt(", head height %.2f m", snap.headset_height);
        if (snap.heading_source != "forward" && !snap.heading_source.empty())
            info += ", heading from " + snap.heading_source;
    } else {
        info = snap.load_error.empty() ? "Nothing recorded yet." : "Snapshot unreadable: " + snap.load_error;
    }
    y += Text(regular_, kFontBody, ImVec2(pos.x + pad, y), snap.exists ? col::Text : col::Amber, info,
              size.x - 2 * pad) +
         12;

    struct Row {
        std::string label, serial, state;
        Mark mark;
        ImU32 stateCol;
        int key;
    };
    std::vector<Row> rows;
    int faked = 0, notCovered = 0, tracking = 0;
    for (const auto& d : snap.devices) {
        Row r{DeviceLabel(d, in.tracker_roles), d.serial, {}, Mark::Ok, col::Text, SortKey(d)};
        if (d.connected) {
            r.state = "connected";
            ++faked;
        } else {
            r.state = "not connected";
            r.mark = Mark::Off;
            r.stateCol = col::Dim;
        }
        rows.push_back(r);
    }
    for (const auto& d : st->devices) {
        if (d.in_snapshot || d.device_class == 4 /* base station */ || d.device_class == 0)
            continue;
        Row r{DeviceLabel(d, in.tracker_roles), d.serial, "not in snapshot", Mark::Warn, col::Amber, 10 + SortKey(d)};
        if (!snap.exists) {
            // Nothing recorded yet: these are what a recording would capture.
            r.state = d.connected ? "tracking" : "not tracking";
            r.mark = d.connected ? Mark::Ok : Mark::Off;
            r.stateCol = d.connected ? col::Text : col::Dim;
            r.key = SortKey(d);
            tracking += d.connected ? 1 : 0;
        } else if (!d.connected) {
            r.state = "not in snapshot, not tracking";
            r.mark = Mark::Off;
            r.stateCol = col::Dim;
        } else {
            ++notCovered;
        }
        rows.push_back(r);
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        if (a.key != b.key)
            return a.key < b.key;
        return a.label < b.label;
    });

    if (rows.empty()) {
        Text(regular_, kFontBody, ImVec2(pos.x + pad, y), col::Dim, "No devices.");
        return;
    }

    // Summary line
    std::string summary;
    if (snap.exists)
        summary = Fmt("%d of %d recorded devices connected", faked, static_cast<int>(snap.devices.size()));
    else
        summary = Fmt("%d device%s tracking now; Record T-pose captures all of them", tracking, tracking == 1 ? "" : "s");
    if (notCovered > 0)
        summary += Fmt("%s%d connected device%s not in the snapshot (real pose, not faked)",
                       summary.empty() ? "" : "; ", notCovered, notCovered == 1 ? "" : "s");
    if (!summary.empty())
        y += Text(regular_, kFontSmall, ImVec2(pos.x + pad, y), notCovered > 0 ? col::Amber : col::Dim, summary,
                  size.x - 2 * pad) +
             10;

    // Rows (scrollable child if they don't fit)
    const float rowH = 36;
    const ImVec2 childPos(pos.x + pad, y);
    const ImVec2 childSize(size.x - 2 * pad, pos.y + size.y - 16 - y);
    ImGui::SetCursorScreenPos(childPos);
    ImGui::BeginChild("##devices", childSize, ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    const float w = ImGui::GetContentRegionAvail().x;
    const float colSerial = 270, colState = w * 0.62f;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const Row& r = rows[i];
        const ImVec2 p = ImGui::GetCursorScreenPos();
        if (i % 2 == 0)
            DL()->AddRectFilled(p, ImVec2(p.x + w, p.y + rowH), IM_COL32(255, 255, 255, 8), 6);
        DrawMark(ImVec2(p.x + 18, p.y + rowH * 0.5f), 13, r.mark);
        const float ty = p.y + (rowH - kFontBody) * 0.5f - 2;
        Text(bold_, kFontBody, ImVec2(p.x + 42, ty), col::Text, Ellipsize(bold_, kFontBody, r.label, colSerial - 50));
        Text(regular_, kFontSmall, ImVec2(p.x + colSerial, ty + 3), col::Dim,
             Ellipsize(regular_, kFontSmall, r.serial, colState - colSerial - 16));
        Text(regular_, kFontBody, ImVec2(p.x + colState, ty), r.stateCol,
             Ellipsize(regular_, kFontBody, r.state, w - colState - 8));
        ImGui::Dummy(ImVec2(w, rowH));
    }
    ImGui::EndChild();
}

void Ui::DrawHealth(const ipc::Status* st, ImVec2 pos, ImVec2 size)
{
    Panel(pos, size);
    const float pad = 24;
    float y = pos.y + 18;
    y += Text(bold_, kFontHeading, ImVec2(pos.x + pad, y), col::Text, "Status") + 8;
    if (!st) {
        Text(regular_, kFontBody, ImVec2(pos.x + pad, y), col::Dim, "Waiting for the driver...", size.x - 2 * pad);
        return;
    }
    const float labelW = 140;
    const float valueX = pos.x + pad + labelW;
    const float valueW = pos.x + size.x - pad - valueX - 36;
    const float bottom = pos.y + size.y - 12;
    auto row = [&](const char* label, Mark m, const std::string& value, ImU32 c) {
        Text(regular_, kFontBody, ImVec2(pos.x + pad, y), col::Dim, label);
        DrawMark(ImVec2(valueX + 14, y + kFontBody * 0.5f + 3), 13, m);
        Text(regular_, kFontBody, ImVec2(valueX + 36, y), c, Ellipsize(regular_, kFontBody, value, valueW));
        y += kFontBody + 10;
    };
    // Explanation under a row, small, clipped to the lines that fit.
    auto detail = [&](const std::string& text, ImU32 c, int maxLines) {
        if (text.empty())
            return;
        const float lineH = Measure(regular_, kFontSmall, "Ag").y;
        const int lines = std::min(maxLines, static_cast<int>((bottom - y) / lineH));
        if (lines <= 0)
            return;
        const float w = valueW + 36;
        auto fits = [&](const std::string& s) { return Measure(regular_, kFontSmall, s, w).y <= lines * lineH + 1; };
        std::string s = text;
        if (!fits(s)) {
            while (!s.empty() && !fits(s + "...")) {
                s.pop_back();
                while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80)
                    s.pop_back();
            }
            s += "...";
        }
        y += Text(regular_, kFontSmall, ImVec2(valueX, y - 4), c, s, valueW + 36) + 6;
    };

    if (st->hooks.pose_hook && !st->hooks.warning.empty()) {
        row("Pose hook", Mark::Warn, "working, but see below", col::Amber);
        detail(st->hooks.warning, col::Amber, 3);
    } else if (st->hooks.pose_hook) {
        row("Pose hook", Mark::Ok, "working", col::Text);
    } else {
        row("Pose hook", Mark::Bad, "unavailable", Lighten(col::Red, 0.3f));
        detail(st->hooks.error, Lighten(col::Red, 0.3f), 1);
    }

    if (st->floor_known && !st->floor_warning.empty()) {
        row("Floor", Mark::Warn, "play space offset (space drag?)", col::Amber);
        detail(st->floor_warning, col::Amber, 2);
    } else if (st->floor_known)
        row("Floor", Mark::Ok, "known", col::Text);
    else
        row("Floor", Mark::Warn, "not received yet", col::Amber);

    const auto& t = st->triggers;
    auto v = [](const std::optional<double>& x) { return x ? Fmt("%.2f", *x) : std::string("-"); };
    if (t.available) {
        row("Triggers", Mark::Ok, "detected (L " + v(t.left) + ", R " + v(t.right) + ")", col::Text);
    } else {
        row("Triggers", Mark::Warn, "not detected: timer is used", col::Amber);
        detail(t.reason, col::Amber, 4);
    }
}

void Ui::DrawSettings(const ipc::Status* st, ImVec2 pos, ImVec2 size, std::vector<UiAction>& actions)
{
    Panel(pos, size);
    const float pad = 24;
    float y = pos.y + 18;
    y += Text(bold_, kFontHeading, ImVec2(pos.x + pad, y), col::Text, "Settings") + 10;
    const bool en = st != nullptr;
    const Config c = st ? st->config : Config{};
    const float labelW = 170;
    const float x0 = pos.x + pad + labelW;
    const float right = pos.x + size.x - pad;
    const float rowH = 58, ctlH = 48, gap = 12;

    auto label = [&](const char* text) {
        Text(regular_, kFontBody, ImVec2(pos.x + pad, y + (ctlH - kFontBody) * 0.5f - 2), col::Dim, text);
    };
    auto set = [&](json j) { actions.push_back({UiAction::Type::SetConfig, std::move(j)}); };
    // [-] value [+]; a button whose new value equals the current one is disabled.
    auto stepper = [&](const char* idMinus, const char* idPlus, const std::string& value, float x, float w,
                       bool enabled, const char* key, double cur, double down, double up) {
        const float bw = 64;
        if (Button(idMinus, "\xE2\x88\x92", ImVec2(x, y), ImVec2(bw, ctlH), col::SegmentOff, enabled && down != cur, kFontButton))
            set({{key, down}});
        const ImVec2 vs = Measure(bold_, kFontBody, value);
        Text(bold_, kFontBody, ImVec2(x + bw + (w - 2 * bw - vs.x) * 0.5f, y + (ctlH - vs.y) * 0.5f),
             enabled ? col::Text : col::TextDisabled, value);
        if (Button(idPlus, "+", ImVec2(x + w - bw, y), ImVec2(bw, ctlH), col::SegmentOff, enabled && up != cur,
                   kFontButton))
            set({{key, up}});
    };
    // Steps on a grid (an off-grid value snaps to the next grid point).
    auto gridDown = [](double v, double step, double lo) { return std::max(lo, std::ceil(v / step - 1e-9) * step - step); };
    auto gridUp = [](double v, double step, double hi) { return std::min(hi, std::floor(v / step + 1e-9) * step + step); };
    auto wrapDeg = [](double v) { return v > 180 ? v - 360 : (v <= -180 ? v + 360 : v); };

    // Ends by: triggers | timer
    label("Ends by");
    const float segW = (right - x0 - gap) / 2;
    if (Segment("auto_end_triggers", "Both triggers", ImVec2(x0, y), ImVec2(segW, ctlH), c.auto_end == AutoEnd::Triggers,
                en))
        set({{"auto_end", "triggers"}});
    if (Segment("auto_end_timer", "Timer", ImVec2(x0 + segW + gap, y), ImVec2(segW, ctlH), c.auto_end == AutoEnd::Timer,
                en))
        set({{"auto_end", "timer"}});
    y += rowH;

    // Timer length (also the fallback when triggers aren't detected)
    label("Timer");
    const double t = c.timer_seconds;
    stepper("timer_minus", "timer_plus", Fmt("%g s", t), x0, right - x0, en, "timer_seconds", t, gridDown(t, 5, 5),
            gridUp(t, 5, 120));
    y += rowH;

    // Heading: auto | fixed
    label("Heading");
    if (Segment("heading_auto", "Auto", ImVec2(x0, y), ImVec2(segW, ctlH), c.heading_mode == HeadingMode::Auto, en))
        set({{"heading_mode", "auto"}});
    if (Segment("heading_fixed", "Fixed angle", ImVec2(x0 + segW + gap, y), ImVec2(segW, ctlH),
                c.heading_mode == HeadingMode::Fixed, en))
        set({{"heading_mode", "fixed"}});
    y += rowH;

    // Fixed heading angle (only used in fixed mode)
    label("Angle");
    const double a = c.fixed_heading_deg;
    stepper("angle_minus", "angle_plus", Fmt("%g\xC2\xB0", a), x0, right - x0, en && c.heading_mode == HeadingMode::Fixed,
            "fixed_heading_deg", a, wrapDeg(gridDown(a, 15, -1e9)), wrapDeg(gridUp(a, 15, 1e9)));
    y += rowH;

    // Record countdown
    label("Countdown");
    const double cd = c.record_countdown_seconds;
    stepper("countdown_minus", "countdown_plus", Fmt("%g s", cd), x0, right - x0, en, "record_countdown_seconds", cd,
            gridDown(cd, 1, 0), gridUp(cd, 1, 10));
}

} // namespace vrcr::overlay
