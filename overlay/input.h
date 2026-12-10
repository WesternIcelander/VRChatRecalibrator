#pragma once

// Laser-pointer input: SteamVR delivers it as mouse events on the overlay
// (PollNextOverlayEvent; VROverlayInputMethod_Mouse with the mouse scale set
// to the texture size, origin bottom-left). This file converts them to ImGui
// input and synthesises the same events for --test-click.

#include <openvr.h>

#include <deque>
#include <functional>
#include <string>

namespace vrcr::overlay {

// Feeds a mouse/scroll overlay event to ImGui (y flipped to top-left origin).
// Returns false (and does nothing) for other event types.
bool FeedOverlayEvent(const vr::VREvent_t& e, float textureHeight);

// A mouse event as SteamVR would send it for a point given in texture pixels
// (top-left origin).
vr::VREvent_t MakeMouseEvent(vr::EVREventType type, float x, float y, float textureHeight,
                             vr::EVRMouseButton button = vr::VRMouseButton_Left);

// A click target (--test-click) is "x,y" (texture pixels, top-left origin)
// or a widget id of the UI layout (e.g. "arm"; see ui.h).
// Parses "x,y" into pixels; false if `spec` isn't two numbers.
bool ParseClickPoint(const std::string& spec, float& x, float& y);

// Plays clicks as a sequence of synthetic overlay events, one step per
// rendered frame: move, (frame), button down, (frame), button up, then a few
// idle frames before the next click so the UI can react.
class TestClicker {
public:
    using Resolver = std::function<bool(const std::string& spec, float& x, float& y)>;

    void Add(const std::string& spec) { pending_.push_back(spec); }
    bool Busy() const { return !pending_.empty() || step_ != 0; }
    // Emits this frame's event (if any) into ImGui. `log` gets one line per click.
    void Pump(const Resolver& resolve, float textureHeight, const std::function<void(const std::string&)>& log);

private:
    std::deque<std::string> pending_;
    static constexpr int kMaxMisses = 30;
    int step_ = 0;
    int misses_ = 0;
    float x_ = 0, y_ = 0;
};

} // namespace vrcr::overlay
