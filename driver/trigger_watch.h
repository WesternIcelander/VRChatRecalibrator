// Read-only trigger detection (8.1): MinHook detours on
// IVRDriverInput::CreateBooleanComponent / CreateScalarComponent (remember
// handle -> property container + path for /input/trigger/value and
// /input/trigger/click) and UpdateBooleanComponent / UpdateScalarComponent
// (latest value per handle, see trigger_state). Arguments and return values
// always pass through untouched.
//
// Same reasoning as the pose hook (hooks.h): vrserver hands every driver its
// own IVRDriverInput object, but they are instances of one vrserver class, so
// patching the function bodies taken from *our* object's vtable catches every
// driver's calls. Older interface versions requested by drivers built against
// older SDKs may be separate shim classes; every version vrserver offers is
// looked up and each distinct function is hooked once.
//
// The RunFrame side maps each trigger component's container to a device
// index (TrackedDeviceToPropertyContainer of the indexes known to
// device_map) and the device's controller role hint to a hand.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vrcr::trigger_watch {

struct Status {
    bool hooks_active = false;          // input detours installed and enabled
    std::vector<std::string> versions;  // IVRDriverInput versions whose functions are hooked
    std::string error;                  // why the input hooks are not active
    bool available = false;             // trigger components of both hands known
    std::string reason;                 // why not
    std::optional<double> left, right;  // trigger level per hand (0..1)
    std::vector<std::string> left_serials, right_serials; // devices providing each hand's trigger
};

// Hooks the IVRDriverInput functions. Call from Init after hooks::Install()
// (needs MinHook initialized; must not be called with the hooks lock held).
// Resets trigger_state first. Logs every version tried. Never throws.
// Returns true if the input hooks are active. hooks::Uninstall() removes them.
bool Install() noexcept;

// RunFrame thread, after device_map::RefreshDeviceInfo(): maps new trigger
// components to devices (logged), computes the hand levels and availability.
void RunFrame();

// Result of the last RunFrame (RunFrame thread).
const Status& Current();

} // namespace vrcr::trigger_watch
