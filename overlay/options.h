#pragma once

// Command line of vrchatrecal_overlay.exe.
//
// Normal use (started by the driver): no arguments.
//
// VR mode options:
//   --log FILE            log file (default: <data folder>/overlay.log; the data
//                         folder is the driver's driver_vrchatrecal.data_dir
//                         setting, else %APPDATA%\VRChatRecalibrator)
//   --test-image          show the static test image (step 11.2) instead of the UI
//   --ignore-chaperone-events  tests (9.6): don't send the floor on chaperone events,
//                         so only the ~4 Hz change check does (space drag without an event)
//   --dump-png FILE       write the overlay texture to FILE after rendering
//                         (at most once per second)
//   --test-click X,Y|ID   debug builds only, repeatable: click at texture pixel
//                         X,Y (top-left origin) or on widget ID (ui.h), in order,
//                         once the first driver status has arrived and the page is
//                         visible in the dashboard (vrprobe show-dashboard)
//
// Offline mode (no SteamVR, no driver; renders one frame to a PNG):
//   --render-png FILE     enables offline mode
//   --fake-status FILE    JSON: either a status object (ipc_protocol.h) or
//                         { "connected": bool, "link_error": str, "notice": str,
//                           "now": "2026-12-10T22:00:00Z", "tracker_roles": {serial: role},
//                           "status": {...} }
//   --test-click X,Y|ID   (all builds) clicks before the PNG is written
//   --actions-out FILE    JSON lines of the requests the clicks produced
//   --layout-json FILE    widget rectangles of the rendered frame
//   --test-image          render the test image instead of the UI
//   --live-pipe NAME      instead of --fake-status: poll a real driver pipe (e.g.
//                         \\.\pipe\VRChatRecalibrator) for ~1 s, send the clicks' requests
//                         there, then render (no floor requests: no SteamVR)
//
// Exit codes: 0 ok, 1 usage, 2 SteamVR not available, 3 overlay/renderer error,
// 4 another instance is running (VR mode).

#include <filesystem>
#include <string>
#include <vector>

namespace vrcr::overlay {

struct Options {
    std::string log_path;
    bool test_image = false;
    bool ignore_chaperone_events = false;
    std::string dump_png;
    std::vector<std::string> test_clicks;

    std::string render_png; // offline mode if set
    std::string fake_status;
    std::string actions_out;
    std::string layout_json;
    std::string live_pipe;
};

// UTF-8 command-line text -> path.
inline std::filesystem::path Utf8Path(const std::string& s)
{
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

int RunOffline(const Options& opts);
int RunVr(const Options& opts);

} // namespace vrcr::overlay
