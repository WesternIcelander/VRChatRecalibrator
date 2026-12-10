// Input components seen by the IVRDriverInput detours (8.1): which handles
// were created after our hooks, which of them are triggers, and the latest
// value of each trigger component.
//
// Written from the detours on any driver's thread, read on the RunFrame
// thread. Lock-free and allocation-free: a fixed open-addressing table of
// every boolean/scalar component handle created since Reset (to recognise
// updates for components created *before* the hooks, see 8.2), plus a fixed
// array of trigger components (/input/trigger/value, /input/trigger/click).
//
// No OpenVR runtime calls here; mapping a component's property container to
// a device index and hand happens in trigger_watch on the RunFrame thread.
#pragma once

#include <cstdint>
#include <vector>

namespace vrcr::trigger_state {

enum class Kind : uint8_t { None = 0, Value = 1, Click = 2 };

// Trigger kind of an input path: "/input/trigger/value" -> Value,
// "/input/trigger/click" -> Click, anything else (or null) -> None.
// Case-insensitive.
Kind KindOfPath(const char* path) noexcept;

constexpr int kMaxTriggerComponents = 32;
constexpr uint32_t kHandleTableSize = 4096; // power of two; every bool/scalar component

// Forgets everything. Call while no detour can run (Init, before the hooks).
void Reset() noexcept;

// Create detour, after the original returned success: remembers `handle`
// (any path) and, for trigger paths, gives it a trigger slot. Never throws,
// never allocates.
void OnCreate(uint64_t container, const char* path, uint64_t handle) noexcept;

// Update detours. Unknown handles (created before the hooks) are counted.
void OnUpdateScalar(uint64_t handle, float value) noexcept;
void OnUpdateBoolean(uint64_t handle, bool value) noexcept;

struct Component {
    int slot = -1;           // stable id, 0..kMaxTriggerComponents-1, in creation order
    uint64_t container = 0;  // PropertyContainerHandle_t passed to Create*
    uint64_t handle = 0;     // VRInputComponentHandle_t
    Kind kind = Kind::None;
    float value = 0;         // value: latest scalar; click: 1 pressed / 0 released
    uint64_t updates = 0;    // Update* calls seen
};

// Every trigger component created since Reset (RunFrame thread; copies).
std::vector<Component> Components();

// Update* calls for handles that were never seen created (components created
// before our hooks were installed).
uint64_t UnknownUpdates() noexcept;
// Boolean/scalar components seen created since Reset (any path).
uint64_t CreatedCount() noexcept;
// True if a table was full (more components than expected): some handles or
// triggers are not tracked; unknown-update counting is then unreliable.
bool Overflow() noexcept;

} // namespace vrcr::trigger_state
