// vrprobe: an OpenVR background app that prints what apps see, as JSON.
//
// Usage:
//   vrprobe [devices] [--wait SERIAL[,SERIAL...]] [--timeout SECONDS] [--out FILE]
//
//   devices      (default) device list + poses
//   --wait       wait until these serials are connected with a valid pose
//                ("testrig" = all eleven testrig devices)
//   --timeout    seconds to retry VR_Init (vrserver starting up) and to wait
//                for --wait devices (default 0: one attempt, no waiting)
//   --out        write the JSON to FILE (UTF-8) instead of stdout
//
// Never starts SteamVR (VRApplication_Background fails if vrserver isn't running).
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
// Exit codes: 0 ok, 1 usage, 2 VR_Init failed, 3 --wait timed out (JSON still printed).
#include <windows.h>

#include <openvr.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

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
                 "[--timeout SECONDS] [--out FILE]\n",
                 vrcr::Version());
}

} // namespace

int main(int argc, char** argv)
{
    std::vector<std::string> wait;
    double timeout = 0;
    std::string outPath;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "devices") {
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
