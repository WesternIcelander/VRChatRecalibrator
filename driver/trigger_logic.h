// Trigger detection logic (pure: no OpenVR runtime, no threads, no clock).
//
// - CombineHand: the trigger level of one hand from its trigger components
//   (8.1): the highest /input/trigger/value; /input/trigger/click (1/0) as
//   fallback when the hand has no value component (or its value component
//   never sent an update while the click did).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vrcr {

enum class TriggerKind : uint8_t { Value = 1, Click = 2 };

// One trigger component of a hand, as read by trigger_watch.
struct TriggerComponentReading {
    TriggerKind kind = TriggerKind::Value;
    double value = 0;     // value: 0..1; click: 1 pressed, 0 released
    uint64_t updates = 0; // updates seen since our hooks
};

// Trigger level of one hand (0..1), or nullopt if it has no trigger component.
std::optional<double> CombineHand(const std::vector<TriggerComponentReading>& components);

} // namespace vrcr
