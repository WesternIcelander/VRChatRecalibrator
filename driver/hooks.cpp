#include "hooks.h"

#include <windows.h>

#include <MinHook.h>
#include <openvr_driver.h>

#include <cstring>
#include <mutex>
#include <utility>

#include "log.h"
#include "pose_state.h"
#include "replay.h"

namespace vrcr::hooks {

// ---------------------------------------------------------------------------
// Vtable index probe

namespace detail {
namespace {

template <int I>
void ProbeSlot() noexcept
{
    ProbeResult() = I;
}

template <int... I>
const void* const* MakeProbeTable(std::integer_sequence<int, I...>) noexcept
{
    static const void* const table[] = {reinterpret_cast<const void*>(&ProbeSlot<I>)...};
    return table;
}

} // namespace

const void* const* ProbeVtable() noexcept
{
    return MakeProbeTable(std::make_integer_sequence<int, kProbeSlots>{});
}

int& ProbeResult() noexcept
{
    thread_local int result = -1;
    return result;
}

} // namespace detail

void* VtableEntry(void* object, int index) noexcept
{
    if (!object || index < 0) {
        return nullptr;
    }
    void** vtable = *static_cast<void***>(object);
    return vtable ? vtable[index] : nullptr;
}

// ---------------------------------------------------------------------------
// Generic hook registry

namespace {

struct InstalledHook {
    void* target;
    std::string name;
};

std::mutex g_mutex; // guards everything below (not used by detours)
std::vector<InstalledHook> g_hooks;
Status g_status;

std::string ModuleOf(const void* address)
{
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(address), &module)) {
        return "?";
    }
    char path[MAX_PATH] = {};
    GetModuleFileNameA(module, path, MAX_PATH);
    const char* slash = std::strrchr(path, '\\');
    return slash ? slash + 1 : path;
}

// Logs where a hook target lives and whether its first instruction is
// already a jump (another hook, e.g. Space Calibrator's, may be installed).
void LogTarget(const char* name, void* target)
{
    const auto* code = static_cast<const unsigned char*>(target);
    unsigned char b[6] = {};
    std::memcpy(b, code, sizeof b);
    const bool jump = b[0] == 0xE9 || (b[0] == 0xFF && b[1] == 0x25) || (b[0] == 0x48 && b[1] == 0xFF && b[2] == 0x25);
    VRCR_LOG("hook target %s at %p in %s, first bytes %02X %02X %02X %02X %02X %02X%s", name, target,
             ModuleOf(target).c_str(), b[0], b[1], b[2], b[3], b[4], b[5],
             jump ? " (starts with a jump: hooked by someone else, or an incremental-link thunk)" : "");
}

} // namespace

bool IsHooked(void* target)
{
    std::lock_guard lock(g_mutex);
    for (const auto& h : g_hooks) {
        if (h.target == target) {
            return true;
        }
    }
    return false;
}

namespace {

// Caller holds g_mutex.
bool HookFunctionLocked(void* target, void* detour, void** original, const char* name)
{
    if (!target) {
        VRCR_LOG("hook %s: no target address", name);
        return false;
    }
    LogTarget(name, target);
    MH_STATUS st = MH_CreateHook(target, detour, original);
    if (st != MH_OK) {
        VRCR_LOG("hook %s: MH_CreateHook failed: %s", name, MH_StatusToString(st));
        g_status.error = std::string("MH_CreateHook ") + name + ": " + MH_StatusToString(st);
        return false;
    }
    st = MH_EnableHook(target);
    if (st != MH_OK) {
        VRCR_LOG("hook %s: MH_EnableHook failed: %s", name, MH_StatusToString(st));
        g_status.error = std::string("MH_EnableHook ") + name + ": " + MH_StatusToString(st);
        MH_RemoveHook(target);
        return false;
    }
    g_hooks.push_back({target, name});
    VRCR_LOG("hook %s: installed", name);
    return true;
}

} // namespace

bool HookFunction(void* target, void* detour, void** original, const char* name)
{
    std::lock_guard lock(g_mutex);
    if (!g_status.minhookInitialized) {
        VRCR_LOG("hook %s: MinHook not initialized", name);
        return false;
    }
    return HookFunctionLocked(target, detour, original, name);
}

// ---------------------------------------------------------------------------
// Detour bookkeeping

std::atomic<bool> g_enabled{false};
std::atomic<int> g_inFlight{0};

namespace {
thread_local int t_detourDepth = 0;
} // namespace

DetourGuard::DetourGuard() noexcept
{
    g_inFlight.fetch_add(1, std::memory_order_acq_rel);
    m_active = t_detourDepth == 0 && g_enabled.load(std::memory_order_acquire);
    ++t_detourDepth;
}

DetourGuard::~DetourGuard()
{
    --t_detourDepth;
    g_inFlight.fetch_sub(1, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// TrackedDevicePoseUpdated

namespace {

using PoseUpdatedFn = void (*)(vr::IVRServerDriverHost* self, uint32_t unWhichDevice,
                               const vr::DriverPose_t& newPose, uint32_t unPoseStructSize);

// One detour per distinct hooked function (each needs its own trampoline).
constexpr int kMaxPoseHooks = 4;
PoseUpdatedFn g_poseOriginal[kMaxPoseHooks] = {};
std::atomic<unsigned long long> g_poseCalls{0};

template <int N>
void DetourTrackedDevicePoseUpdated(vr::IVRServerDriverHost* self, uint32_t unWhichDevice,
                                    const vr::DriverPose_t& newPose, uint32_t unPoseStructSize)
{
    DetourGuard guard;
    // While ACTIVE, snapshot devices get the replayed pose instead (7.1). The
    // real pose is always stored first. No allocation: `replayed` lives on
    // the stack and the replay table is immutable.
    vr::DriverPose_t replayed;
    const vr::DriverPose_t* submit = &newPose;
    if (guard.Active()) {
        try {
            g_poseCalls.fetch_add(1, std::memory_order_relaxed);
            pose_state::Store(unWhichDevice, newPose, unPoseStructSize, self);
            if (replay::Substitute(unWhichDevice, newPose, replayed)) {
                submit = &replayed;
            }
        } catch (...) {
            submit = &newPose;
        }
    }
    // A replayed pose is a full DriverPose_t; never claim more bytes than
    // the caller's struct size (vrserver interprets that many).
    const uint32_t size = submit == &newPose ? unPoseStructSize
                                             : (unPoseStructSize < sizeof replayed ? unPoseStructSize
                                                                                   : static_cast<uint32_t>(sizeof replayed));
    g_poseOriginal[N](self, unWhichDevice, *submit, size);
}

void* const kPoseDetours[kMaxPoseHooks] = {
    reinterpret_cast<void*>(&DetourTrackedDevicePoseUpdated<0>),
    reinterpret_cast<void*>(&DetourTrackedDevicePoseUpdated<1>),
    reinterpret_cast<void*>(&DetourTrackedDevicePoseUpdated<2>),
    reinterpret_cast<void*>(&DetourTrackedDevicePoseUpdated<3>),
};

// Host versions to hook, newest first. TrackedDeviceAdded and
// TrackedDevicePoseUpdated are the first two methods in all of them, so the
// index probed from the current header applies to the older versions too.
const char* const kHostVersions[] = {"IVRServerDriverHost_006", "IVRServerDriverHost_005"};

void InstallLocked()
{
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK) {
        VRCR_LOG("hooks: MH_Initialize failed: %s", MH_StatusToString(st));
        g_status.error = std::string("MH_Initialize: ") + MH_StatusToString(st);
        return;
    }
    g_status.minhookInitialized = true;

    const int index = VtableIndex<vr::IVRServerDriverHost>([](vr::IVRServerDriverHost* host) {
        vr::DriverPose_t pose{};
        host->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    });
    g_status.poseVtableIndex = index;
    VRCR_LOG("hooks: IVRServerDriverHost::TrackedDevicePoseUpdated is vtable index %d (header %s)", index,
             vr::IVRServerDriverHost_Version);
    if (index < 0) {
        g_status.error = "vtable index of TrackedDevicePoseUpdated not found";
        return;
    }

    std::vector<const char*> versions{vr::IVRServerDriverHost_Version};
    for (const char* v : kHostVersions) {
        if (std::strcmp(v, vr::IVRServerDriverHost_Version) != 0) {
            versions.push_back(v);
        }
    }

    vr::IVRDriverContext* context = vr::VRDriverContext();
    if (!context) {
        g_status.error = "no driver context";
        VRCR_LOG("hooks: no driver context");
        return;
    }

    int hooked = 0;
    for (const char* version : versions) {
        vr::EVRInitError err = vr::VRInitError_None;
        void* host = context->GetGenericInterface(version, &err);
        VRCR_LOG("hooks: GetGenericInterface(%s) -> %p, error %d", version, host, static_cast<int>(err));
        if (!host || err != vr::VRInitError_None) {
            continue;
        }
        void* target = VtableEntry(host, index);
        const std::string name = std::string(version) + "::TrackedDevicePoseUpdated";
        bool already = false;
        for (const auto& h : g_hooks) {
            if (h.target == target) {
                VRCR_LOG("hooks: %s at %p is the same function as %s (already hooked)", name.c_str(), target,
                         h.name.c_str());
                already = true;
            }
        }
        if (already) {
            g_status.poseHookVersions.push_back(version);
            continue;
        }
        if (hooked >= kMaxPoseHooks) {
            VRCR_LOG("hooks: %s skipped (too many distinct functions)", name.c_str());
            continue;
        }
        if (HookFunctionLocked(target, kPoseDetours[hooked], reinterpret_cast<void**>(&g_poseOriginal[hooked]),
                               name.c_str())) {
            ++hooked;
            g_status.poseHookVersions.push_back(version);
        }
    }

    if (hooked == 0) {
        if (g_status.error.empty()) {
            g_status.error = "no IVRServerDriverHost version could be hooked";
        }
        VRCR_LOG("hooks: pose hook NOT active: %s", g_status.error.c_str());
        return;
    }
    g_status.poseHookActive = true;
}

} // namespace

bool Install() noexcept
{
    try {
        std::lock_guard lock(g_mutex);
        if (g_status.minhookInitialized) {
            return g_status.poseHookActive;
        }
        g_poseCalls.store(0, std::memory_order_relaxed);
        InstallLocked();
        g_enabled.store(g_status.poseHookActive, std::memory_order_release);
        if (g_status.poseHookActive) {
            std::string versions;
            for (const auto& v : g_status.poseHookVersions) {
                versions += (versions.empty() ? "" : ", ") + v;
            }
            VRCR_LOG("hooks: pose hook active (%s)", versions.c_str());
        }
        return g_status.poseHookActive;
    } catch (...) {
        VRCR_LOG("hooks: exception during install, hooks disabled");
        g_enabled.store(false);
        return false;
    }
}

void Uninstall() noexcept
{
    try {
        std::lock_guard lock(g_mutex);
        g_enabled.store(false, std::memory_order_release);
        if (!g_status.minhookInitialized) {
            return;
        }
        MH_STATUS st = MH_DisableHook(MH_ALL_HOOKS);
        if (st != MH_OK && st != MH_ERROR_DISABLED) {
            VRCR_LOG("hooks: MH_DisableHook failed: %s", MH_StatusToString(st));
        }
        // New calls now go straight to the original; wait for detours still
        // running (they return into our code, which must stay loaded).
        for (int i = 0; i < 500 && g_inFlight.load(std::memory_order_acquire) > 0; ++i) {
            Sleep(1);
        }
        if (const int n = g_inFlight.load(); n > 0) {
            VRCR_LOG("hooks: %d detour call(s) still running at uninstall", n);
        }
        for (const auto& h : g_hooks) {
            st = MH_RemoveHook(h.target);
            if (st != MH_OK) {
                VRCR_LOG("hooks: MH_RemoveHook %s failed: %s", h.name.c_str(), MH_StatusToString(st));
            }
        }
        g_hooks.clear();
        st = MH_Uninitialize();
        if (st != MH_OK) {
            VRCR_LOG("hooks: MH_Uninitialize failed: %s", MH_StatusToString(st));
        }
        VRCR_LOG("hooks: removed (%llu pose calls seen)", g_poseCalls.load());
        g_status = Status{};
    } catch (...) {
        VRCR_LOG("hooks: exception during uninstall");
    }
}

Status GetStatus()
{
    std::lock_guard lock(g_mutex);
    return g_status;
}

bool PoseHookActive() noexcept
{
    return g_enabled.load(std::memory_order_acquire);
}

unsigned long long PoseCallCount() noexcept
{
    return g_poseCalls.load(std::memory_order_relaxed);
}

void SubmitPoseUnprocessed(vr::IVRServerDriverHost* host, uint32_t index, const vr::DriverPose_t& pose) noexcept
{
    if (!host) {
        return;
    }
    // Depth > 0 makes every DetourGuard on this thread inactive.
    ++t_detourDepth;
    try {
        host->TrackedDevicePoseUpdated(index, pose, sizeof pose);
    } catch (...) {
    }
    --t_detourDepth;
}

bool WaitForDetours(int maxMs) noexcept
{
    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(maxMs < 0 ? 0 : maxMs);
    while (g_inFlight.load(std::memory_order_acquire) > 0) {
        if (GetTickCount64() >= deadline) {
            return false;
        }
        SwitchToThread();
    }
    return true;
}

} // namespace vrcr::hooks
