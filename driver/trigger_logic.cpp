#include "trigger_logic.h"

#include <algorithm>

namespace vrcr {

std::optional<double> CombineHand(const std::vector<TriggerComponentReading>& components)
{
    bool hasValue = false, valueUpdated = false, hasClick = false, clickUpdated = false;
    double value = 0, click = 0;
    for (const auto& c : components) {
        const double v = std::clamp(c.value, 0.0, 1.0);
        if (c.kind == TriggerKind::Value) {
            value = hasValue ? std::max(value, v) : v;
            hasValue = true;
            valueUpdated = valueUpdated || c.updates > 0;
        } else {
            click = hasClick ? std::max(click, v >= 0.5 ? 1.0 : 0.0) : (v >= 0.5 ? 1.0 : 0.0);
            hasClick = true;
            clickUpdated = clickUpdated || c.updates > 0;
        }
    }
    // A value component that never sent anything (driver only reports the
    // click) would read 0 forever; then the click decides.
    if (hasValue && (valueUpdated || !clickUpdated)) {
        return value;
    }
    if (hasClick) {
        return click;
    }
    return std::nullopt;
}

namespace {

std::string HandProblem(const char* hand, const std::vector<std::string>& without, bool earlyComponents)
{
    if (without.empty()) {
        return std::string(hand) + ": no controller";
    }
    std::string list;
    for (const auto& s : without) {
        list += (list.empty() ? "" : ", ") + s;
    }
    if (!earlyComponents) {
        return std::string(hand) + ": no trigger component seen for " + list;
    }
    return std::string(hand) + ": trigger of " + list + " created before vrchatrecal loaded (driver load order)";
}

} // namespace

TriggerAvailability EvaluateAvailability(const TriggerAvailabilityInput& in)
{
    TriggerAvailability out;
    if (!in.hooks_active) {
        out.reason = "input hooks not active" + (in.hooks_error.empty() ? std::string() : ": " + in.hooks_error);
        return out;
    }
    out.available = in.left_has_component && in.right_has_component;
    if (out.available) {
        return out;
    }
    if (!in.left_has_component) {
        out.reason = HandProblem("left", in.left_without, in.unknown_updates > 0);
    }
    if (!in.right_has_component) {
        out.reason += (out.reason.empty() ? "" : "; ") + HandProblem("right", in.right_without, in.unknown_updates > 0);
    }
    if (in.unknown_updates > 0) {
        out.reason += " (input updates seen from components created before the hooks)";
    }
    return out;
}

void TriggerEndDetector::Reset()
{
    phase_ = Phase::WaitRelease;
    left_released_ = false;
    right_released_ = false;
    pulled_since_ = 0;
}

bool TriggerEndDetector::Update(double now, std::optional<double> left, std::optional<double> right,
                                double threshold, double confirmDelaySeconds)
{
    if (phase_ == Phase::Confirmed) {
        return false;
    }
    // Once both were pulled together, the confirm is latched: a quick press
    // and release is enough. The delay only keeps the T-pose up long enough
    // for VRChat to register the confirm; letting go doesn't cancel it.
    if (phase_ == Phase::Confirming) {
        if (now - pulled_since_ >= confirmDelaySeconds) {
            phase_ = Phase::Confirmed;
            return true;
        }
        return false;
    }
    // Each trigger must have been released once since activation (one held
    // while entering ACTIVE doesn't count), not necessarily at the same time.
    if (left && *left < kReleaseLevel) {
        left_released_ = true;
    }
    if (right && *right < kReleaseLevel) {
        right_released_ = true;
    }
    if (!left_released_ || !right_released_) {
        phase_ = Phase::WaitRelease;
        return false;
    }
    const bool pulled = left && right && *left >= threshold && *right >= threshold;
    if (!pulled) {
        phase_ = Phase::WaitPull;
        return false;
    }
    phase_ = Phase::Confirming;
    pulled_since_ = now;
    if (confirmDelaySeconds <= 0) {
        phase_ = Phase::Confirmed;
        return true;
    }
    return false;
}

const char* TriggerPhaseName(TriggerEndDetector::Phase p)
{
    switch (p) {
    case TriggerEndDetector::Phase::WaitRelease: return "wait_release";
    case TriggerEndDetector::Phase::WaitPull: return "wait_pull";
    case TriggerEndDetector::Phase::Confirming: return "confirming";
    case TriggerEndDetector::Phase::Confirmed: return "confirmed";
    }
    return "?";
}

} // namespace vrcr
