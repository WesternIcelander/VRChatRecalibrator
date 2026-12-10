#include "input.h"

#include <imgui.h>

#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace vrcr::overlay {

bool FeedOverlayEvent(const vr::VREvent_t& e, float textureHeight)
{
    ImGuiIO& io = ImGui::GetIO();
    switch (e.eventType) {
    case vr::VREvent_MouseMove:
        io.AddMousePosEvent(e.data.mouse.x, textureHeight - e.data.mouse.y);
        return true;
    case vr::VREvent_MouseButtonDown:
    case vr::VREvent_MouseButtonUp: {
        const bool down = e.eventType == vr::VREvent_MouseButtonDown;
        // Button events carry the position too: apply it first, so a click
        // without a preceding move lands where the pointer is.
        io.AddMousePosEvent(e.data.mouse.x, textureHeight - e.data.mouse.y);
        int button = -1;
        switch (e.data.mouse.button) {
        case vr::VRMouseButton_Left: button = ImGuiMouseButton_Left; break;
        case vr::VRMouseButton_Right: button = ImGuiMouseButton_Right; break;
        case vr::VRMouseButton_Middle: button = ImGuiMouseButton_Middle; break;
        default: break;
        }
        if (button >= 0)
            io.AddMouseButtonEvent(button, down);
        return true;
    }
    case vr::VREvent_MouseLeave:
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        return true;
    case vr::VREvent_ScrollDiscrete:
    case vr::VREvent_ScrollSmooth:
        io.AddMouseWheelEvent(e.data.scroll.xdelta, e.data.scroll.ydelta);
        return true;
    default:
        return false;
    }
}

vr::VREvent_t MakeMouseEvent(vr::EVREventType type, float x, float y, float textureHeight,
                             vr::EVRMouseButton button)
{
    vr::VREvent_t e{};
    e.eventType = static_cast<uint32_t>(type);
    e.data.mouse.x = x;
    e.data.mouse.y = textureHeight - y;
    e.data.mouse.button = static_cast<uint32_t>(button);
    return e;
}

bool ParseClickPoint(const std::string& spec, float& x, float& y)
{
    const char* s = spec.c_str();
    char* end = nullptr;
    const double a = std::strtod(s, &end);
    if (end == s || *end != ',')
        return false;
    const char* s2 = end + 1;
    const double b = std::strtod(s2, &end);
    if (end == s2 || *end != '\0' || !std::isfinite(a) || !std::isfinite(b))
        return false;
    x = static_cast<float>(a);
    y = static_cast<float>(b);
    return true;
}

void TestClicker::Pump(const Resolver& resolve, float textureHeight,
                       const std::function<void(const std::string&)>& log)
{
    vr::VREvent_t e{};
    switch (step_) {
    case 0: {
        if (pending_.empty())
            return;
        const std::string spec = pending_.front();
        if (!resolve(spec, x_, y_)) {
            // The layout is filled while rendering: a widget can be missing for the first frames
            // (e.g. the settings before the first status arrived). Retry for ~30 frames.
            if (++misses_ < kMaxMisses)
                return;
            pending_.pop_front();
            misses_ = 0;
            if (log)
                log("test-click: unknown target '" + spec + "'");
            return;
        }
        pending_.pop_front();
        misses_ = 0;
        char buf[200];
        std::snprintf(buf, sizeof(buf), "test-click: %s at (%.0f, %.0f)", spec.c_str(), x_, y_);
        if (log)
            log(buf);
        e = MakeMouseEvent(vr::VREvent_MouseMove, x_, y_, textureHeight);
        FeedOverlayEvent(e, textureHeight);
        step_ = 1;
        return;
    }
    case 1:
        ++step_; // one frame hovering, like a real pointer
        return;
    case 2:
        e = MakeMouseEvent(vr::VREvent_MouseButtonDown, x_, y_, textureHeight);
        FeedOverlayEvent(e, textureHeight);
        ++step_;
        return;
    case 3:
        e = MakeMouseEvent(vr::VREvent_MouseButtonUp, x_, y_, textureHeight);
        FeedOverlayEvent(e, textureHeight);
        ++step_;
        return;
    default:
        // Idle frames so the click's effect (requests, local state) settles.
        if (++step_ > 7)
            step_ = 0;
        return;
    }
}

} // namespace vrcr::overlay
