// TEST ONLY, never shipped: a stand-in for OpenVR Space Calibrator's driver
// (01spacecalibrator), to test how vrchatrecal's pose hook coexists with
// another hook on IVRServerDriverHost::TrackedDevicePoseUpdated (steps 9.1/9.2).
//
// It hooks exactly the way Space Calibrator does (hyblocker fork,
// src/driver/interface_hook_injector.cpp; pushrax's original is the same):
// in Init, MinHook on IVRDriverContext::GetGenericInterface (vtable slot 0 of
// its own context, i.e. the function body shared by every driver's context);
// that detour hooks TrackedDevicePoseUpdated (vtable slot 1) with MinHook the
// first time any driver asks for IVRServerDriverHost_005/_006. Space
// Calibrator therefore hooks the pose function lazily, during the first
// GetGenericInterface call for the host made after its own Init (by itself or
// a driver loaded later). The default loadPriority 9999 is the one the
// hyblocker fork ships.
//
// Its pose detour applies a fixed calibration offset (yaw + translation, the
// way Space Calibrator applies its transform to qWorldFromDriverRotation /
// vecWorldFromDriverTranslation) to every GenericTracker, then calls the
// original. Cleanup removes its hooks with MH_RemoveHook + MH_Uninitialize,
// like Space Calibrator's DisableHooks (which restores the bytes it saved).
//
// Settings (driver_testhook): pose_hook_delay_ms (0: trigger the lazy hook
// from Init by asking for the host interface itself, like a driver loaded
// right after it; > 0: from RunFrame after that delay, simulating a driver
// loaded later), lazy_hook (default true; false: no GetGenericInterface hook,
// the pose function is hooked directly when the delay has passed, so it can
// be hooked over vrchatrecal's even when testhook loaded first),
// offset_yaw_deg, offset_x/_y/_z, log_path (own log file).
#include <windows.h>

#include <MinHook.h>
#include <openvr_driver.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#define HMD_DLL_EXPORT extern "C" __declspec(dllexport)

namespace {

constexpr const char* kSection = "driver_testhook";
constexpr uint32_t kMaxDevices = 64;

std::mutex g_logMutex;
std::string g_logPath;

void Log(const char* fmt, ...)
{
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (vr::IVRDriverLog* l = vr::VRDriverLog()) {
        l->Log((std::string("testhook: ") + msg + "\n").c_str());
    }
    std::lock_guard lock(g_logMutex);
    if (g_logPath.empty()) {
        return;
    }
    if (FILE* f = std::fopen(g_logPath.c_str(), "a")) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        std::fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d.%03d %s\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
                     t.wSecond, t.wMilliseconds, msg);
        std::fclose(f);
    }
}

std::string Bytes(const void* p)
{
    const auto* b = static_cast<const unsigned char*>(p);
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02X %02X %02X %02X %02X %02X", b[0], b[1], b[2], b[3], b[4], b[5]);
    return buf;
}

// Calibration offset (world = R * driverWorld + T), applied to trackers.
struct Offset {
    double qw = 1, qx = 0, qy = 0, qz = 0; // yaw quaternion
    double t[3] = {};
};
Offset g_offset;
std::atomic<bool> g_apply[kMaxDevices];

void QuatMul(const double a[4], const double b[4], double out[4])
{
    out[0] = a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3];
    out[1] = a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2];
    out[2] = a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1];
    out[3] = a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0];
}

void Rotate(const double q[4], const double v[3], double out[3])
{
    const double p[4] = {0, v[0], v[1], v[2]};
    const double c[4] = {q[0], -q[1], -q[2], -q[3]};
    double t[4], r[4];
    QuatMul(q, p, t);
    QuatMul(t, c, r);
    out[0] = r[1];
    out[1] = r[2];
    out[2] = r[3];
}

void ApplyOffset(vr::DriverPose_t& pose)
{
    const double r[4] = {g_offset.qw, g_offset.qx, g_offset.qy, g_offset.qz};
    const double q[4] = {pose.qWorldFromDriverRotation.w, pose.qWorldFromDriverRotation.x,
                         pose.qWorldFromDriverRotation.y, pose.qWorldFromDriverRotation.z};
    double nq[4];
    QuatMul(r, q, nq);
    pose.qWorldFromDriverRotation = {nq[0], nq[1], nq[2], nq[3]};
    double nt[3];
    Rotate(r, pose.vecWorldFromDriverTranslation, nt);
    for (int i = 0; i < 3; ++i) {
        pose.vecWorldFromDriverTranslation[i] = nt[i] + g_offset.t[i];
    }
}

// --- hooks (Space Calibrator's scheme) -----------------------------------------

using GetGenericInterfaceFn = void* (*)(vr::IVRDriverContext*, const char*, vr::EVRInitError*);
using PoseUpdatedFn = void (*)(vr::IVRServerDriverHost*, uint32_t, const vr::DriverPose_t&, uint32_t);

void* g_ggiTarget = nullptr;
GetGenericInterfaceFn g_ggiOriginal = nullptr;
void* g_poseTarget[2] = {};
PoseUpdatedFn g_poseOriginal[2] = {};
std::atomic<bool> g_poseHooked[2];
std::atomic<unsigned long long> g_poseCalls{0};
bool g_minhook = false;

template <int N>
void DetourPose(vr::IVRServerDriverHost* self, uint32_t index, const vr::DriverPose_t& newPose, uint32_t size)
{
    g_poseCalls.fetch_add(1, std::memory_order_relaxed);
    if (size == sizeof(vr::DriverPose_t) && index < kMaxDevices && g_apply[index].load(std::memory_order_relaxed)) {
        vr::DriverPose_t pose = newPose;
        ApplyOffset(pose);
        g_poseOriginal[N](self, index, pose, size);
        return;
    }
    g_poseOriginal[N](self, index, newPose, size);
}

void HookPose(int n, void* host, const char* version)
{
    if (!host || g_poseHooked[n].exchange(true)) {
        return;
    }
    void** vtable = *static_cast<void***>(host);
    void* target = vtable[1];
    const std::string before = Bytes(target);
    void* detour = n == 0 ? reinterpret_cast<void*>(&DetourPose<0>) : reinterpret_cast<void*>(&DetourPose<1>);
    MH_STATUS st = MH_CreateHook(target, detour, reinterpret_cast<void**>(&g_poseOriginal[n]));
    if (st == MH_OK) {
        st = MH_EnableHook(target);
        if (st != MH_OK) {
            MH_RemoveHook(target);
        }
    }
    if (st != MH_OK) {
        Log("pose hook %s::TrackedDevicePoseUpdated at %p FAILED: %s", version, target, MH_StatusToString(st));
        return;
    }
    g_poseTarget[n] = target;
    Log("pose hook installed: %s::TrackedDevicePoseUpdated at %p, first bytes before %s, after %s", version, target,
        before.c_str(), Bytes(target).c_str());
}

void* DetourGetGenericInterface(vr::IVRDriverContext* self, const char* version, vr::EVRInitError* err)
{
    void* iface = g_ggiOriginal(self, version, err);
    if (version && iface) {
        if (std::strcmp(version, "IVRServerDriverHost_005") == 0) {
            HookPose(1, iface, version);
        } else if (std::strcmp(version, "IVRServerDriverHost_006") == 0) {
            HookPose(0, iface, version);
        }
    }
    return iface;
}

double SettingFloat(const char* key, double def)
{
    vr::EVRSettingsError e = vr::VRSettingsError_None;
    const float v = vr::VRSettings()->GetFloat(kSection, key, &e);
    return e == vr::VRSettingsError_None ? v : def;
}

class Provider final : public vr::IServerTrackedDeviceProvider {
public:
    vr::EVRInitError Init(vr::IVRDriverContext* context) override
    {
        VR_INIT_SERVER_DRIVER_CONTEXT(context);
        char buf[1024] = {};
        vr::EVRSettingsError e = vr::VRSettingsError_None;
        vr::VRSettings()->GetString(kSection, "log_path", buf, sizeof buf, &e);
        {
            std::lock_guard lock(g_logMutex);
            g_logPath = e == vr::VRSettingsError_None ? buf : "";
        }
        e = vr::VRSettingsError_None;
        const int32_t delay = vr::VRSettings()->GetInt32(kSection, "pose_hook_delay_ms", &e);
        m_delayMs = e == vr::VRSettingsError_None ? delay : 0;
        e = vr::VRSettingsError_None;
        const bool lazy = vr::VRSettings()->GetBool(kSection, "lazy_hook", &e);
        m_lazy = e != vr::VRSettingsError_None || lazy;
        const double yaw = SettingFloat("offset_yaw_deg", 30.0) * 3.14159265358979323846 / 180.0;
        g_offset.qw = std::cos(yaw / 2);
        g_offset.qy = std::sin(yaw / 2);
        g_offset.t[0] = SettingFloat("offset_x", 0.4);
        g_offset.t[1] = SettingFloat("offset_y", 0.0);
        g_offset.t[2] = SettingFloat("offset_z", -0.25);
        for (auto& a : g_apply) {
            a.store(false);
        }
        Log("loaded (pid %lu), offset yaw %.1f deg, translation (%.3f, %.3f, %.3f), pose hook delay %d ms",
            GetCurrentProcessId(), yaw * 180.0 / 3.14159265358979323846, g_offset.t[0], g_offset.t[1], g_offset.t[2],
            m_delayMs);

        const MH_STATUS st = MH_Initialize();
        if (st != MH_OK) {
            Log("MH_Initialize failed: %s", MH_StatusToString(st));
            return vr::VRInitError_None;
        }
        g_minhook = true;
        m_startTick = GetTickCount64();
        if (!m_lazy) {
            Log("lazy_hook false: no GetGenericInterface hook; the pose hook is installed directly after %d ms", m_delayMs);
            if (m_delayMs <= 0) {
                TriggerLazyHook();
            }
            return vr::VRInitError_None;
        }
        g_ggiTarget = (*reinterpret_cast<void***>(context))[0];
        if (MH_CreateHook(g_ggiTarget, reinterpret_cast<void*>(&DetourGetGenericInterface),
                          reinterpret_cast<void**>(&g_ggiOriginal)) != MH_OK ||
            MH_EnableHook(g_ggiTarget) != MH_OK) {
            Log("GetGenericInterface hook FAILED");
            return vr::VRInitError_None;
        }
        Log("GetGenericInterface hooked at %p", g_ggiTarget);
        m_startTick = GetTickCount64();
        if (m_delayMs <= 0) {
            TriggerLazyHook();
        }
        return vr::VRInitError_None;
    }

    void Cleanup() override
    {
        Log("cleanup: %llu pose calls seen; removing hooks", g_poseCalls.load());
        if (g_minhook) {
            for (void* t : g_poseTarget) {
                if (t) {
                    Log("removing pose hook at %p (first bytes now %s)", t, Bytes(t).c_str());
                    MH_RemoveHook(t);
                }
            }
            if (g_ggiTarget) {
                MH_RemoveHook(g_ggiTarget);
            }
            MH_Uninitialize();
            g_minhook = false;
        }
        Log("cleanup done");
        VR_CLEANUP_SERVER_DRIVER_CONTEXT();
    }

    const char* const* GetInterfaceVersions() override { return vr::k_InterfaceVersions; }

    void RunFrame() override
    {
        if (m_delayMs > 0 && !m_triggered && GetTickCount64() - m_startTick >= static_cast<ULONGLONG>(m_delayMs)) {
            TriggerLazyHook();
        }
        // Which indexes are trackers (read here, not in the detour).
        const ULONGLONG now = GetTickCount64();
        if (now - m_lastClassScan >= 500) {
            m_lastClassScan = now;
            vr::CVRPropertyHelpers* props = vr::VRProperties();
            for (uint32_t i = 0; i < kMaxDevices && props; ++i) {
                const vr::PropertyContainerHandle_t c = props->TrackedDeviceToPropertyContainer(i);
                vr::ETrackedPropertyError pe = vr::TrackedProp_Success;
                const int32_t cls = c == vr::k_ulInvalidPropertyContainer
                                        ? 0
                                        : props->GetInt32Property(c, vr::Prop_DeviceClass_Int32, &pe);
                const bool tracker = pe == vr::TrackedProp_Success && cls == vr::TrackedDeviceClass_GenericTracker;
                if (g_apply[i].exchange(tracker) != tracker && tracker) {
                    Log("offset applied to tracker index %u", i);
                }
            }
        }
    }

    bool ShouldBlockStandbyMode() override { return false; }
    void EnterStandby() override {}
    void LeaveStandby() override {}

private:
    // What a driver loaded after Space Calibrator does in its Init: ask for
    // the host interface (through the hooked GetGenericInterface).
    void TriggerLazyHook()
    {
        m_triggered = true;
        vr::EVRInitError err = vr::VRInitError_None;
        void* host = vr::VRDriverContext()->GetGenericInterface("IVRServerDriverHost_006", &err);
        if (!m_lazy) {
            HookPose(0, host, "IVRServerDriverHost_006");
        }
        Log("asked for IVRServerDriverHost_006 -> %p (error %d)", host, static_cast<int>(err));
    }

    int32_t m_delayMs = 0;
    bool m_lazy = true;
    bool m_triggered = false;
    ULONGLONG m_startTick = 0;
    ULONGLONG m_lastClassScan = 0;
};

Provider g_provider;

} // namespace

HMD_DLL_EXPORT void* HmdDriverFactory(const char* name, int* returnCode)
{
    if (std::strcmp(name, vr::IServerTrackedDeviceProvider_Version) == 0) {
        return &g_provider;
    }
    if (returnCode) {
        *returnCode = vr::VRInitError_Init_InterfaceNotFound;
    }
    return nullptr;
}
