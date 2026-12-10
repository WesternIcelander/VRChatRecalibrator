// Trigger detection logic (pure: no OpenVR runtime, no threads, no clock).
//
// - CombineHand: the trigger level of one hand from its trigger components
//   (8.1): the highest /input/trigger/value; /input/trigger/click (1/0) as
//   fallback when the hand has no value component (or its value component
//   never sent an update while the click did).
// - EvaluateAvailability: whether trigger detection works for both hands, and
//   why not (8.2).
// - TriggerEndDetector: the end condition in ACTIVE (8.3): both triggers
//   released (< 0.2) since activation, then both at or above the threshold at
//   the same moment (any press length), then both let go (< 0.2), then a short
//   delay: fake mode ends on triggers up.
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

struct TriggerAvailabilityInput {
    bool hooks_active = false;  // IVRDriverInput hooked
    std::string hooks_error;    // why not
    bool left_has_component = false;
    bool right_has_component = false;
    // Serials of hand controllers (role hint left / right) that are present
    // but have no trigger component we saw created.
    std::vector<std::string> left_without;
    std::vector<std::string> right_without;
    uint64_t unknown_updates = 0; // updates for components created before our hooks
};

struct TriggerAvailability {
    bool available = false;
    std::string reason; // empty when available
};

// Available = both hands have a trigger component. Reason examples:
//   "input hooks not active: <error>"
//   "left: trigger of testrig-left created before vrchatrecal loaded (driver load order); right: no controller"
// A hand controller without a trigger component is blamed on the load order
// only if updates from components created before the hooks were seen;
// otherwise "left: no trigger component seen for X".
// plus " (input updates seen from components created before the hooks)" when
// such updates were seen.
TriggerAvailability EvaluateAvailability(const TriggerAvailabilityInput& in);

class TriggerEndDetector {
public:
    static constexpr double kReleaseLevel = 0.2;

    enum class Phase {
        WaitRelease, // a trigger hasn't been released since activation
        WaitPull,    // both released; waiting for both >= threshold at the same time
        Pressed,     // both were pulled together (latched); waiting for both to be let go
        Confirming,  // both let go (< kReleaseLevel) since ReleasedSince(); waiting for the delay
        Confirmed,   // delay passed (reported once by Update)
    };

    // Start of ACTIVE: both triggers must be released first.
    void Reset();

    // Feeds the current levels (nullopt = that hand's trigger unavailable).
    // Returns true once: after both triggers were released since activation,
    // then pulled to at least `threshold` at the same moment (any duration),
    // then both let go below kReleaseLevel, `releaseDelaySeconds` after that
    // release. Pulling again during the delay doesn't cancel it.
    bool Update(double now, std::optional<double> left, std::optional<double> right, double threshold,
                double releaseDelaySeconds);

    Phase GetPhase() const { return phase_; }
    bool LeftReleased() const { return left_released_; }
    bool RightReleased() const { return right_released_; }
    double PulledSince() const { return pulled_since_; }
    double ReleasedSince() const { return released_since_; }

private:
    Phase phase_ = Phase::WaitRelease;
    bool left_released_ = false;
    bool right_released_ = false;
    double pulled_since_ = 0;
    double released_since_ = 0;
};

const char* TriggerPhaseName(TriggerEndDetector::Phase p); // "wait_release", ...

} // namespace vrcr
