// Device index -> serial map (serial, class, controller role hint, model).
//
// The pose detour only flags an index (first pose, reconnect; see
// pose_state); RefreshDeviceInfo(), called from RunFrame, then reads the
// index's properties. Property reads don't belong on another driver's thread
// and may be slow.
#pragma once

#include <openvr_driver.h>

#include <cstdint>
#include <string>
#include <vector>

namespace vrcr::device_map {

struct DeviceInfo {
    uint32_t index = vr::k_unTrackedDeviceIndexInvalid;
    std::string serial;                                   // Prop_SerialNumber_String
    int32_t deviceClass = vr::TrackedDeviceClass_Invalid; // Prop_DeviceClass_Int32 (vr::ETrackedDeviceClass)
    int32_t role = vr::TrackedControllerRole_Invalid;     // Prop_ControllerRoleHint_Int32
    std::string model;                                    // Prop_ModelNumber_String
};

// Forgets every device. Call from Init.
void Reset();

// Reads the properties of indexes flagged by pose_state (first pose,
// reconnect, RequestRefresh) and retries indexes whose serial couldn't be
// read yet, at most once per second. Logs every new or changed device.
// RunFrame thread only.
void RefreshDeviceInfo();

// Known devices (serial read), sorted by index. Any thread.
std::vector<DeviceInfo> Devices();

// Device info for one index; false if unknown. Any thread.
bool GetDeviceInfo(uint32_t index, DeviceInfo& out);

// Index of the device with this serial; k_unTrackedDeviceIndexInvalid if none.
uint32_t FindIndexBySerial(const std::string& serial);

// Logs one line with every device that has submitted a pose:
// "devices (N): index:serial(class,role,rateHz[,disconnected][,invalid]), ..."
// with the pose rate since the previous call. RunFrame thread only.
void LogDeviceList();

// Short names for logs and status: "hmd", "controller", "tracker", ... / "left", "right", "-".
const char* DeviceClassName(int32_t deviceClass) noexcept;
const char* RoleName(int32_t role) noexcept;

} // namespace vrcr::device_map
