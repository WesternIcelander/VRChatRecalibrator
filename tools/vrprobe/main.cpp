// vrprobe: an OpenVR background app that prints what apps see, as JSON.
//
// Usage:
//   vrprobe [devices] [--wait SERIAL[,SERIAL...]] [--timeout SECONDS] [--out FILE]
//   vrprobe show-dashboard KEY [--timeout SECONDS] [--out FILE]
//   vrprobe overlay KEY [--png FILE] [--timeout SECONDS] [--out FILE]
//   vrprobe chaperone [--out FILE]
//   vrprobe space-drag [--dx M] [--dy M] [--dz M] [--hold SECONDS] [--out FILE]
//
//   devices      (default) device list + poses
//   show-dashboard KEY
//                open the SteamVR dashboard on overlay KEY (IVROverlay::ShowDashboard)
//                and wait (up to --timeout, at least 3 s) until it is the active
//                dashboard overlay
//   overlay KEY  overlay state; --png saves its image (GetOverlayImageData, RGBA) as PNG
//   chaperone    raw_to_standing apps see now, live seated zero, calibration state,
//                ExportLiveToBuffer (the saved chaperone: a working-set preview does not
//                change it) and "play_space_offset" (chaperone::PlaySpaceVerticalOffset)
//   space-drag   moves the standing zero by (dx, dy, dz) metres in raw space the way OpenVR
//                Advanced Settings' space drag does (working copy + ShowWorkingSetPreview,
//                nothing committed or saved), prints before/after, holds it for --hold
//                seconds (the preview ends with the process), then reverts
//   --wait       wait until these serials are connected with a valid pose
//                ("testrig" = all eleven testrig devices)
//   --timeout    seconds to retry VR_Init (vrserver starting up) and to wait
//                for --wait devices (default 0: one attempt, no waiting)
//   --out        write the JSON to FILE (UTF-8) instead of stdout
//
// Never starts SteamVR (VRApplication_Background fails if vrserver isn't running). The
// overlay commands then re-initialise as VRApplication_Overlay (IVROverlay needs it).
//
// Output:
//   { "ok": true, "error": "",
//     "raw_to_standing": [m00..m23 row-major 3x4],
//     "devices": [ { "index", "serial", "class", "role", "model", "manufacturer",
//                    "controller_type", "tracking_system", "connected", "pose_valid",
//                    "result",
//                    "raw":      { "position": [x,y,z], "rotation": [w,x,y,z] },
//                    "standing": { "position": [x,y,z], "rotation": [w,x,y,z] } } ] }
//   "raw" = TrackingUniverseRawAndUncalibrated, "standing" = TrackingUniverseStanding,
//   both with zero prediction. Quaternions are normalised with w >= 0.
// Overlay commands print { "ok", "error", "key", "found", "visible", "dashboard_visible",
//   "active_dashboard_overlay", "texture_size": [w,h] or null, "image": { "width", "height",
//   "png", "error" } (overlay --png only) }.
// Exit codes: 0 ok, 1 usage, 2 VR_Init failed, 3 --wait / show-dashboard timed out (JSON
// still printed), 4 overlay not found or its image couldn't be read/saved.
#include <windows.h>

#include <openvr.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "chaperone_vr.h"
#include "png_writer.h"
#include "version.h"

using nlohmann::json;
using Clock = std::chrono::steady_clock;

namespace {

const char* const kTestrigSerials[] = {
    "testrig-hmd",        "testrig-left",       "testrig-right",      "testrig-hip",
    "testrig-chest",      "testrig-left_foot",  "testrig-right_foot", "testrig-left_knee",
    "testrig-right_knee", "testrig-left_elbow", "testrig-right_elbow"};

std::string StringProp(vr::IVRSystem* sys, vr::TrackedDeviceIndex_t i,
                       vr::ETrackedDeviceProperty prop)
{
    char buf[vr::k_unMaxPropertyStringSize] = {};
    sys->GetStringTrackedDeviceProperty(i, prop, buf, sizeof(buf));
    return buf;
}

const char* ClassName(vr::ETrackedDeviceClass c)
{
    switch (c) {
    case vr::TrackedDeviceClass_HMD: return "hmd";
    case vr::TrackedDeviceClass_Controller: return "controller";
    case vr::TrackedDeviceClass_GenericTracker: return "tracker";
    case vr::TrackedDeviceClass_TrackingReference: return "tracking_reference";
    case vr::TrackedDeviceClass_DisplayRedirect: return "display_redirect";
    default: return "invalid";
    }
}

const char* RoleName(vr::ETrackedControllerRole r)
{
    switch (r) {
    case vr::TrackedControllerRole_LeftHand: return "left";
    case vr::TrackedControllerRole_RightHand: return "right";
    case vr::TrackedControllerRole_OptOut: return "opt_out";
    case vr::TrackedControllerRole_Treadmill: return "treadmill";
    case vr::TrackedControllerRole_Stylus: return "stylus";
    default: return "none";
    }
}

json MatrixJson(const vr::HmdMatrix34_t& m)
{
    json a = json::array();
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            a.push_back(m.m[r][c]);
        }
    }
    return a;
}

json PoseJson(const vr::HmdMatrix34_t& m)
{
    const double r00 = m.m[0][0], r01 = m.m[0][1], r02 = m.m[0][2];
    const double r10 = m.m[1][0], r11 = m.m[1][1], r12 = m.m[1][2];
    const double r20 = m.m[2][0], r21 = m.m[2][1], r22 = m.m[2][2];
    double w, x, y, z;
    const double trace = r00 + r11 + r22;
    if (trace > 0) {
        const double s = std::sqrt(trace + 1.0) * 2;
        w = 0.25 * s;
        x = (r21 - r12) / s;
        y = (r02 - r20) / s;
        z = (r10 - r01) / s;
    } else if (r00 > r11 && r00 > r22) {
        const double s = std::sqrt(1.0 + r00 - r11 - r22) * 2;
        w = (r21 - r12) / s;
        x = 0.25 * s;
        y = (r01 + r10) / s;
        z = (r02 + r20) / s;
    } else if (r11 > r22) {
        const double s = std::sqrt(1.0 + r11 - r00 - r22) * 2;
        w = (r02 - r20) / s;
        x = (r01 + r10) / s;
        y = 0.25 * s;
        z = (r12 + r21) / s;
    } else {
        const double s = std::sqrt(1.0 + r22 - r00 - r11) * 2;
        w = (r10 - r01) / s;
        x = (r02 + r20) / s;
        y = (r12 + r21) / s;
        z = 0.25 * s;
    }
    const double n = std::sqrt(w * w + x * x + y * y + z * z);
    const double sign = w < 0 ? -1.0 : 1.0;
    if (n > 0) {
        w *= sign / n;
        x *= sign / n;
        y *= sign / n;
        z *= sign / n;
    }
    return {{"position", {m.m[0][3], m.m[1][3], m.m[2][3]}}, {"rotation", {w, x, y, z}}};
}

json Snapshot(vr::IVRSystem* sys)
{
    vr::TrackedDevicePose_t raw[vr::k_unMaxTrackedDeviceCount];
    vr::TrackedDevicePose_t standing[vr::k_unMaxTrackedDeviceCount];
    sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseRawAndUncalibrated, 0, raw,
                                         vr::k_unMaxTrackedDeviceCount);
    sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, standing,
                                         vr::k_unMaxTrackedDeviceCount);

    json devices = json::array();
    for (vr::TrackedDeviceIndex_t i = 0; i < vr::k_unMaxTrackedDeviceCount; ++i) {
        const auto cls = sys->GetTrackedDeviceClass(i);
        if (cls == vr::TrackedDeviceClass_Invalid) {
            continue;
        }
        devices.push_back({
            {"index", i},
            {"serial", StringProp(sys, i, vr::Prop_SerialNumber_String)},
            {"class", ClassName(cls)},
            {"role", RoleName(sys->GetControllerRoleForTrackedDeviceIndex(i))},
            {"model", StringProp(sys, i, vr::Prop_ModelNumber_String)},
            {"manufacturer", StringProp(sys, i, vr::Prop_ManufacturerName_String)},
            {"controller_type", StringProp(sys, i, vr::Prop_ControllerType_String)},
            {"tracking_system", StringProp(sys, i, vr::Prop_TrackingSystemName_String)},
            {"connected", raw[i].bDeviceIsConnected},
            {"pose_valid", raw[i].bPoseIsValid},
            {"result", static_cast<int>(raw[i].eTrackingResult)},
            {"raw", PoseJson(raw[i].mDeviceToAbsoluteTracking)},
            {"standing", PoseJson(standing[i].mDeviceToAbsoluteTracking)},
        });
    }
    return {{"ok", true},
            {"error", ""},
            {"raw_to_standing", MatrixJson(sys->GetRawZeroPoseToStandingAbsoluteTrackingPose())},
            {"devices", devices}};
}

std::vector<std::string> MissingDevices(const json& snap, const std::vector<std::string>& wanted)
{
    std::vector<std::string> missing;
    for (const auto& serial : wanted) {
        bool ok = false;
        for (const auto& d : snap["devices"]) {
            if (d["serial"] == serial && d["connected"].get<bool>() && d["pose_valid"].get<bool>()) {
                ok = true;
            }
        }
        if (!ok) {
            missing.push_back(serial);
        }
    }
    return missing;
}

int Emit(const json& j, const std::string& outPath)
{
    const std::string text = j.dump(2) + "\n";
    if (outPath.empty()) {
        std::fwrite(text.data(), 1, text.size(), stdout);
        return 0;
    }
    std::ofstream f(outPath, std::ios::binary);
    f << text;
    return f ? 0 : 1;
}

void Usage()
{
    std::fprintf(stderr,
                 "vrprobe %s\n"
                 "usage: vrprobe [devices] [--wait SERIAL[,SERIAL...]|testrig] "
                 "[--timeout SECONDS] [--out FILE]\n"
                 "       vrprobe show-dashboard KEY [--timeout SECONDS] [--out FILE]\n"
                 "       vrprobe overlay KEY [--png FILE] [--timeout SECONDS] [--out FILE]\n"
                 "       vrprobe chaperone [--out FILE]\n"
                 "       vrprobe space-drag [--dx M] [--dy M] [--dz M] [--hold SECONDS] [--out FILE]\n",
                 vrcr::Version());
}

// --- overlay commands ---

const char* OverlayErrorName(vr::EVROverlayError e) { return vr::VROverlay()->GetOverlayErrorNameFromEnum(e); }

// State of overlay `key`; *handle = its handle (invalid if not found).
json OverlayState(const std::string& key, vr::VROverlayHandle_t* handle)
{
    vr::IVROverlay* ov = vr::VROverlay();
    *handle = vr::k_ulOverlayHandleInvalid;
    const vr::EVROverlayError e = ov->FindOverlay(key.c_str(), handle);
    const bool found = e == vr::VROverlayError_None && *handle != vr::k_ulOverlayHandleInvalid;
    json j = {{"ok", found},
              {"error", found ? std::string() : std::string("FindOverlay: ") + OverlayErrorName(e)},
              {"key", key},
              {"found", found},
              {"visible", false},
              {"dashboard_visible", ov->IsDashboardVisible()},
              {"active_dashboard_overlay", false},
              {"texture_size", nullptr}};
    if (found) {
        j["visible"] = ov->IsOverlayVisible(*handle);
        j["active_dashboard_overlay"] = ov->IsActiveDashboardOverlay(*handle);
        uint32_t w = 0, h = 0;
        if (ov->GetOverlayTextureSize(*handle, &w, &h) == vr::VROverlayError_None) {
            j["texture_size"] = {w, h};
        }
    }
    return j;
}

// Reads the overlay's image (RGBA) and saves it as PNG.
json SaveOverlayImage(vr::VROverlayHandle_t handle, const std::string& pngPath, bool& ok)
{
    ok = false;
    vr::IVROverlay* ov = vr::VROverlay();
    uint32_t w = 0, h = 0;
    vr::EVROverlayError e = ov->GetOverlayImageData(handle, nullptr, 0, &w, &h);
    json j = {{"width", w}, {"height", h}, {"png", pngPath}, {"error", ""}};
    if ((e != vr::VROverlayError_None && e != vr::VROverlayError_ArrayTooSmall) || w == 0 || h == 0) {
        j["error"] = std::string("GetOverlayImageData (size): ") + OverlayErrorName(e);
        return j;
    }
    std::vector<uint8_t> buf(static_cast<std::size_t>(w) * h * 4);
    e = ov->GetOverlayImageData(handle, buf.data(), static_cast<uint32_t>(buf.size()), &w, &h);
    j["width"] = w;
    j["height"] = h;
    if (e != vr::VROverlayError_None) {
        j["error"] = std::string("GetOverlayImageData: ") + OverlayErrorName(e);
        return j;
    }
    std::string err;
    std::wstring wide(pngPath.size() + 1, L'\0');
    wide.resize(static_cast<std::size_t>(
        MultiByteToWideChar(CP_UTF8, 0, pngPath.c_str(), -1, wide.data(), static_cast<int>(wide.size()))));
    if (!wide.empty() && wide.back() == L'\0') {
        wide.pop_back();
    }
    if (!vrcr::WritePngRgba(std::filesystem::path(wide), buf.data(), w, h, w * 4, &err)) {
        j["error"] = err;
        return j;
    }
    ok = true;
    return j;
}


// --- chaperone commands (9.6) ---

// raw_to_standing apps get now, the live seated zero, calibration state, the
// saved chaperone and the play-space offset. Leaves the working copy alone (a
// RevertWorkingCopy here could end another app's preview).
json ChaperoneState()
{
    json j;
    j["raw_to_standing"] = MatrixJson(vr::VRSystem()->GetRawZeroPoseToStandingAbsoluteTrackingPose());
    vr::IVRChaperoneSetup* cs = vr::VRChaperoneSetup();
    vr::HmdMatrix34_t m{};
    j["live_seated_zero_to_raw"] = cs->GetLiveSeatedZeroPoseToRawTrackingPose(&m) ? MatrixJson(m) : json(nullptr);
    j["calibration_state"] = static_cast<int>(vr::VRChaperone()->GetCalibrationState());
    const std::string saved = vrcr::chaperone::ExportSavedChaperone();
    const json live = json::parse(saved, nullptr, false);
    j["live_export"] = live.is_discarded() ? json(saved) : live;
    const std::optional<double> off = vrcr::chaperone::ReadPlaySpaceOffset(vrcr::chaperone::ReadRawToStanding());
    j["play_space_offset"] = off ? json(*off) : json(nullptr);
    return j;
}

// Moves the standing zero like OpenVR Advanced Settings' space drag / offsets:
// working copy standing zero + (dx, dy, dz) in raw space, then
// ShowWorkingSetPreview (the live, uncommitted way ASettings applies it;
// nothing is written to chaperone_info.vrchap). Writes the JSON, holds the
// preview for `hold` seconds (the preview ends when this process exits), then
// HideWorkingSetPreview + RevertWorkingCopy.
json SpaceDrag(double dx, double dy, double dz, double hold, const std::string& outPath)
{
    vr::IVRChaperoneSetup* cs = vr::VRChaperoneSetup();
    json j = {{"ok", false}, {"error", ""}};
    j["before"] = ChaperoneState();
    cs->RevertWorkingCopy();
    vr::HmdMatrix34_t m{};
    if (!cs->GetWorkingStandingZeroPoseToRawTrackingPose(&m)) {
        j["error"] = "GetWorkingStandingZeroPoseToRawTrackingPose failed";
        return j;
    }
    m.m[0][3] += static_cast<float>(dx);
    m.m[1][3] += static_cast<float>(dy);
    m.m[2][3] += static_cast<float>(dz);
    cs->SetWorkingStandingZeroPoseToRawTrackingPose(&m);
    cs->ShowWorkingSetPreview();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    j["after"] = {{"raw_to_standing", MatrixJson(vr::VRSystem()->GetRawZeroPoseToStandingAbsoluteTrackingPose())}};
    j["ok"] = true;
    j["hold_seconds"] = hold;
    Emit(j, outPath);
    std::fflush(stdout);
    const auto until = Clock::now() + std::chrono::milliseconds(static_cast<long long>(hold * 1000));
    while (Clock::now() < until) {
        vr::VREvent_t e{};
        while (vr::VRSystem()->PollNextEvent(&e, sizeof e)) {
            if (e.eventType == vr::VREvent_Quit) {
                vr::VRSystem()->AcknowledgeQuit_Exiting();
                return j;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    cs->HideWorkingSetPreview();
    cs->RevertWorkingCopy();
    j["ended"] = true;
    return j;
}
} // namespace

int main(int argc, char** argv)
{
    std::vector<std::string> wait;
    double timeout = 0;
    std::string outPath;
    std::string command = "devices";
    std::string overlayKey;
    std::string pngPath;
    double dragX = 0, dragY = 0, dragZ = 0, hold = 0;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "devices") {
        } else if (a == "chaperone" || a == "space-drag") {
            command = a;
        } else if (a == "--dx" && i + 1 < argc) {
            dragX = std::atof(argv[++i]);
        } else if (a == "--dy" && i + 1 < argc) {
            dragY = std::atof(argv[++i]);
        } else if (a == "--dz" && i + 1 < argc) {
            dragZ = std::atof(argv[++i]);
        } else if (a == "--hold" && i + 1 < argc) {
            hold = std::atof(argv[++i]);
        } else if ((a == "show-dashboard" || a == "overlay") && i + 1 < argc) {
            command = a;
            overlayKey = argv[++i];
        } else if (a == "--png" && i + 1 < argc) {
            pngPath = argv[++i];
        } else if (a == "--wait" && i + 1 < argc) {
            std::stringstream ss(argv[++i]);
            std::string s;
            while (std::getline(ss, s, ',')) {
                if (s == "testrig") {
                    wait.insert(wait.end(), std::begin(kTestrigSerials), std::end(kTestrigSerials));
                } else if (!s.empty()) {
                    wait.push_back(s);
                }
            }
        } else if (a == "--timeout" && i + 1 < argc) {
            timeout = std::atof(argv[++i]);
        } else if (a == "--out" && i + 1 < argc) {
            outPath = argv[++i];
        } else {
            Usage();
            return 1;
        }
    }

    const auto deadline =
        Clock::now() + std::chrono::milliseconds(static_cast<long long>(timeout * 1000));

    vr::EVRInitError err = vr::VRInitError_None;
    vr::IVRSystem* sys = nullptr;
    for (;;) {
        sys = vr::VR_Init(&err, vr::VRApplication_Background);
        if (sys || Clock::now() >= deadline) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    if (!sys) {
        Emit({{"ok", false},
              {"error", std::string("VR_Init failed: ") +
                            vr::VR_GetVRInitErrorAsEnglishDescription(err)},
              {"init_error", static_cast<int>(err)},
              {"devices", json::array()}},
             outPath);
        return 2;
    }

    if (command != "devices") {
        // vrserver is running (the Background init succeeded): switch to an
        // overlay app, which IVROverlay::ShowDashboard / image reads need.
        vr::VR_Shutdown();
        if (!vr::VR_Init(&err, vr::VRApplication_Overlay)) {
            Emit({{"ok", false},
                  {"error", std::string("VR_Init(Overlay) failed: ") +
                                vr::VR_GetVRInitErrorAsEnglishDescription(err)},
                  {"init_error", static_cast<int>(err)}},
                 outPath);
            return 2;
        }
        if (command == "chaperone" || command == "space-drag") {
            json cj;
            if (command == "chaperone") {
                cj = ChaperoneState();
                cj["ok"] = true;
                cj["error"] = "";
                Emit(cj, outPath);
            } else {
                cj = SpaceDrag(dragX, dragY, dragZ, hold, outPath);
                if (!cj["ok"].get<bool>()) {
                    Emit(cj, outPath);
                }
            }
            vr::VR_Shutdown();
            return cj["ok"].get<bool>() ? 0 : 4;
        }
        vr::VROverlayHandle_t handle = vr::k_ulOverlayHandleInvalid;
        json j;
        int orc = 0;
        if (command == "show-dashboard") {
            vr::VROverlay()->ShowDashboard(overlayKey.c_str());
            const auto until = Clock::now() + std::chrono::milliseconds(
                                                  static_cast<long long>(std::max(timeout, 3.0) * 1000));
            for (;;) {
                j = OverlayState(overlayKey, &handle);
                if (j["found"].get<bool>() && j["active_dashboard_overlay"].get<bool>() &&
                    j["dashboard_visible"].get<bool>()) {
                    break;
                }
                if (Clock::now() >= until) {
                    j["ok"] = false;
                    if (j["error"] == "") {
                        j["error"] = "timed out waiting for the dashboard to show the overlay";
                    }
                    orc = j["found"].get<bool>() ? 3 : 4;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        } else {
            j = OverlayState(overlayKey, &handle);
            if (!j["found"].get<bool>()) {
                orc = 4;
            } else if (!pngPath.empty()) {
                bool ok = false;
                j["image"] = SaveOverlayImage(handle, pngPath, ok);
                if (!ok) {
                    j["ok"] = false;
                    j["error"] = j["image"]["error"];
                    orc = 4;
                }
            }
        }
        vr::VR_Shutdown();
        if (Emit(j, outPath) != 0) {
            return 1;
        }
        return orc;
    }

    json snap;
    int rc = 0;
    for (;;) {
        snap = Snapshot(sys);
        const auto missing = MissingDevices(snap, wait);
        if (missing.empty()) {
            break;
        }
        if (Clock::now() >= deadline) {
            std::string list;
            for (const auto& m : missing) {
                list += (list.empty() ? "" : ",") + m;
            }
            snap["ok"] = false;
            snap["error"] = "timed out waiting for: " + list;
            rc = 3;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }

    vr::VR_Shutdown();
    if (Emit(snap, outPath) != 0) {
        return 1;
    }
    return rc;
}
