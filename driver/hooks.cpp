#include "hooks.h"

#include <windows.h>

#include <intrin.h>

#include <MinHook.h>
#include <openvr_driver.h>

#include <cstdio>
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

constexpr size_t kPrologueBytes = 16;

struct InstalledHook {
    void* target = nullptr;
    std::string name;
    bool pose = false;                       // a TrackedDevicePoseUpdated hook
    unsigned char ours[kPrologueBytes] = {}; // prologue right after our MH_EnableHook
    unsigned char seen[kPrologueBytes] = {}; // prologue at the last CheckChain
    std::string hookedBefore;                // foreign hook present when ours was installed
    std::vector<std::string> hookedAfter;    // modules that hooked over ours
    bool removed = false;                    // our jump is gone (no jump at all any more)
};

std::mutex g_mutex; // guards everything below (not used by detours)
std::vector<InstalledHook> g_hooks;
Status g_status;
ULONGLONG g_lastChainCheck = 0;
// Set when Uninstall had to leave hooks in place (another hook chained over
// ours): MinHook stays initialized and the DLL is pinned.
bool g_leftInstalled = false;
DebugFailure g_debugFailure = DebugFailure::None; // fault injection for tests (9.3)

bool Readable(const void* p, size_t n) noexcept
{
    MEMORY_BASIC_INFORMATION mbi{};
    if (!p || VirtualQuery(p, &mbi, sizeof mbi) != sizeof mbi || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
        return false;
    }
    const auto start = reinterpret_cast<uintptr_t>(p);
    const auto end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return start + n <= end;
}

std::string ModuleName(const void* address)
{
    HMODULE module = nullptr;
    if (!address ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(address), &module)) {
        return {};
    }
    char path[MAX_PATH] = {};
    GetModuleFileNameA(module, path, MAX_PATH);
    const char* slash = std::strrchr(path, '\\');
    return slash ? slash + 1 : path;
}

std::string ModuleOf(const void* address)
{
    std::string m = ModuleName(address);
    return m.empty() ? std::string("?") : m;
}

const std::string& OurModule()
{
    static const std::string name = ModuleName(reinterpret_cast<const void*>(&AnalyzeJump));
    return name;
}

// Destination of the jump instruction at `c`, or nullptr if it isn't one.
const unsigned char* JumpDest(const unsigned char* c) noexcept
{
    if (!Readable(c, 2)) {
        return nullptr;
    }
    if (c[0] == 0xEB) {
        return c + 2 + static_cast<int8_t>(c[1]);
    }
    if (c[0] == 0xE9 && Readable(c, 5)) {
        int32_t d;
        std::memcpy(&d, c + 1, 4);
        return c + 5 + d;
    }
    const size_t o = (c[0] == 0x48 && Readable(c, 3) && c[1] == 0xFF && c[2] == 0x25) ? 1 : 0;
    if (Readable(c, o + 6) && c[o] == 0xFF && c[o + 1] == 0x25) {
        int32_t d;
        std::memcpy(&d, c + o + 2, 4);
        const unsigned char* slot = c + o + 6 + d;
        if (!Readable(slot, 8)) {
            return nullptr;
        }
        const unsigned char* t;
        std::memcpy(&t, slot, 8);
        return t;
    }
    return nullptr;
}

std::string BytesText(const void* code)
{
    if (!Readable(code, 16)) {
        return "(unreadable)";
    }
    const auto* b = static_cast<const unsigned char*>(code);
    std::string out;
    char buf[4];
    for (int i = 0; i < 16; ++i) {
        std::snprintf(buf, sizeof buf, i ? " %02X" : "%02X", b[i]);
        out += buf;
    }
    return out;
}

// Name for the owner of a foreign hook: the module its jump chain ends in.
std::string HookOwner(const JumpInfo& j)
{
    if (!j.module.empty()) {
        return j.module;
    }
    char buf[48];
    std::snprintf(buf, sizeof buf, "unknown (code at %p)", j.final);
    return buf;
}

// Recomputes Status::hookedBefore/After/order/warning from the pose hooks.
// Caller holds g_mutex.
void UpdateChainStatusLocked()
{
    g_status.hookedBefore.clear();
    g_status.hookedAfter.clear();
    bool removed = false;
    auto add = [](std::vector<std::string>& list, const std::string& m) {
        for (const auto& x : list) {
            if (x == m) {
                return;
            }
        }
        list.push_back(m);
    };
    for (const auto& h : g_hooks) {
        if (!h.pose) {
            continue;
        }
        if (!h.hookedBefore.empty()) {
            add(g_status.hookedBefore, h.hookedBefore);
        }
        for (const auto& m : h.hookedAfter) {
            add(g_status.hookedAfter, m);
        }
        removed = removed || h.removed;
    }
    if (!g_status.poseHookActive) {
        g_status.order.clear();
    } else if (g_status.hookedBefore.empty()) {
        g_status.order = g_status.hookedAfter.empty() ? "only" : "innermost";
    } else {
        g_status.order = g_status.hookedAfter.empty() ? "outermost" : "middle";
    }
    g_status.warning.clear();
    if (!g_status.hookedBefore.empty()) {
        std::string list;
        for (const auto& m : g_status.hookedBefore) {
            list += (list.empty() ? "" : ", ") + m;
        }
        g_status.warning = "TrackedDevicePoseUpdated was already hooked by " + list +
                           " when vrchatrecal loaded, so that hook runs after ours and changes the replayed poses "
                           "(Space Calibrator would apply its offsets to the fake T-pose). Make vrchatrecal load "
                           "first: give driver_vrchatrecal a higher loadPriority than that driver.";
    }
    if (removed) {
        g_status.warning += std::string(g_status.warning.empty() ? "" : " ") +
                            "Our hook on TrackedDevicePoseUpdated was removed by another module.";
    }
}

// Caller holds g_mutex.
bool HookFunctionLocked(void* target, void* detour, void** original, const char* name, bool pose)
{
    if (!target) {
        VRCR_LOG("hook %s: no target address", name);
        return false;
    }
    // Is someone else's hook already there? (A jump that stays inside the
    // target's own module is an incremental-link thunk, not a hook.)
    const JumpInfo pre = AnalyzeJump(target);
    std::string before;
    if (pre.jump && pre.module != ModuleName(target)) {
        before = HookOwner(pre);
    }
    VRCR_LOG("hook target %s at %p in %s, first bytes %s%s%s", name, target, ModuleOf(target).c_str(),
             BytesText(target).c_str(), pre.jump ? ", jumps to code in " : "",
             pre.jump ? (pre.module.empty() ? "unknown memory" : pre.module.c_str()) : "");
    if (!before.empty()) {
        VRCR_LOG("hook %s: already hooked by %s; ours is installed over it, so ours runs FIRST and %s runs after "
                 "ours (it sees our output)",
                 name, before.c_str(), before.c_str());
    }
    MH_STATUS st = g_debugFailure == DebugFailure::CreateHook ? MH_ERROR_NOT_EXECUTABLE : MH_CreateHook(target, detour, original);
    if (g_debugFailure == DebugFailure::CreateHook) {
        VRCR_LOG("hook %s: MH_CreateHook failure forced by debug_hook_failure", name);
    }
    if (st != MH_OK) {
        VRCR_LOG("hook %s: MH_CreateHook failed: %s", name, MH_StatusToString(st));
        if (pose && g_status.error.empty()) {
            g_status.error = std::string("MH_CreateHook ") + name + ": " + MH_StatusToString(st);
        }
        return false;
    }
    st = MH_EnableHook(target);
    if (st != MH_OK) {
        VRCR_LOG("hook %s: MH_EnableHook failed: %s", name, MH_StatusToString(st));
        if (pose && g_status.error.empty()) {
            g_status.error = std::string("MH_EnableHook ") + name + ": " + MH_StatusToString(st);
        }
        MH_RemoveHook(target);
        return false;
    }
    InstalledHook h;
    h.target = target;
    h.name = name;
    h.pose = pose;
    h.hookedBefore = before;
    if (Readable(target, kPrologueBytes)) {
        std::memcpy(h.ours, target, kPrologueBytes);
    }
    std::memcpy(h.seen, h.ours, kPrologueBytes);
    g_hooks.push_back(std::move(h));
    VRCR_LOG("hook %s: installed", name);
    return true;
}

} // namespace


bool IsForwardingThunk(const void* code) noexcept
{
    // mov rcx, [rcx+disp8]          48 8B 49 xx
    // mov reg, [rcx]                (48|4C) 8B modrm  (mod 00, rm 001)
    // jmp [reg+disp]                [REX] FF modrm    (reg field 4, mod 00/01/10)
    if (!Readable(code, 16)) {
        return false;
    }
    const auto* b = static_cast<const unsigned char*>(code);
    if (b[0] != 0x48 || b[1] != 0x8B || b[2] != 0x49) {
        return false;
    }
    if ((b[4] != 0x48 && b[4] != 0x4C) || b[5] != 0x8B || (b[6] & 0xC7) != 0x01) {
        return false;
    }
    size_t i = 7;
    if (b[i] == 0x48 || b[i] == 0x49 || b[i] == 0x41) {
        ++i;
    }
    if (b[i] != 0xFF) {
        return false;
    }
    const unsigned char modrm = b[i + 1];
    return ((modrm >> 3) & 7) == 4 && (modrm >> 6) != 3;
}

bool OlderVersionHookable(const void* code, std::string* why)
{
    if (IsForwardingThunk(code)) {
        if (why) *why = "a forwarding thunk (first bytes " + BytesText(code) + ")";
        return false;
    }
    const JumpInfo j = AnalyzeJump(code);
    if (j.jump && j.module != ModuleName(code)) {
        if (why) *why = "already hooked by " + HookOwner(j) + ", so its code can't be checked for a forwarding thunk";
        return false;
    }
    return true;
}
JumpInfo AnalyzeJump(const void* code) noexcept
{
    JumpInfo info;
    try {
        const auto* c = static_cast<const unsigned char*>(code);
        const unsigned char* d = JumpDest(c);
        info.jump = d != nullptr;
        for (int hops = 0; d && hops < 8; ++hops) {
            c = d;
            d = JumpDest(c);
        }
        info.final = c;
        info.module = ModuleName(c);
    } catch (...) {
    }
    return info;
}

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

bool HookFunction(void* target, void* detour, void** original, const char* name)
{
    std::lock_guard lock(g_mutex);
    if (!g_status.minhookInitialized) {
        VRCR_LOG("hook %s: MinHook not initialized", name);
        return false;
    }
    return HookFunctionLocked(target, detour, original, name, false);
}

void CheckChain() noexcept
{
    try {
        std::lock_guard lock(g_mutex);
        const ULONGLONG now = GetTickCount64();
        if (now - g_lastChainCheck < 1000) {
            return;
        }
        g_lastChainCheck = now;
        bool changed = false;
        for (auto& h : g_hooks) {
            unsigned char cur[kPrologueBytes] = {};
            if (!Readable(h.target, kPrologueBytes)) {
                continue;
            }
            std::memcpy(cur, h.target, kPrologueBytes);
            if (std::memcmp(cur, h.seen, kPrologueBytes) == 0) {
                continue;
            }
            std::memcpy(h.seen, cur, kPrologueBytes);
            changed = true;
            if (std::memcmp(cur, h.ours, kPrologueBytes) == 0) {
                h.removed = false;
                VRCR_LOG("hook chain: %s starts with our jump again", h.name.c_str());
                continue;
            }
            const JumpInfo j = AnalyzeJump(h.target);
            if (!j.jump) {
                h.removed = true;
                VRCR_LOG("hook chain: %s no longer starts with a jump (first bytes %s): our hook was removed by "
                         "another module",
                         h.name.c_str(), BytesText(h.target).c_str());
                continue;
            }
            h.removed = false;
            if (j.module == OurModule()) {
                VRCR_LOG("hook chain: %s changed but still leads to our detour", h.name.c_str());
                continue;
            }
            const std::string owner = HookOwner(j);
            bool known = false;
            for (const auto& m : h.hookedAfter) {
                known = known || m == owner;
            }
            if (!known) {
                h.hookedAfter.push_back(owner);
            }
            VRCR_LOG("hook chain: %s was hooked over ours by %s (installed after ours): %s runs first, ours runs "
                     "after it%s",
                     h.name.c_str(), owner.c_str(), owner.c_str(),
                     h.pose && h.hookedBefore.empty() ? " and our replayed poses go straight to vrserver" : "");
        }
        if (changed) {
            const std::string before = g_status.order;
            UpdateChainStatusLocked();
            if (g_status.order != before) {
                VRCR_LOG("hooks: pose hook order now %s", g_status.order.c_str());
            }
        }
    } catch (...) {
    }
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
// Hooked function per detour (for SubmitPoseUnprocessed); RunFrame thread.
void* g_poseTargets[kMaxPoseHooks] = {};
int g_poseIndex = -1;
std::atomic<unsigned long long> g_poseCalls{0};
// Time spent in the pose detour before the original is called (TSC ticks),
// calls measured and the longest call since the last TakeOverhead (9.4).
std::atomic<uint64_t> g_overheadTicks{0};
std::atomic<uint64_t> g_overheadCalls{0};
std::atomic<uint64_t> g_overheadMax{0};
uint64_t g_overheadLastTsc = 0;
int64_t g_overheadLastQpc = 0;

template <int N>
void DetourTrackedDevicePoseUpdated(vr::IVRServerDriverHost* self, uint32_t unWhichDevice,
                                    const vr::DriverPose_t& newPose, uint32_t unPoseStructSize)
{
    const uint64_t t0 = __rdtsc(); // overhead measurement (9.4)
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
    if (guard.Active()) {
        const uint64_t dt = __rdtsc() - t0;
        g_overheadTicks.fetch_add(dt, std::memory_order_relaxed);
        g_overheadCalls.fetch_add(1, std::memory_order_relaxed);
        uint64_t m = g_overheadMax.load(std::memory_order_relaxed);
        while (dt > m && !g_overheadMax.compare_exchange_weak(m, dt, std::memory_order_relaxed)) {
        }
    }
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
    MH_STATUS st = g_debugFailure == DebugFailure::MinHookInit ? MH_ERROR_MEMORY_ALLOC : MH_Initialize();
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
    g_poseIndex = index;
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
    if (g_debugFailure == DebugFailure::InterfaceVersion) {
        VRCR_LOG("hooks: wrong interface version forced by debug_hook_failure");
        versions = {"IVRServerDriverHost_999"};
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
        std::string why;
        if (hooked > 0 && !OlderVersionHookable(target, &why)) {
            // An older version's shim forwards into the newer interface
            // object, whose hooked function then sees the call. The linker
            // folds identical shims, so this code is shared with other
            // interfaces' shims (seen: _005::TrackedDevicePoseUpdated ==
            // IVRDriverInput_004::UpdateBooleanComponent) and a detour here
            // would get calls with other arguments (hooks.h).
            VRCR_LOG("hooks: %s at %p is %s: not hooked (a shim's calls reach the hooked %s)", name.c_str(), target,
                     why.c_str(), g_status.poseHookVersions.front().c_str());
            g_status.poseHookVersions.push_back(version);
            continue;
        }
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
                               name.c_str(), true)) {
            g_poseTargets[hooked] = target;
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
    UpdateChainStatusLocked();
    VRCR_LOG("hooks: pose hook order: %s%s%s", g_status.order.c_str(), g_status.warning.empty() ? "" : ": ",
             g_status.warning.c_str());
}

} // namespace

bool Install() noexcept
{
    try {
        std::lock_guard lock(g_mutex);
        if (g_status.minhookInitialized) {
            return g_status.poseHookActive;
        }
        if (g_leftInstalled) {
            // Hooks of an earlier Init in this process are still in place.
            g_status.error = "hooks of an earlier session are still installed (another hook was chained over them)";
            VRCR_LOG("hooks: NOT installed: %s", g_status.error.c_str());
            return false;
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
        // A hook whose function no longer starts with our jump must not be
        // touched: MinHook would write back the bytes it saved, erasing the
        // jump of a hook installed over ours (e.g. Space Calibrator's) and
        // leaving that module's later restore pointing at our freed code. Such
        // hooks stay installed as pass-through (g_enabled is false) and the
        // DLL stays loaded for the rest of the vrserver process.
        std::vector<const InstalledHook*> remove, keep;
        for (const auto& h : g_hooks) {
            const bool ours = Readable(h.target, kPrologueBytes) && std::memcmp(h.target, h.ours, kPrologueBytes) == 0;
            (ours ? remove : keep).push_back(&h);
        }
        for (const InstalledHook* h : remove) {
            const MH_STATUS st = MH_DisableHook(h->target);
            if (st != MH_OK && st != MH_ERROR_DISABLED) {
                VRCR_LOG("hooks: MH_DisableHook %s failed: %s", h->name.c_str(), MH_StatusToString(st));
            }
        }
        // New calls now go straight to the original (or through our inactive
        // detours); wait for detours still running (they return into our
        // code, which must stay loaded).
        for (int i = 0; i < 500 && g_inFlight.load(std::memory_order_acquire) > 0; ++i) {
            Sleep(1);
        }
        if (const int n = g_inFlight.load(); n > 0) {
            VRCR_LOG("hooks: %d detour call(s) still running at uninstall", n);
        }
        for (const InstalledHook* h : remove) {
            const MH_STATUS st = MH_RemoveHook(h->target);
            if (st != MH_OK) {
                VRCR_LOG("hooks: MH_RemoveHook %s failed: %s", h->name.c_str(), MH_StatusToString(st));
            }
        }
        if (keep.empty()) {
            const MH_STATUS st = MH_Uninitialize();
            if (st != MH_OK) {
                VRCR_LOG("hooks: MH_Uninitialize failed: %s", MH_StatusToString(st));
            }
            VRCR_LOG("hooks: removed (%llu pose calls seen)", g_poseCalls.load());
        } else {
            std::string names;
            for (const InstalledHook* h : keep) {
                const JumpInfo j = AnalyzeJump(h->target);
                names += (names.empty() ? "" : ", ") + h->name + " (" +
                         (j.jump ? "hooked over by " + HookOwner(j) : std::string("patch replaced")) + ")";
            }
            HMODULE self = nullptr;
            const BOOL pinned = GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                                   reinterpret_cast<LPCWSTR>(&Uninstall), &self);
            g_leftInstalled = true;
            VRCR_LOG("hooks: removed %zu, left %zu installed as pass-through because another hook was installed over "
                     "ours: %s; DLL %s for the rest of the session (%llu pose calls seen)",
                     remove.size(), keep.size(), names.c_str(), pinned ? "pinned" : "could NOT be pinned",
                     g_poseCalls.load());
        }
        g_hooks.clear();
        g_status = Status{};
        g_status.minhookInitialized = false;
        for (auto& t : g_poseTargets) {
            t = nullptr;
        }
    } catch (...) {
        VRCR_LOG("hooks: exception during uninstall");
    }
}

bool SetDebugFailure(const std::string& mode)
{
    std::lock_guard lock(g_mutex);
    if (mode.empty()) {
        g_debugFailure = DebugFailure::None;
    } else if (mode == "interface_version") {
        g_debugFailure = DebugFailure::InterfaceVersion;
    } else if (mode == "create_hook") {
        g_debugFailure = DebugFailure::CreateHook;
    } else if (mode == "minhook_init") {
        g_debugFailure = DebugFailure::MinHookInit;
    } else {
        VRCR_LOG("hooks: unknown debug_hook_failure '%s' ignored", mode.c_str());
        return false;
    }
    VRCR_LOG("hooks: debug_hook_failure = %s: hook installation will fail on purpose", mode.c_str());
    return true;
}

DebugFailure GetDebugFailure() noexcept
{
    return g_debugFailure;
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
        // Through our trampoline when the host's function is one we hooked:
        // the pose then continues exactly where a substituted pose from our
        // detour would, i.e. hooks installed after ours (which run before
        // ours, e.g. Space Calibrator) don't see it and don't change it.
        PoseUpdatedFn direct = nullptr;
        if (void* fn = VtableEntry(host, g_poseIndex)) {
            for (int n = 0; n < kMaxPoseHooks; ++n) {
                if (g_poseTargets[n] == fn && g_poseOriginal[n]) {
                    direct = g_poseOriginal[n];
                }
            }
        }
        if (direct) {
            direct(host, index, pose, sizeof pose);
        } else {
            host->TrackedDevicePoseUpdated(index, pose, sizeof pose);
        }
    } catch (...) {
    }
    --t_detourDepth;
}

Overhead TakeOverhead() noexcept
{
    LARGE_INTEGER qpc, freq;
    QueryPerformanceCounter(&qpc);
    QueryPerformanceFrequency(&freq);
    const uint64_t tsc = __rdtsc();
    Overhead o;
    o.calls = g_overheadCalls.exchange(0, std::memory_order_relaxed);
    const uint64_t ticks = g_overheadTicks.exchange(0, std::memory_order_relaxed);
    const uint64_t maxTicks = g_overheadMax.exchange(0, std::memory_order_relaxed);
    if (g_overheadLastQpc != 0 && qpc.QuadPart > g_overheadLastQpc && tsc > g_overheadLastTsc) {
        o.seconds = static_cast<double>(qpc.QuadPart - g_overheadLastQpc) / static_cast<double>(freq.QuadPart);
        const double tscPerNs = static_cast<double>(tsc - g_overheadLastTsc) / (o.seconds * 1e9);
        if (tscPerNs > 0 && o.calls > 0) {
            o.meanNs = static_cast<double>(ticks) / static_cast<double>(o.calls) / tscPerNs;
            o.maxNs = static_cast<double>(maxTicks) / tscPerNs;
        }
        o.tscGhz = tscPerNs;
    }
    g_overheadLastTsc = tsc;
    g_overheadLastQpc = qpc.QuadPart;
    return o;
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
