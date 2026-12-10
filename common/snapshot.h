#pragma once

// Recorded T-pose snapshot (snapshot.json).
//
// {
//   "version": 1,
//   "recorded_at": "2026-12-10T21:04:05Z",       // UTC, ISO 8601
//   "headset_height": 1.70,                      // m above the floor
//   "heading_source": "forward",                 // "forward" | "up" | "fixed"
//   "devices": [
//     { "serial": "LHR-1234", "device_class": "controller",
//       "role": "left_hand", "model": "Index Controller",
//       "position": [x, y, z],                   // m, in snapshot frame S
//       "rotation": [w, x, y, z] }               // unit quaternion, in S
//   ]
// }
//
// Frame S (see pose_math.h FloorFrame): origin on the floor under the
// recorded headset, rotated by the recorded heading, so the headset faces -Z
// in S. Positions/rotations follow the OpenVR conventions in pose_math.h.
// device_class names: "invalid", "hmd", "controller", "tracker",
// "tracking_reference", "display_redirect" (vr::ETrackedDeviceClass 0..5).

#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "config.h"
#include "pose_math.h"

namespace vrcr {

inline constexpr int kSnapshotVersion = 1;

// vr::ETrackedDeviceClass value <-> name (unknown values -> "invalid" / 0).
const char* DeviceClassName(int deviceClass);
int ParseDeviceClass(const std::string& name);

struct SnapshotDevice {
    std::string serial;
    int device_class = 0; // vr::ETrackedDeviceClass
    std::string role;     // e.g. "hmd", "left_hand", "right_hand", "waist"; may be empty
    std::string model;    // Prop_ModelNumber_String; may be empty
    Pose pose;            // in frame S
};

struct Snapshot {
    int version = kSnapshotVersion;
    std::string recorded_at;
    double headset_height = 0;
    HeadingSource heading_source = HeadingSource::Forward;
    std::vector<SnapshotDevice> devices;

    const SnapshotDevice* Find(const std::string& serial) const;
};

// Current time as "YYYY-MM-DDTHH:MM:SSZ" (UTC).
std::string CurrentTimeIso8601Utc();

nlohmann::json SnapshotToJson(const Snapshot& s);
// Strict: required keys are version (== kSnapshotVersion), headset_height and
// devices (each with a non-empty unique serial, 3 finite position values and
// 4 finite rotation values of non-zero length; rotation is normalized).
// recorded_at, heading_source, device_class, role and model are optional.
bool SnapshotFromJson(const nlohmann::json& j, Snapshot& out, std::string* error = nullptr);

// Loads a snapshot. On Missing/Corrupt `out` is reset to an empty Snapshot.
LoadStatus LoadSnapshot(const std::filesystem::path& path, Snapshot& out, std::string* error = nullptr);
// Atomic write (temp file + rename). If the file exists it is first copied to
// PreviousFilePath(path) (snapshot.prev.json); a failed backup is reported in
// *warning but doesn't stop the save.
bool SaveSnapshot(const std::filesystem::path& path, const Snapshot& s, std::string* error = nullptr,
                  std::string* warning = nullptr);

} // namespace vrcr
