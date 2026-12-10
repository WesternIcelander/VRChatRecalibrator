#include "trigger_watch.h"

#include <openvr_driver.h>

#include <array>
#include <cstring>

#include "device_map.h"
#include "hooks.h"
#include "log.h"
#include "pose_state.h"
#include "trigger_logic.h"
#include "trigger_state.h"

namespace vrcr::trigger_watch {
namespace {

// --- detours -------------------------------------------------------------------

using CreateBooleanFn = vr::EVRInputError (*)(vr::IVRDriverInput* self, vr::PropertyContainerHandle_t container,
                                              const char* name, vr::VRInputComponentHandle_t* handle);
using UpdateBooleanFn = vr::EVRInputError (*)(vr::IVRDriverInput* self, vr::VRInputComponentHandle_t handle,
                                              bool value, double timeOffset);
using CreateScalarFn = vr::EVRInputError (*)(vr::IVRDriverInput* self, vr::PropertyContainerHandle_t container,
                                             const char* name, vr::VRInputComponentHandle_t* handle,
                                             vr::EVRScalarType type, vr::EVRScalarUnits units);
using UpdateScalarFn = vr::EVRInputError (*)(vr::IVRDriverInput* self, vr::VRInputComponentHandle_t handle,
                                             float value, double timeOffset);

// One detour per distinct hooked function and method (each needs its own trampoline).
constexpr int kMaxPerMethod = 5;
CreateBooleanFn g_createBoolean[kMaxPerMethod] = {};
UpdateBooleanFn g_updateBoolean[kMaxPerMethod] = {};
CreateScalarFn g_createScalar[kMaxPerMethod] = {};
UpdateScalarFn g_updateScalar[kMaxPerMethod] = {};

template <int N>
vr::EVRInputError DetourCreateBoolean(vr::IVRDriverInput* self, vr::PropertyContainerHandle_t container,
                                      const char* name, vr::VRInputComponentHandle_t* handle)
{
    hooks::DetourGuard guard;
    const vr::EVRInputError result = g_createBoolean[N](self, container, name, handle);
    if (guard.Active() && result == vr::VRInputError_None && handle) {
        try {
            trigger_state::OnCreate(container, name, *handle);
        } catch (...) {
        }
    }
    return result;
}

template <int N>
vr::EVRInputError DetourUpdateBoolean(vr::IVRDriverInput* self, vr::VRInputComponentHandle_t handle, bool value,
                                      double timeOffset)
{
    hooks::DetourGuard guard;
    if (guard.Active()) {
        try {
            trigger_state::OnUpdateBoolean(handle, value);
        } catch (...) {
        }
    }
    return g_updateBoolean[N](self, handle, value, timeOffset);
}

template <int N>
vr::EVRInputError DetourCreateScalar(vr::IVRDriverInput* self, vr::PropertyContainerHandle_t container,
                                     const char* name, vr::VRInputComponentHandle_t* handle, vr::EVRScalarType type,
                                     vr::EVRScalarUnits units)
{
    hooks::DetourGuard guard;
    const vr::EVRInputError result = g_createScalar[N](self, container, name, handle, type, units);
    if (guard.Active() && result == vr::VRInputError_None && handle) {
        try {
            trigger_state::OnCreate(container, name, *handle);
        } catch (...) {
        }
    }
    return result;
}

template <int N>
vr::EVRInputError DetourUpdateScalar(vr::IVRDriverInput* self, vr::VRInputComponentHandle_t handle, float value,
                                     double timeOffset)
{
    hooks::DetourGuard guard;
    if (guard.Active()) {
        try {
            trigger_state::OnUpdateScalar(handle, value);
        } catch (...) {
        }
    }
    return g_updateScalar[N](self, handle, value, timeOffset);
}

enum Method { kCreateBoolean, kUpdateBoolean, kCreateScalar, kUpdateScalar, kMethods };
const char* const kMethodNames[kMethods] = {"CreateBooleanComponent", "UpdateBooleanComponent",
                                            "CreateScalarComponent", "UpdateScalarComponent"};

template <int... N>
std::array<std::array<void*, kMaxPerMethod>, kMethods> MakeDetours(std::integer_sequence<int, N...>)
{
    return {{
        {reinterpret_cast<void*>(&DetourCreateBoolean<N>)...},
        {reinterpret_cast<void*>(&DetourUpdateBoolean<N>)...},
        {reinterpret_cast<void*>(&DetourCreateScalar<N>)...},
        {reinterpret_cast<void*>(&DetourUpdateScalar<N>)...},
    }};
}

void** OriginalSlot(int method, int n)
{
    switch (method) {
    case kCreateBoolean: return reinterpret_cast<void**>(&g_createBoolean[n]);
    case kUpdateBoolean: return reinterpret_cast<void**>(&g_updateBoolean[n]);
    case kCreateScalar: return reinterpret_cast<void**>(&g_createScalar[n]);
    default: return reinterpret_cast<void**>(&g_updateScalar[n]);
    }
}

// Versions to look up, newest first. The four methods are the first four
// virtual functions in every IVRDriverInput version (_001 .. _005), so the
// indexes probed from the current header apply to all of them.
const char* const kInputVersions[] = {"IVRDriverInput_005", "IVRDriverInput_004", "IVRDriverInput_003",
                                      "IVRDriverInput_002", "IVRDriverInput_001"};

// --- RunFrame side -------------------------------------------------------------------

constexpr int64_t kResolveIntervalNs = 250000000LL;

Status g_status;
std::array<uint32_t, trigger_state::kMaxTriggerComponents> g_indexOfSlot;
int64_t g_lastResolveNs = 0;
bool g_loggedUnknown = false;
bool g_loggedOverflow = false;
bool g_loggedOnce = false;

const char* KindPath(trigger_state::Kind k)
{
    return k == trigger_state::Kind::Value ? "/input/trigger/value" : "/input/trigger/click";
}

void ResetMapping()
{
    g_indexOfSlot.fill(vr::k_unTrackedDeviceIndexInvalid);
    g_lastResolveNs = 0;
    g_loggedUnknown = false;
    g_loggedOverflow = false;
    g_loggedOnce = false;
}

// Maps unresolved components to device indexes by property container.
void Resolve(const std::vector<trigger_state::Component>& components)
{
    bool unresolved = false;
    for (const auto& c : components) {
        unresolved = unresolved || g_indexOfSlot[c.slot] == vr::k_unTrackedDeviceIndexInvalid;
    }
    const int64_t now = pose_state::SteadyNowNs();
    if (!unresolved || now - g_lastResolveNs < kResolveIntervalNs) {
        return;
    }
    g_lastResolveNs = now;
    vr::CVRPropertyHelpers* props = vr::VRProperties();
    if (!props) {
        return;
    }
    for (const auto& d : device_map::Devices()) {
        const vr::PropertyContainerHandle_t container = props->TrackedDeviceToPropertyContainer(d.index);
        if (container == vr::k_ulInvalidPropertyContainer) {
            continue;
        }
        for (const auto& c : components) {
            if (g_indexOfSlot[c.slot] == vr::k_unTrackedDeviceIndexInvalid && c.container == container) {
                g_indexOfSlot[c.slot] = d.index;
                VRCR_LOG("trigger: %s of %s [%u] (role %s), handle %llu", KindPath(c.kind), d.serial.c_str(), d.index,
                         device_map::RoleName(d.role), static_cast<unsigned long long>(c.handle));
            }
        }
    }
}

} // namespace

bool Install() noexcept
{
    try {
        trigger_state::Reset();
        ResetMapping();
        g_status = Status{};

        const hooks::Status hs = hooks::GetStatus();
        if (!hs.minhookInitialized) {
            g_status.error = "MinHook not initialized" + (hs.error.empty() ? std::string() : ": " + hs.error);
            VRCR_LOG("trigger: input hooks NOT active: %s", g_status.error.c_str());
            return false;
        }

        int index[kMethods];
        index[kCreateBoolean] = hooks::VtableIndex<vr::IVRDriverInput>([](vr::IVRDriverInput* i) {
            vr::VRInputComponentHandle_t h = 0;
            i->CreateBooleanComponent(0, "", &h);
        });
        index[kUpdateBoolean] = hooks::VtableIndex<vr::IVRDriverInput>(
            [](vr::IVRDriverInput* i) { i->UpdateBooleanComponent(0, false, 0.0); });
        index[kCreateScalar] = hooks::VtableIndex<vr::IVRDriverInput>([](vr::IVRDriverInput* i) {
            vr::VRInputComponentHandle_t h = 0;
            i->CreateScalarComponent(0, "", &h, vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedOneSided);
        });
        index[kUpdateScalar] = hooks::VtableIndex<vr::IVRDriverInput>(
            [](vr::IVRDriverInput* i) { i->UpdateScalarComponent(0, 0.0f, 0.0); });
        VRCR_LOG("trigger: IVRDriverInput vtable indexes %s %d, %s %d, %s %d, %s %d (header %s)",
                 kMethodNames[0], index[0], kMethodNames[1], index[1], kMethodNames[2], index[2], kMethodNames[3],
                 index[3], vr::IVRDriverInput_Version);
        for (int m = 0; m < kMethods; ++m) {
            if (index[m] < 0) {
                g_status.error = std::string("vtable index of ") + kMethodNames[m] + " not found";
                VRCR_LOG("trigger: input hooks NOT active: %s", g_status.error.c_str());
                return false;
            }
        }

        vr::IVRDriverContext* context = vr::VRDriverContext();
        if (!context) {
            g_status.error = "no driver context";
            VRCR_LOG("trigger: input hooks NOT active: %s", g_status.error.c_str());
            return false;
        }

        std::vector<const char*> versions{vr::IVRDriverInput_Version};
        for (const char* v : kInputVersions) {
            if (std::strcmp(v, vr::IVRDriverInput_Version) != 0) {
                versions.push_back(v);
            }
        }
        if (hooks::GetDebugFailure() == hooks::DebugFailure::InterfaceVersion) {
            versions = {"IVRDriverInput_999"}; // fault injection (9.3)
        }

        static const auto kDetours = MakeDetours(std::make_integer_sequence<int, kMaxPerMethod>{});
        int hooked[kMethods] = {};
        for (const char* version : versions) {
            vr::EVRInitError err = vr::VRInitError_None;
            void* input = context->GetGenericInterface(version, &err);
            VRCR_LOG("trigger: GetGenericInterface(%s) -> %p, error %d", version, input, static_cast<int>(err));
            if (!input || err != vr::VRInitError_None) {
                continue;
            }
            bool all = true;
            for (int m = 0; m < kMethods; ++m) {
                void* target = hooks::VtableEntry(input, index[m]);
                const std::string name = std::string(version) + "::" + kMethodNames[m];
                std::string why;
                if (hooked[m] > 0 && !hooks::OlderVersionHookable(target, &why)) {
                    // Shim forwarding into the newer version's object; its
                    // code is shared with other interfaces' shims (hooks.h).
                    VRCR_LOG("trigger: %s at %p is %s: not hooked (a shim's calls reach the hooked newer version)",
                             name.c_str(), target, why.c_str());
                    continue;
                }
                if (hooks::IsHooked(target)) {
                    VRCR_LOG("trigger: %s at %p already hooked (same function as an earlier version)", name.c_str(),
                             target);
                    continue;
                }
                if (hooked[m] >= kMaxPerMethod) {
                    VRCR_LOG("trigger: %s skipped (too many distinct functions)", name.c_str());
                    all = false;
                    continue;
                }
                if (hooks::HookFunction(target, kDetours[m][hooked[m]], OriginalSlot(m, hooked[m]), name.c_str())) {
                    ++hooked[m];
                } else {
                    all = false;
                }
            }
            if (all) {
                g_status.versions.push_back(version);
            }
        }

        bool active = true;
        for (int m = 0; m < kMethods; ++m) {
            active = active && hooked[m] > 0;
        }
        if (!active) {
            g_status.error = "no IVRDriverInput version could be hooked";
        } else if (!hooks::PoseHookActive()) {
            // Detours only run while hooks are enabled (DetourGuard).
            g_status.error = "hooks disabled (pose hook not active)";
            active = false;
        }
        g_status.hooks_active = active;
        if (active) {
            std::string list;
            for (const auto& v : g_status.versions) {
                list += (list.empty() ? "" : ", ") + v;
            }
            VRCR_LOG("trigger: input hooks active (%s)", list.c_str());
        } else {
            VRCR_LOG("trigger: input hooks NOT active: %s", g_status.error.c_str());
        }
        return active;
    } catch (...) {
        g_status.hooks_active = false;
        g_status.error = "exception during install";
        VRCR_LOG("trigger: exception during install, trigger detection disabled");
        return false;
    }
}

void RunFrame()
{
    const std::string previousReason = g_status.reason;
    const bool wasAvailable = g_status.available;
    TriggerAvailabilityInput in;
    in.hooks_active = g_status.hooks_active;
    in.hooks_error = g_status.error;

    if (g_status.hooks_active) {
        const std::vector<trigger_state::Component> components = trigger_state::Components();
        Resolve(components);

        std::vector<TriggerComponentReading> left, right;
        std::vector<std::string> leftSerials, rightSerials;
        bool indexHasTrigger[pose_state::kMaxDevices] = {};
        auto addSerial = [](std::vector<std::string>& list, const std::string& s) {
            for (const auto& x : list) {
                if (x == s) {
                    return;
                }
            }
            list.push_back(s);
        };
        for (const auto& c : components) {
            const uint32_t index = g_indexOfSlot[c.slot];
            device_map::DeviceInfo info;
            if (index == vr::k_unTrackedDeviceIndexInvalid || !device_map::GetDeviceInfo(index, info)) {
                continue;
            }
            indexHasTrigger[index] = true;
            TriggerComponentReading r;
            r.kind = c.kind == trigger_state::Kind::Value ? TriggerKind::Value : TriggerKind::Click;
            r.value = c.value;
            r.updates = c.updates;
            if (info.role == vr::TrackedControllerRole_LeftHand) {
                left.push_back(r);
                addSerial(leftSerials, info.serial);
            } else if (info.role == vr::TrackedControllerRole_RightHand) {
                right.push_back(r);
                addSerial(rightSerials, info.serial);
            }
        }
        g_status.left = CombineHand(left);
        g_status.right = CombineHand(right);
        g_status.left_serials = std::move(leftSerials);
        g_status.right_serials = std::move(rightSerials);

        // Hand controllers that send poses but whose trigger components we
        // never saw created: their driver created them before our hooks
        // (loaded before vrchatrecal), or they have no trigger at all.
        for (const auto& d : device_map::Devices()) {
            if (d.index >= pose_state::kMaxDevices || indexHasTrigger[d.index]) {
                continue;
            }
            if (d.role == vr::TrackedControllerRole_LeftHand) {
                in.left_without.push_back(d.serial);
            } else if (d.role == vr::TrackedControllerRole_RightHand) {
                in.right_without.push_back(d.serial);
            }
        }
        in.left_has_component = g_status.left.has_value();
        in.right_has_component = g_status.right.has_value();
        in.unknown_updates = trigger_state::UnknownUpdates();
        if (in.unknown_updates > 0 && !g_loggedUnknown) {
            g_loggedUnknown = true;
            VRCR_LOG("trigger: input updates for components created before the hooks (a driver loaded before "
                     "vrchatrecal created them; they can't be mapped)");
        }
        if (trigger_state::Overflow() && !g_loggedOverflow) {
            g_loggedOverflow = true;
            VRCR_LOG("trigger: component table full (%llu components created); some inputs are not tracked",
                     static_cast<unsigned long long>(trigger_state::CreatedCount()));
        }
    } else {
        g_status.left.reset();
        g_status.right.reset();
        g_status.left_serials.clear();
        g_status.right_serials.clear();
    }

    const TriggerAvailability a = EvaluateAvailability(in);
    g_status.available = a.available;
    g_status.reason = a.reason;
    if (g_status.available != wasAvailable || g_status.reason != previousReason || !g_loggedOnce) {
        g_loggedOnce = true;
        if (g_status.available) {
            VRCR_LOG("trigger: detection available (left: %s, right: %s)", g_status.left_serials.front().c_str(),
                     g_status.right_serials.front().c_str());
        } else {
            VRCR_LOG("trigger: detection unavailable: %s", g_status.reason.c_str());
        }
    }
}

const Status& Current()
{
    return g_status;
}

} // namespace vrcr::trigger_watch
