#pragma once

// IPC protocol between the driver (pipe server) and the overlay / ipc_cli
// (clients).
//
// Transport: named pipe kPipeName, byte mode. Every message is one line of
// compact JSON terminated by '\n' (EncodeLine never emits a raw newline
// inside a message). Lines longer than kMaxLineBytes are rejected. The client
// sends one request and reads one response; requests are answered in order.
//
// Requests ("cmd" is required; "id" is optional and echoed in the response):
//   {"cmd":"status"}
//   {"cmd":"arm"}                       IDLE -> ARMED (needs a snapshot)
//   {"cmd":"cancel"}                    ARMED/ACTIVE/RECORDING -> IDLE
//   {"cmd":"record"}                    IDLE -> RECORDING (countdown + window)
//   {"cmd":"set_config","config":{...}} partial config (keys as config.json)
//   {"cmd":"dashboard","open":true}     dashboard opened / closed (overlay)
//   {"cmd":"floor","raw_to_standing":[12 numbers],"play_space_offset":<m or null>}
//                                       HmdMatrix34_t, row-major 3x4, from
//                                       GetRawZeroPoseToStandingAbsoluteTrackingPose
//                                       play_space_offset (optional): vertical offset of the
//                                       live standing space vs the saved chaperone (space
//                                       drag, chaperone::PlaySpaceVerticalOffset), null/absent
//                                       = unknown
//   {"cmd":"activate"}                  debug builds only: straight to ACTIVE
//
// Response to every request:
//   {"ok":true|false, "id":<echo>, "error":"<text, only if !ok>",
//    "status":{...}}                    status after the command was applied
//
// Status: see StatusToJson for the exact keys.
//
// Overlay shutdown (step 12.1): the driver is the pipe server and can't push
// messages, so on Cleanup it sets "overlay_should_quit": true in every status
// it answers; the overlay polls status at ~4 Hz and exits when it sees it (and
// also exits on VREvent_Quit). The driver terminates the overlay after ~2 s
// if it is still running.
//
// Debug commands: `activate` is parsed in every build, but the server must
// refuse it unless kDebugCommandsEnabled (VRCR_DEBUG_COMMANDS is defined for
// Debug builds of everything that links vrcr_common).

#include <array>
#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "config.h"

namespace vrcr {

// --- Driver state (shared by the state machine and the protocol) ---

enum class DriverState { Idle, Armed, Active, Recording };
const char* DriverStateName(DriverState s); // "idle" / "armed" / "active" / "recording"
bool ParseDriverState(std::string_view name, DriverState& out);

namespace ipc {

inline constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\VRChatRecalibrator";
inline constexpr char kPipeNameUtf8[] = "\\\\.\\pipe\\VRChatRecalibrator";
inline constexpr int kProtocolVersion = 1;
inline constexpr std::size_t kMaxLineBytes = 256 * 1024;

#ifdef VRCR_DEBUG_COMMANDS
inline constexpr bool kDebugCommandsEnabled = true;
#else
inline constexpr bool kDebugCommandsEnabled = false;
#endif

// --- Requests ---

enum class Command { Status, Arm, Cancel, Record, SetConfig, Dashboard, Floor, Activate };
const char* CommandName(Command c); // wire names: "status", "set_config", ...
bool ParseCommand(std::string_view name, Command& out);
bool IsDebugOnly(Command c);        // true for Activate

struct Request {
    Command command = Command::Status;
    std::optional<long long> id;           // echoed in the response
    nlohmann::json config = nlohmann::json::object(); // SetConfig: partial config object
    bool dashboard_open = false;           // Dashboard
    std::array<double, 12> raw_to_standing{}; // Floor: row-major 3x4
    std::optional<double> play_space_offset;  // Floor: metres, see chaperone.h (nullopt = unknown)

    bool operator==(const Request&) const = default;
};

nlohmann::json RequestToJson(const Request& r);
// Strict about the keys each command needs (type, count, finite numbers);
// unknown extra keys are ignored. set_config only checks that "config" is an
// object: the values are validated by ApplyConfigJson on the server.
bool RequestFromJson(const nlohmann::json& j, Request& out, std::string* error = nullptr);
// Parses one line (without the '\n'). Any malformed input (not JSON, not an
// object, bad keys) returns false with a readable *error; never throws.
bool ParseRequest(std::string_view line, Request& out, std::string* error = nullptr);

// --- Status ---

// A tracked device, either currently seen by the driver or in the snapshot.
struct DeviceSummary {
    std::string serial;
    int device_class = 0; // vr::ETrackedDeviceClass; on the wire by name (snapshot.h)
    std::string role;     // e.g. "hmd", "left_hand", "waist"; may be empty
    std::string model;
    bool connected = false;   // currently connected with a valid pose
    bool in_snapshot = false; // serial is in the snapshot (= covered by replay)

    bool operator==(const DeviceSummary&) const = default;
};

struct SnapshotSummary {
    bool exists = false;
    std::string load_error; // why it couldn't be loaded (corrupt file), else empty
    std::string recorded_at;
    double headset_height = 0;
    std::string heading_source;
    std::vector<DeviceSummary> devices; // in_snapshot always true; connected = seen now

    bool operator==(const SnapshotSummary&) const = default;
};

struct HookHealth {
    bool pose_hook = false;         // TrackedDevicePoseUpdated hooked
    std::string interface_version;  // e.g. "IVRServerDriverHost_006"
    std::string error;              // why hooks are unavailable
    // Position of our TrackedDevicePoseUpdated hook among other hooks on it
    // (hooks::Status): "only", "innermost", "outermost", "middle" or "".
    std::string order;
    std::vector<std::string> hooked_before; // modules hooked before ours (run after ours)
    std::vector<std::string> hooked_after;  // modules that hooked over ours (run before ours)
    std::string warning;            // e.g. another hook changes our replayed poses

    bool operator==(const HookHealth&) const = default;
};

struct TriggerHealth {
    bool available = false; // trigger components of both hands are mapped
    std::string reason;     // why not (e.g. created before the hooks)
    std::optional<double> left;  // latest value if seen
    std::optional<double> right;

    bool operator==(const TriggerHealth&) const = default;
};

struct Status {
    int protocol_version = kProtocolVersion;
    std::string driver_version;
    DriverState state = DriverState::Idle;
    // Seconds until the current state ends on its own (arm timeout, timer or
    // hard timeout, end of recording); 0 when idle.
    double remaining_seconds = 0;
    // RECORDING: seconds left in the countdown (0 while averaging); else 0.
    double countdown_seconds = 0;
    std::string last_message; // last transition / result, e.g. "recording failed: no HMD"
    bool dashboard_open = false;
    bool floor_known = false; // a floor transform was received
    // Vertical play-space offset the overlay last reported (metres, nullopt =
    // unknown) and, if it is above chaperone::kOffsetWarnMetres, a warning.
    std::optional<double> play_space_offset;
    std::string floor_warning;
    SnapshotSummary snapshot;
    Config config;
    HookHealth hooks;
    TriggerHealth triggers;
    // Currently connected devices; in_snapshot=false means not covered.
    std::vector<DeviceSummary> devices;
    bool debug_commands = kDebugCommandsEnabled;
    bool overlay_should_quit = false;

    bool operator==(const Status&) const = default;
};

nlohmann::json DeviceSummaryToJson(const DeviceSummary& d);
nlohmann::json StatusToJson(const Status& s);
// Missing keys keep their defaults (older/newer drivers); wrong types fail.
bool StatusFromJson(const nlohmann::json& j, Status& out, std::string* error = nullptr);

// --- Responses ---

struct Response {
    bool ok = true;
    std::optional<long long> id;
    std::string error;            // only meaningful if !ok
    std::optional<Status> status; // the driver always sends it

    bool operator==(const Response&) const = default;
};

nlohmann::json ResponseToJson(const Response& r);
bool ResponseFromJson(const nlohmann::json& j, Response& out, std::string* error = nullptr);
bool ParseResponse(std::string_view line, Response& out, std::string* error = nullptr);

// --- Framing ---

// Compact JSON + '\n'. Invalid UTF-8 in strings is replaced, never throws.
std::string EncodeLine(const nlohmann::json& j);
inline std::string EncodeRequest(const Request& r) { return EncodeLine(RequestToJson(r)); }
inline std::string EncodeResponse(const Response& r) { return EncodeLine(ResponseToJson(r)); }

// Splits a byte stream into lines. A trailing '\r' is stripped. A line that
// grows beyond maxLineBytes is dropped and reported once as TooLong when its
// '\n' arrives (the stream stays usable).
class LineReader {
public:
    enum class Result { None, Line, TooLong };

    explicit LineReader(std::size_t maxLineBytes = kMaxLineBytes) : max_(maxLineBytes) {}
    void Append(std::string_view bytes);
    Result Next(std::string& line);
    void Reset();
    std::size_t PendingBytes() const { return partial_.size(); }

private:
    struct Item {
        bool too_long = false;
        std::string line;
    };
    std::size_t max_;
    std::string partial_;
    bool discarding_ = false;
    std::deque<Item> ready_;
};

} // namespace ipc
} // namespace vrcr
