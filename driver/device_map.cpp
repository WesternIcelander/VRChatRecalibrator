#include "device_map.h"

#include <array>
#include <cstdio>
#include <mutex>

#include "log.h"
#include "pose_state.h"

namespace vrcr::device_map {
namespace {

constexpr uint32_t kMax = pose_state::kMaxDevices;
constexpr int64_t kRetryNs = 1000000000LL;

struct Entry {
    DeviceInfo info;
    bool known = false;         // properties read successfully (serial non-empty)
    int64_t lastAttemptNs = 0;  // last property read attempt
};

std::mutex g_mutex; // guards g_entries
std::array<Entry, kMax> g_entries;

// LogDeviceList state (RunFrame thread only).
std::array<uint64_t, kMax> g_lastLogUpdates{};
int64_t g_lastLogNs = 0;

// Reads the four properties of one index. False if the serial is missing.
bool ReadDeviceInfo(uint32_t index, DeviceInfo& info)
{
    vr::CVRPropertyHelpers* props = vr::VRProperties();
    if (!props) {
        return false;
    }
    const vr::PropertyContainerHandle_t c = props->TrackedDeviceToPropertyContainer(index);
    if (c == vr::k_ulInvalidPropertyContainer) {
        return false;
    }
    vr::ETrackedPropertyError err = vr::TrackedProp_Success;
    info.index = index;
    info.serial = props->GetStringProperty(c, vr::Prop_SerialNumber_String, &err);
    if (err != vr::TrackedProp_Success) {
        info.serial.clear();
    }
    err = vr::TrackedProp_Success;
    info.deviceClass = props->GetInt32Property(c, vr::Prop_DeviceClass_Int32, &err);
    if (err != vr::TrackedProp_Success) {
        info.deviceClass = vr::TrackedDeviceClass_Invalid;
    }
    err = vr::TrackedProp_Success;
    info.role = props->GetInt32Property(c, vr::Prop_ControllerRoleHint_Int32, &err);
    if (err != vr::TrackedProp_Success) {
        info.role = vr::TrackedControllerRole_Invalid;
    }
    err = vr::TrackedProp_Success;
    info.model = props->GetStringProperty(c, vr::Prop_ModelNumber_String, &err);
    if (err != vr::TrackedProp_Success) {
        info.model.clear();
    }
    return !info.serial.empty();
}

bool SameInfo(const DeviceInfo& a, const DeviceInfo& b)
{
    return a.serial == b.serial && a.deviceClass == b.deviceClass && a.role == b.role && a.model == b.model;
}

} // namespace

void Reset()
{
    std::lock_guard lock(g_mutex);
    for (auto& e : g_entries) {
        e = Entry{};
    }
    g_lastLogUpdates.fill(0);
    g_lastLogNs = 0;
}

void RefreshDeviceInfo()
{
    const uint64_t seen = pose_state::SeenMask();
    if (seen == 0) {
        return;
    }
    const int64_t now = pose_state::SteadyNowNs();
    for (uint32_t i = 0; i < kMax; ++i) {
        if ((seen & (1ull << i)) == 0) {
            continue;
        }
        const bool flagged = pose_state::TakeRefreshFlag(i);
        bool known;
        int64_t lastAttempt;
        {
            std::lock_guard lock(g_mutex);
            known = g_entries[i].known;
            lastAttempt = g_entries[i].lastAttemptNs;
        }
        if (!flagged && (known || now - lastAttempt < kRetryNs)) {
            continue;
        }

        DeviceInfo info;
        const bool ok = ReadDeviceInfo(i, info);

        std::lock_guard lock(g_mutex);
        Entry& e = g_entries[i];
        e.lastAttemptNs = now;
        if (!ok) {
            if (!e.known && flagged) {
                VRCR_LOG("device [%u]: serial not readable yet, will retry", i);
            }
            continue;
        }
        if (!e.known || !SameInfo(e.info, info)) {
            VRCR_LOG("device [%u] %s: serial=%s class=%s role=%s model=\"%s\"", i, e.known ? "changed" : "new",
                     info.serial.c_str(), DeviceClassName(info.deviceClass), RoleName(info.role), info.model.c_str());
        }
        e.info = std::move(info);
        e.known = true;
    }
}

std::vector<DeviceInfo> Devices()
{
    std::vector<DeviceInfo> out;
    std::lock_guard lock(g_mutex);
    for (const auto& e : g_entries) {
        if (e.known) {
            out.push_back(e.info);
        }
    }
    return out;
}

bool GetDeviceInfo(uint32_t index, DeviceInfo& out)
{
    if (index >= kMax) {
        return false;
    }
    std::lock_guard lock(g_mutex);
    if (!g_entries[index].known) {
        return false;
    }
    out = g_entries[index].info;
    return true;
}

uint32_t FindIndexBySerial(const std::string& serial)
{
    std::lock_guard lock(g_mutex);
    for (const auto& e : g_entries) {
        if (e.known && e.info.serial == serial) {
            return e.info.index;
        }
    }
    return vr::k_unTrackedDeviceIndexInvalid;
}

void LogDeviceList()
{
    const int64_t now = pose_state::SteadyNowNs();
    const double seconds = g_lastLogNs ? static_cast<double>(now - g_lastLogNs) / 1e9 : 0.0;
    g_lastLogNs = now;

    const uint64_t seen = pose_state::SeenMask();
    std::string line;
    int count = 0;
    for (uint32_t i = 0; i < kMax; ++i) {
        if ((seen & (1ull << i)) == 0) {
            continue;
        }
        const uint64_t updates = pose_state::UpdateCount(i);
        const uint64_t delta = updates - g_lastLogUpdates[i];
        g_lastLogUpdates[i] = updates;

        DeviceInfo info;
        const bool known = GetDeviceInfo(i, info);
        char buf[300];
        std::snprintf(buf, sizeof buf, "%s%u:%s(%s,%s,%.0fHz%s%s)", count ? ", " : "", i,
                      known ? info.serial.c_str() : "?", known ? DeviceClassName(info.deviceClass) : "?",
                      known ? RoleName(info.role) : "?", seconds > 0 ? static_cast<double>(delta) / seconds : 0.0,
                      pose_state::IsConnected(i) ? "" : ",disconnected", pose_state::IsValid(i) ? "" : ",invalid");
        line += buf;
        ++count;
    }
    VRCR_LOG("devices (%d): %s", count, count ? line.c_str() : "none");
}

const char* DeviceClassName(int32_t deviceClass) noexcept
{
    switch (deviceClass) {
    case vr::TrackedDeviceClass_HMD: return "hmd";
    case vr::TrackedDeviceClass_Controller: return "controller";
    case vr::TrackedDeviceClass_GenericTracker: return "tracker";
    case vr::TrackedDeviceClass_TrackingReference: return "reference";
    case vr::TrackedDeviceClass_DisplayRedirect: return "display_redirect";
    default: return "invalid";
    }
}

const char* RoleName(int32_t role) noexcept
{
    switch (role) {
    case vr::TrackedControllerRole_LeftHand: return "left";
    case vr::TrackedControllerRole_RightHand: return "right";
    case vr::TrackedControllerRole_OptOut: return "optout";
    case vr::TrackedControllerRole_Treadmill: return "treadmill";
    case vr::TrackedControllerRole_Stylus: return "stylus";
    default: return "-";
    }
}

} // namespace vrcr::device_map
