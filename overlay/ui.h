#pragma once

// The dashboard page (Dear ImGui), drawn into the overlay texture.
//
// Pure UI: takes what the overlay knows (driver connection, last status,
// notices, tracker roles from SteamVR settings) and returns the user's
// actions; the caller sends them to the driver. Used by the VR overlay and
// by the offline renderer (--render-png).
//
// Widget ids (for --test-click <id> and --layout-json): see Ui::LayoutJson().
//   arm, cancel, record                      the three main buttons
//   auto_end_triggers, auto_end_timer        settings: how ACTIVE ends
//   timer_minus, timer_plus                  timer length (5 s steps)
//   heading_auto, heading_fixed              heading mode
//   angle_minus, angle_plus                  fixed heading (15 deg steps)
//   countdown_minus, countdown_plus          record countdown (1 s steps)
// "record" needs two clicks within 5 s when a snapshot already exists
// (overwrite confirmation).

#include <ctime>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "ipc_protocol.h"

namespace vrcr::overlay {

// Overlay texture size = mouse scale (pixels).
inline constexpr int kTextureWidth = 1600;
inline constexpr int kTextureHeight = 1100;

struct UiInput {
    bool driver_connected = false;
    std::string link_error;            // why the driver isn't reachable
    std::optional<ipc::Status> status; // latest status (ignored when not connected)
    std::string notice;                // e.g. "arm refused: no snapshot"; shown under the buttons
    // serial -> SteamVR tracker role ("TrackerRole_Waist", ...), from the
    // "trackers" section of the SteamVR settings.
    std::map<std::string, std::string> tracker_roles;
    std::time_t now = 0; // for "recorded 2 h ago"; 0 = don't show the age
};

struct UiAction {
    enum class Type { Arm, Cancel, Record, SetConfig };
    Type type = Type::Arm;
    nlohmann::json config; // SetConfig: partial config
};

// The driver request for an action (arm / record also need a floor request
// before them; the caller adds it).
ipc::Request ToRequest(const UiAction& action);

class Ui {
public:
    // Style and fonts; call once after the ImGui context exists. Returns
    // false with *warning if the Windows fonts couldn't be loaded (falls back
    // to ImGui's default font).
    bool Setup(std::string* warning);

    // Draws the whole page (one window covering the texture).
    void Draw(const UiInput& in, std::vector<UiAction>& actions);

    // Centre of a widget drawn in the last frame (texture pixels).
    bool FindWidget(const std::string& id, float& x, float& y) const;
    // { "<id>": { "x", "y", "w", "h", "enabled" }, ... } of the last frame.
    nlohmann::json LayoutJson() const;

private:
    struct Widget {
        ImVec2 min, max;
        bool enabled = true;
    };

    bool Button(const char* id, const char* label, ImVec2 pos, ImVec2 size, ImU32 color, bool enabled,
                float fontSize, const char* sublabel = nullptr);
    bool Segment(const char* id, const char* label, ImVec2 pos, ImVec2 size, bool selected, bool enabled);

    void DrawHeader(const UiInput& in, const ipc::Status* st);
    void DrawBanner(const UiInput& in, const ipc::Status* st, float y, float h);
    void DrawMainButtons(const ipc::Status* st, float y, float h, std::vector<UiAction>& actions);
    void DrawNotice(const UiInput& in, const ipc::Status* st, float y, float h);
    void DrawDevices(const UiInput& in, const ipc::Status* st, ImVec2 pos, ImVec2 size);
    void DrawHealth(const ipc::Status* st, ImVec2 pos, ImVec2 size);
    void DrawSettings(const ipc::Status* st, ImVec2 pos, ImVec2 size, std::vector<UiAction>& actions);

    ImFont* regular_ = nullptr;
    ImFont* bold_ = nullptr;
    std::map<std::string, Widget> layout_;
    double recordConfirmUntil_ = -1; // ImGui time
};

} // namespace vrcr::overlay
