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

} // namespace vrcr
