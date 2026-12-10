// ipc_cli: talks to the vrchatrecal driver over its pipe (development and
// tests; the overlay replaces it for users).
//
// Usage: ipc_cli [options] <command> [args]
//   status                 print the driver status
//   arm | cancel | record  state machine commands
//   activate               debug builds of the driver only: straight to ACTIVE
//   set_config <json>      partial config, e.g. set_config "{\"auto_end\":\"timer\"}"
//   dashboard open|close   pretend the overlay's dashboard opened / closed
//   floor                  only send the floor transform
//
// Before record / arm / activate (and for `floor`) the floor transform is
// read from SteamVR (VR_Init(VRApplication_Background), which never starts
// SteamVR; GetRawZeroPoseToStandingAbsoluteTrackingPose) and sent as a
// `floor` request first.
//
// Options:
//   --no-vr              don't touch SteamVR (no floor unless --floor)
//   --floor n1 ... n12   send this floor transform (row-major 3x4) instead
//   --json               print the response as JSON instead of text
//   --timeout MS         connect and response timeout (default 3000)
//   --pipe NAME          pipe name (default \\.\pipe\VRChatRecalibrator)
//
// Exit codes: 0 ok, 1 usage, 2 can't talk to the driver, 3 the driver refused
// the command, 4 no floor transform available (`floor` command).
#include <windows.h>

#include <openvr.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

#include "chaperone_vr.h"
#include "config.h"
#include "ipc_client.h"
#include "ipc_protocol.h"
#include "snapshot.h"
#include "version.h"

using namespace vrcr;
using namespace vrcr::ipc;
using nlohmann::json;

namespace {

constexpr int kExitOk = 0;
constexpr int kExitUsage = 1;
constexpr int kExitConnection = 2;
constexpr int kExitRefused = 3;
constexpr int kExitNoFloor = 4;

void Usage()
{
    std::fprintf(stderr,
        "ipc_cli %s - talks to the vrchatrecal driver\n"
        "usage: ipc_cli [options] <command> [args]\n"
        "commands:\n"
        "  status                 print the driver status\n"
        "  arm | cancel | record  state machine commands\n"
        "  activate               straight to ACTIVE (debug builds of the driver)\n"
        "  set_config <json>      partial config, e.g. set_config \"{\\\"auto_end\\\":\\\"timer\\\"}\"\n"
        "  dashboard open|close   dashboard visibility (as the overlay reports it)\n"
        "  floor                  only send the floor transform\n"
        "options:\n"
        "  --no-vr                don't read the floor from SteamVR\n"
        "  --floor n1 ... n12     floor transform (row-major 3x4) to send instead\n"
        "  --json                 print the response as JSON\n"
        "  --timeout MS           connect / response timeout (default 3000)\n"
        "  --pipe NAME            pipe name (default \\\\.\\pipe\\VRChatRecalibrator)\n"
        "exit codes: 0 ok, 1 usage, 2 driver unreachable, 3 refused, 4 no floor\n",
        Version());
}

bool ParseNumber(const char* s, double& out)
{
    char* end = nullptr;
    out = std::strtod(s, &end);
    return end != s && *end == '\0' && std::isfinite(out);
}

std::wstring Widen(const std::string& s)
{
    if (s.empty()) {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// Reads the raw-to-standing transform (and the play-space offset, 9.6) from
// the running SteamVR.
std::optional<std::array<double, 12>> ReadFloorFromVr(std::string& error, std::optional<double>* playSpaceOffset)
{
    vr::EVRInitError err = vr::VRInitError_None;
    vr::IVRSystem* sys = vr::VR_Init(&err, vr::VRApplication_Background);
    if (!sys) {
        error = std::string("VR_Init failed: ") + vr::VR_GetVRInitErrorAsEnglishDescription(err);
        return std::nullopt;
    }
    const std::array<double, 12> a = vrcr::chaperone::ReadRawToStanding();
    *playSpaceOffset = vrcr::chaperone::ReadPlaySpaceOffset(a);
    vr::VR_Shutdown();
    return a;
}

std::string Fixed(double v, int decimals = 2)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    return buf;
}

std::string Pad(std::string s, std::size_t width)
{
    if (s.size() < width) {
        s.append(width - s.size(), ' ');
    }
    return s;
}

std::string StateLine(const Status& s)
{
    std::string line = DriverStateName(s.state);
    if (s.state == DriverState::Recording && s.countdown_seconds > 0) {
        line += " (countdown " + Fixed(s.countdown_seconds, 1) + " s)";
    } else if (s.state != DriverState::Idle) {
        line += " (" + Fixed(s.remaining_seconds, 1) + " s left)";
    }
    return line;
}

void PrintDevices(const std::vector<DeviceSummary>& devices, bool snapshotList)
{
    std::size_t w = 6;
    for (const auto& d : devices) {
        w = std::max(w, d.serial.size());
    }
    for (const auto& d : devices) {
        std::string line = "  " + Pad(d.serial, w + 2) + Pad(DeviceClassName(d.device_class), 12) +
                           Pad(d.role.empty() ? "-" : d.role, 14) + Pad(d.model.empty() ? "-" : d.model, 22);
        if (snapshotList) {
            line += d.connected ? "connected" : "NOT CONNECTED";
        } else {
            line += d.in_snapshot ? "in snapshot" : "NOT IN SNAPSHOT";
        }
        std::printf("%s\n", line.c_str());
    }
}

void PrintStatus(const Status& s)
{
    std::printf("state:         %s\n", StateLine(s).c_str());
    if (!s.last_message.empty()) {
        std::printf("last message:  %s\n", s.last_message.c_str());
    }
    std::printf("driver:        %s (protocol %d, debug commands %s)\n",
        s.driver_version.empty() ? "?" : s.driver_version.c_str(), s.protocol_version,
        s.debug_commands ? "on" : "off");
    std::printf("dashboard:     %s\n", s.dashboard_open ? "open" : "closed");
    std::printf("floor:         %s\n", s.floor_known ? "known" : "unknown (no floor transform received)");
    if (s.play_space_offset)
        std::printf("play space:    %+.3f m vertical offset vs the saved chaperone\n", *s.play_space_offset);
    if (!s.floor_warning.empty())
        std::printf("WARNING:       %s\n", s.floor_warning.c_str());
    if (s.hooks.pose_hook) {
        std::printf("pose hook:     ok (%s)\n", s.hooks.interface_version.c_str());
    } else {
        std::printf("pose hook:     UNAVAILABLE%s%s\n", s.hooks.error.empty() ? "" : ": ", s.hooks.error.c_str());
    }
    std::string trig = s.triggers.available ? "available" : "UNAVAILABLE";
    if (!s.triggers.available && !s.triggers.reason.empty()) {
        trig += ": " + s.triggers.reason;
    }
    trig += " (left " + (s.triggers.left ? Fixed(*s.triggers.left) : std::string("-")) + ", right " +
            (s.triggers.right ? Fixed(*s.triggers.right) : std::string("-")) + ")";
    std::printf("triggers:      %s\n", trig.c_str());

    const Config& c = s.config;
    std::printf("config:        auto_end %s, timer %s s, hard timeout %s s, arm timeout %s s\n",
        AutoEndName(c.auto_end), Fixed(c.timer_seconds, 1).c_str(), Fixed(c.hard_timeout_seconds, 1).c_str(),
        Fixed(c.arm_timeout_seconds, 1).c_str());
    std::printf("               heading %s%s, trigger threshold %s, confirm %d ms, countdown %s s, window %d ms\n",
        HeadingModeName(c.heading_mode),
        c.heading_mode == HeadingMode::Fixed ? (" " + Fixed(c.fixed_heading_deg, 1) + " deg").c_str() : "",
        Fixed(c.trigger_threshold).c_str(), c.trigger_confirm_delay_ms,
        Fixed(c.record_countdown_seconds, 1).c_str(), c.record_window_ms);

    const SnapshotSummary& snap = s.snapshot;
    if (!snap.exists) {
        std::printf("snapshot:      none%s%s\n", snap.load_error.empty() ? "" : " - ", snap.load_error.c_str());
    } else {
        std::printf("snapshot:      recorded %s, headset height %s m, heading from %s, %zu devices\n",
            snap.recorded_at.c_str(), Fixed(snap.headset_height).c_str(),
            snap.heading_source.empty() ? "?" : snap.heading_source.c_str(), snap.devices.size());
        PrintDevices(snap.devices, true);
    }
    std::printf("devices:       %zu connected\n", s.devices.size());
    PrintDevices(s.devices, false);
    if (s.overlay_should_quit) {
        std::printf("overlay_should_quit: true\n");
    }
}

class Cli {
public:
    int Run(int argc, char** argv)
    {
        std::vector<std::string> positional;
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--no-vr") {
                no_vr_ = true;
            } else if (a == "--json") {
                json_ = true;
            } else if (a == "--timeout" && i + 1 < argc) {
                double ms = 0;
                if (!ParseNumber(argv[++i], ms) || ms < 1 || ms > 600000) {
                    return UsageError("bad --timeout");
                }
                timeout_ms_ = static_cast<DWORD>(ms);
            } else if (a == "--pipe" && i + 1 < argc) {
                pipe_ = Widen(argv[++i]);
            } else if (a == "--floor") {
                if (i + 12 >= argc) {
                    return UsageError("--floor needs 12 numbers");
                }
                std::array<double, 12> m{};
                for (std::size_t k = 0; k < 12; ++k) {
                    if (!ParseNumber(argv[++i], m[k])) {
                        return UsageError(std::string("bad --floor number: ") + argv[i]);
                    }
                }
                floor_override_ = m;
            } else if (a == "-h" || a == "--help" || a == "/?") {
                Usage();
                return kExitUsage;
            } else if (a.size() > 2 && a.rfind("--", 0) == 0) {
                return UsageError("unknown option " + a);
            } else {
                positional.push_back(a);
            }
        }
        if (positional.empty()) {
            return UsageError("missing command");
        }

        const std::string& cmd = positional[0];
        Request req;
        bool sendFloor = false;
        bool floorOnly = false;
        std::size_t expectedArgs = 1;
        if (cmd == "status") {
            req.command = Command::Status;
        } else if (cmd == "arm" || cmd == "record" || cmd == "activate") {
            ParseCommand(cmd, req.command);
            sendFloor = true;
        } else if (cmd == "cancel") {
            req.command = Command::Cancel;
        } else if (cmd == "set_config") {
            expectedArgs = 2;
            if (positional.size() != 2) {
                return UsageError("set_config needs one JSON object argument");
            }
            req.command = Command::SetConfig;
            req.config = json::parse(positional[1], nullptr, false);
            if (!req.config.is_object()) {
                return UsageError("set_config: argument is not a JSON object: " + positional[1]);
            }
        } else if (cmd == "dashboard") {
            expectedArgs = 2;
            if (positional.size() != 2 || (positional[1] != "open" && positional[1] != "close")) {
                return UsageError("dashboard needs open or close");
            }
            req.command = Command::Dashboard;
            req.dashboard_open = positional[1] == "open";
        } else if (cmd == "floor") {
            floorOnly = true;
        } else {
            return UsageError("unknown command " + cmd);
        }
        if (positional.size() != expectedArgs) {
            return UsageError("too many arguments");
        }

        IpcClient::Options opts;
        if (!pipe_.empty()) {
            opts.pipe_name = pipe_;
        }
        opts.connect_timeout_ms = timeout_ms_;
        opts.io_timeout_ms = timeout_ms_;
        client_.SetOptions(opts);

        if (sendFloor || floorOnly) {
            std::optional<std::array<double, 12>> floor = floor_override_;
            std::optional<double> offset;
            if (!floor && !no_vr_) {
                std::string err;
                floor = ReadFloorFromVr(err, &offset);
                if (!floor) {
                    std::fprintf(stderr, "warning: no floor transform from SteamVR: %s\n", err.c_str());
                }
            }
            if (floor) {
                Request f;
                f.command = Command::Floor;
                f.raw_to_standing = *floor;
                f.play_space_offset = offset;
                Response fr;
                std::string err;
                if (!client_.Send(f, fr, &err)) {
                    std::fprintf(stderr, "error: %s\n", err.c_str());
                    return kExitConnection;
                }
                if (!fr.ok) {
                    std::fprintf(stderr, "warning: floor refused: %s\n", fr.error.c_str());
                }
                if (floorOnly) {
                    return Report(fr, true);
                }
            } else if (floorOnly) {
                std::fprintf(stderr, "error: no floor transform (use --floor or run without --no-vr)\n");
                return kExitNoFloor;
            }
        }

        Response resp;
        std::string err;
        if (!client_.Send(req, resp, &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return kExitConnection;
        }
        return Report(resp, req.command == Command::Status);
    }

private:
    int UsageError(const std::string& msg)
    {
        std::fprintf(stderr, "ipc_cli: %s (see --help)\n", msg.c_str());
        return kExitUsage;
    }

    int Report(const Response& r, bool fullStatus)
    {
        if (json_) {
            std::printf("%s\n", ResponseToJson(r).dump(2).c_str());
        } else {
            if (!r.ok) {
                std::fprintf(stderr, "refused: %s\n", r.error.c_str());
            }
            if (r.status) {
                if (fullStatus) {
                    PrintStatus(*r.status);
                } else {
                    std::printf("%sstate: %s%s%s\n", r.ok ? "ok, " : "", StateLine(*r.status).c_str(),
                        r.status->last_message.empty() ? "" : "; ", r.status->last_message.c_str());
                }
            } else if (r.ok) {
                std::printf("ok\n");
            }
        }
        std::fflush(stdout);
        return r.ok ? kExitOk : kExitRefused;
    }

    IpcClient client_;
    bool no_vr_ = false;
    bool json_ = false;
    DWORD timeout_ms_ = 3000;
    std::wstring pipe_;
    std::optional<std::array<double, 12>> floor_override_;
};

} // namespace

int main(int argc, char** argv)
{
    Cli cli;
    return cli.Run(argc, argv);
}
