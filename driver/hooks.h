// MinHook-based hooks on SteamVR's driver host interfaces.
//
// How it works (same idea as OpenVR Space Calibrator's InterfaceHookInjector):
// vrserver gives every driver its own IVRDriverContext, and
// GetGenericInterface("IVRServerDriverHost_00x") returns a host object that
// belongs to vrserver. The host objects handed to the different drivers are
// instances of the same vrserver class, so they share one vtable and one
// function body per method. We read the address of TrackedDevicePoseUpdated
// from the vtable of *our* host object and patch that function's code with
// MinHook (not the vtable slot). Every driver's pose submissions then run
// through our detour, whichever host object they call it on.
//
// Failure policy: every failure is logged and leaves the feature disabled;
// vrserver must never crash because of us.
#pragma once

#include <openvr_driver.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace vrcr::hooks {

// ---------------------------------------------------------------------------
// Generic helpers (also used for the IVRDriverInput hooks of step 8.1).

namespace detail {
constexpr int kProbeSlots = 128;
// A fake vtable whose slot i records i in ProbeResult() when called.
const void* const* ProbeVtable() noexcept;
int& ProbeResult() noexcept;
} // namespace detail

// Index of the virtual function that `call(Iface*)` invokes, determined by
// calling it on a fake object whose vtable slots record their index. So the
// result follows the declaration order of the header exactly. -1 if the call
// didn't reach a virtual function. x64 only: the probe slots ignore their
// arguments and return nothing (fine with the x64 calling convention as long
// as the call's result isn't used and no struct is returned by value).
template <class Iface, class Call>
int VtableIndex(Call&& call)
{
    static_assert(sizeof(void*) == 8, "x64 only");
    struct FakeObject {
        const void* const* vptr;
    } fake{detail::ProbeVtable()};
    detail::ProbeResult() = -1;
    Iface* volatile object = reinterpret_cast<Iface*>(&fake);
    call(object);
    return detail::ProbeResult();
}

// Address stored in slot `index` of the vtable of interface object `object`.
void* VtableEntry(void* object, int index) noexcept;

// Creates and enables a MinHook hook on `target`. `*original` receives the
// trampoline to call the original function. Requires Install() to have
// initialized MinHook. Logs and returns false on failure (hook not created).
bool HookFunction(void* target, void* detour, void** original, const char* name);

// True if HookFunction() already hooked `target` (e.g. two interface versions
// sharing one implementation).
bool IsHooked(void* target);

// ---------------------------------------------------------------------------
// Detour bookkeeping. Every detour body starts with a DetourGuard:
//
//   DetourGuard guard;
//   if (guard.Active()) { try { ...our logic... } catch (...) {} }
//   return original(...);
//
// It counts calls in flight (Uninstall waits for them before unloading) and
// is Active() only while hooks are enabled and the detour isn't re-entered on
// the same thread (e.g. a _005 host forwarding into the hooked _006 function).

extern std::atomic<bool> g_enabled;
extern std::atomic<int> g_inFlight;

class DetourGuard {
public:
    DetourGuard() noexcept;
    ~DetourGuard();
    DetourGuard(const DetourGuard&) = delete;
    DetourGuard& operator=(const DetourGuard&) = delete;
    bool Active() const noexcept { return m_active; }

private:
    bool m_active;
};

// ---------------------------------------------------------------------------
// The pose hook.

struct Status {
    bool minhookInitialized = false;
    bool poseHookActive = false;           // TrackedDevicePoseUpdated hooked and enabled
    int poseVtableIndex = -1;              // index of TrackedDevicePoseUpdated in IVRServerDriverHost
    std::vector<std::string> poseHookVersions; // host versions whose function is hooked
    std::string error;                     // last failure, empty if none

    // Hook chain on TrackedDevicePoseUpdated (9.1). With MinHook chaining the
    // hook installed last runs first. `hookedBefore`: modules whose hook was
    // already on the function when ours was installed, so they run *after*
    // ours and see (and may change) our replayed poses, e.g. Space
    // Calibrator's 01spacecalibrator. `hookedAfter`: modules that hooked over
    // ours later; they run before ours (good: we get their result and our
    // replayed pose goes straight to vrserver).
    std::vector<std::string> hookedBefore;
    std::vector<std::string> hookedAfter;
    // "only", "innermost" (others run before ours), "outermost" (others run
    // after ours), "middle", or "" when the pose hook is not active.
    std::string order;
    std::string warning;                   // set when another hook runs after ours, or ours was removed
};

// Initializes MinHook and hooks IVRServerDriverHost::TrackedDevicePoseUpdated
// for every host version vrserver provides (current header version first,
// then older ones). Call from Init after VR_INIT_SERVER_DRIVER_CONTEXT.
// Returns true if the pose hook is active. Never throws.
bool Install() noexcept;

// Disables and removes all hooks, waits briefly for detours still running,
// uninitializes MinHook. Call from Cleanup. Safe to call if Install failed.
void Uninstall() noexcept;

// Test-only fault injection (9.3), from the setting
// driver_vrchatrecal.debug_hook_failure: "interface_version" (only a bogus
// IVRServerDriverHost / IVRDriverInput version is asked for), "create_hook"
// (MH_CreateHook reported as failed), "minhook_init" (MH_Initialize failed).
// Call before Install(). Returns false for an unknown mode (ignored).
enum class DebugFailure { None, InterfaceVersion, CreateHook, MinHookInit };
bool SetDebugFailure(const std::string& mode);
DebugFailure GetDebugFailure() noexcept;

Status GetStatus();
bool PoseHookActive() noexcept;

// RunFrame thread, about once a second: compares the first bytes of every
// hooked function with the jump MinHook wrote for us. A different jump means
// another module hooked over ours (logged once per module, recorded in
// Status::hookedAfter); no jump means our patch was removed by someone.
void CheckChain() noexcept;

// Analysis of a function prologue (exposed for logging and tests).
struct JumpInfo {
    bool jump = false;           // starts with a jmp (E9, EB, FF 25, 48 FF 25)
    const void* final = nullptr; // where the jump chain ends (first non-jump code)
    std::string module;          // module containing `final` ("" if none, e.g. a MinHook relay)
};
JumpInfo AnalyzeJump(const void* code) noexcept;

// True if `code` is a shim that only forwards the call into another object's
// vtable (mov rcx,[rcx+8]; mov rax,[rcx]; jmp [rax+N]). vrserver's older
// interface versions are such shims around the newest one, and the linker
// folds identical shims of different interfaces into one function (seen:
// IVRServerDriverHost_005::TrackedDevicePoseUpdated is the same code as
// IVRDriverInput_004::UpdateBooleanComponent), so they must not be hooked: the
// detour would also get other interfaces' calls with other arguments.
bool IsForwardingThunk(const void* code) noexcept;

// Whether an older interface version's function (a newer version is already
// hooked) should be hooked too: not if it is a forwarding thunk, and not if
// another module has already hooked it (its original code can't be checked,
// and it is most likely such a thunk). `why` gets the reason.
bool OlderVersionHookable(const void* code, std::string* why);

// Number of TrackedDevicePoseUpdated calls seen by the detour since Install.
unsigned long long PoseCallCount() noexcept;

// Submits a pose for `index` on `host` (the device driver's host object, see
// pose_state::HostOf) without our processing, as if our detour had passed it
// on: through our trampoline when the host's TrackedDevicePoseUpdated is a
// function we hooked (hooks installed after ours, which run before ours, e.g.
// Space Calibrator's, don't see it; hooks installed before ours do), else a
// normal call with the detour depth raised (the detour skips it). So the pose
// is neither stored in pose_state nor substituted. Used by replay
// re-submission (7.2). Works with and without installed hooks. Never throws.
void SubmitPoseUnprocessed(vr::IVRServerDriverHost* host, uint32_t index, const vr::DriverPose_t& pose) noexcept;

// Pass-through overhead of the pose detour (9.4): time from entering the
// detour to calling the original (guard, pose store, replay check), measured
// with the TSC (calibrated against QueryPerformanceCounter over the window).
// TakeOverhead returns the numbers since the previous call and resets them
// (RunFrame thread; the first call only starts the window).
struct Overhead {
    uint64_t calls = 0;
    double seconds = 0; // window length
    double meanNs = 0;
    double maxNs = 0;
    double tscGhz = 0;  // TSC ticks per ns
};
Overhead TakeOverhead() noexcept;

// Waits up to `maxMs` until no detour is running (any thread). Returns true if
// none was. RunFrame thread (never from a detour).
bool WaitForDetours(int maxMs) noexcept;

} // namespace vrcr::hooks
