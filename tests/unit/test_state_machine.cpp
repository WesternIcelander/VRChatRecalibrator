#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "state_machine.h"

using namespace vrcr;

namespace {

// Fake clock + record of every callback, in order.
struct Harness {
    double now = 1000.0;
    std::vector<std::string> events; // callback names in call order
    std::vector<std::string> logs;
    std::vector<Transition> transitions;
    bool record_ok = true;
    std::string record_error = "no HMD samples";
    bool can_record = true;
    bool can_activate = true;
    StateMachine sm;

    explicit Harness(Config config = {}) : sm(MakeCallbacks(), config) { sm.SetHasSnapshot(true); }

    StateMachineCallbacks MakeCallbacks()
    {
        StateMachineCallbacks cb;
        cb.log = [this](const std::string& s) { logs.push_back(s); };
        cb.on_transition = [this](const Transition& t) {
            transitions.push_back(t);
            events.push_back("transition");
        };
        cb.can_activate = [this](std::string* err) {
            if (!can_activate)
                *err = "hooks unavailable";
            return can_activate;
        };
        cb.can_record = [this](std::string* err) {
            if (!can_record)
                *err = "no floor transform";
            return can_record;
        };
        cb.on_enter_active = [this](double) { events.push_back("enter_active"); };
        cb.on_leave_active = [this](TransitionCause c) {
            events.push_back(std::string("leave_active:") + TransitionCauseName(c));
        };
        cb.on_record_countdown_start = [this](double) { events.push_back("countdown_start"); };
        cb.on_record_window_start = [this](double) { events.push_back("window_start"); };
        cb.on_record_window_end = [this](std::string* err) {
            events.push_back("window_end");
            if (!record_ok)
                *err = record_error;
            return record_ok;
        };
        cb.on_record_aborted = [this] { events.push_back("record_aborted"); };
        return cb;
    }

    void Advance(double seconds)
    {
        now += seconds;
        sm.Tick(now);
    }
    // Ticks in small steps, like RunFrame at ~90 Hz.
    void Run(double seconds, double step = 0.011)
    {
        const double end = now + seconds;
        while (now + step < end)
            Advance(step);
        now = end;
        sm.Tick(now);
    }
    const Transition& Last() const { return transitions.back(); }
};

void ArmAndActivate(Harness& h)
{
    h.sm.DashboardChanged(h.now, true);
    REQUIRE(h.sm.Arm(h.now).ok);
    h.sm.DashboardChanged(h.now, false);
    REQUIRE(h.sm.State() == DriverState::Active);
}

} // namespace

TEST_CASE("starts idle with nothing to report")
{
    Harness h;
    CHECK(h.sm.State() == DriverState::Idle);
    CHECK(h.sm.Phase() == RecordingPhase::None);
    CHECK(h.sm.RemainingSeconds(h.now) == 0);
    CHECK(h.sm.CountdownSeconds(h.now) == 0);
    h.Run(500);
    CHECK(h.sm.State() == DriverState::Idle);
    CHECK(h.transitions.empty());
    CHECK(h.sm.LastMessage().empty());
}

TEST_CASE("arm -> dashboard closed -> active -> triggers -> idle")
{
    Harness h;
    h.sm.DashboardChanged(h.now, true);
    CHECK(h.sm.DashboardOpen());
    REQUIRE(h.sm.Arm(h.now).ok);
    CHECK(h.sm.State() == DriverState::Armed);
    CHECK(h.Last().cause == TransitionCause::Arm);
    CHECK(h.sm.LastMessage() == "IDLE -> ARMED (arm)");
    CHECK(h.sm.RemainingSeconds(h.now) == doctest::Approx(120));

    // Reopening the dashboard or triggers while armed changes nothing.
    h.Advance(5);
    h.sm.DashboardChanged(h.now, true);
    CHECK_FALSE(h.sm.TriggersConfirmed(h.now));
    CHECK(h.sm.State() == DriverState::Armed);
    CHECK(h.sm.RemainingSeconds(h.now) == doctest::Approx(115));

    h.sm.DashboardChanged(h.now, false);
    CHECK_FALSE(h.sm.DashboardOpen());
    CHECK(h.sm.State() == DriverState::Active);
    CHECK(h.Last().cause == TransitionCause::DashboardClosed);
    CHECK(h.Last().from == DriverState::Armed);
    CHECK(h.sm.LastMessage() == "ARMED -> ACTIVE (dashboard closed)");
    CHECK(h.sm.UsesTriggers());
    CHECK(h.sm.RemainingSeconds(h.now) == doctest::Approx(30)); // hard timeout

    // Opening the dashboard while active doesn't end it.
    h.sm.DashboardChanged(h.now, true);
    h.sm.DashboardChanged(h.now, false);
    h.Run(10);
    CHECK(h.sm.State() == DriverState::Active);

    CHECK(h.sm.TriggersConfirmed(h.now));
    CHECK(h.sm.State() == DriverState::Idle);
    CHECK(h.Last().cause == TransitionCause::Triggers);
    CHECK(h.sm.LastMessage() == "ACTIVE -> IDLE (triggers)");
    CHECK_FALSE(h.sm.UsesTriggers());
    CHECK_FALSE(h.sm.TriggersConfirmed(h.now)); // no longer active

    CHECK(h.events == std::vector<std::string>{"transition", "enter_active", "transition",
                                               "leave_active:triggers", "transition"});
    CHECK(h.logs == std::vector<std::string>{"IDLE -> ARMED (arm)", "ARMED -> ACTIVE (dashboard closed)",
                                             "ACTIVE -> IDLE (triggers)"});
}

TEST_CASE("arm while the dashboard is already closed waits for the next close")
{
    Harness h;
    REQUIRE(h.sm.Arm(h.now).ok);
    h.Run(3);
    CHECK(h.sm.State() == DriverState::Armed);
    h.sm.DashboardChanged(h.now, true);
    CHECK(h.sm.State() == DriverState::Armed);
    h.sm.DashboardChanged(h.now, false);
    CHECK(h.sm.State() == DriverState::Active);
}

TEST_CASE("arm refusals")
{
    SUBCASE("no snapshot")
    {
        Harness h;
        h.sm.SetHasSnapshot(false);
        const CommandResult r = h.sm.Arm(h.now);
        CHECK_FALSE(r.ok);
        CHECK(r.error == "no snapshot recorded");
        CHECK(h.sm.State() == DriverState::Idle);
        CHECK(h.sm.LastMessage() == "arm refused: no snapshot recorded");
        CHECK(h.logs.back() == "arm refused: no snapshot recorded");
        CHECK(h.transitions.empty());
    }
    SUBCASE("precondition callback")
    {
        Harness h;
        h.can_activate = false;
        const CommandResult r = h.sm.Arm(h.now);
        CHECK_FALSE(r.ok);
        CHECK(r.error == "hooks unavailable");
        CHECK(h.sm.State() == DriverState::Idle);
    }
    SUBCASE("not idle")
    {
        Harness h;
        REQUIRE(h.sm.Arm(h.now).ok);
        CommandResult r = h.sm.Arm(h.now);
        CHECK_FALSE(r.ok);
        CHECK(r.error == "state is armed");
        h.sm.DashboardChanged(h.now, false);
        r = h.sm.Arm(h.now);
        CHECK_FALSE(r.ok);
        CHECK(r.error == "state is active");
        CHECK(h.sm.State() == DriverState::Active);
        REQUIRE(h.sm.Cancel(h.now).ok);
        REQUIRE(h.sm.Record(h.now).ok);
        r = h.sm.Arm(h.now);
        CHECK_FALSE(r.ok);
        CHECK(r.error == "state is recording");
        CHECK(h.sm.State() == DriverState::Recording);
    }
}

TEST_CASE("arm timeout")
{
    Config c;
    c.arm_timeout_seconds = 120;
    Harness h(c);
    REQUIRE(h.sm.Arm(h.now).ok);
    h.Run(119.9);
    CHECK(h.sm.State() == DriverState::Armed);
    h.Run(0.2);
    CHECK(h.sm.State() == DriverState::Idle);
    CHECK(h.Last().cause == TransitionCause::ArmTimeout);
    CHECK(h.sm.LastMessage() == "ARMED -> IDLE (arm timeout)");
    // A late dashboard close does nothing now.
    h.sm.DashboardChanged(h.now, false);
    CHECK(h.sm.State() == DriverState::Idle);
    CHECK(h.transitions.size() == 2);
}

TEST_CASE("cancel from every state")
{
    SUBCASE("idle: ok, no transition")
    {
        Harness h;
        CHECK(h.sm.Cancel(h.now).ok);
        CHECK(h.transitions.empty());
    }
    SUBCASE("armed")
    {
        Harness h;
        REQUIRE(h.sm.Arm(h.now).ok);
        CHECK(h.sm.Cancel(h.now).ok);
        CHECK(h.sm.State() == DriverState::Idle);
        CHECK(h.sm.LastMessage() == "ARMED -> IDLE (cancel: user)");
        CHECK(h.events == std::vector<std::string>{"transition", "transition"});
        h.sm.DashboardChanged(h.now, false);
        CHECK(h.sm.State() == DriverState::Idle);
    }
    SUBCASE("active, external reason (standby)")
    {
        Harness h;
        ArmAndActivate(h);
        CHECK(h.sm.Cancel(h.now, "standby").ok);
        CHECK(h.sm.State() == DriverState::Idle);
        CHECK(h.Last().cause == TransitionCause::Cancel);
        CHECK(h.Last().detail == "standby");
        CHECK(h.sm.LastMessage() == "ACTIVE -> IDLE (cancel: standby)");
        CHECK(h.events.back() == "transition");
        CHECK(h.events[h.events.size() - 2] == "leave_active:cancel");
    }
    SUBCASE("recording, countdown and window")
    {
        for (double wait : {1.0, 3.2}) {
            Harness h;
            REQUIRE(h.sm.Record(h.now).ok);
            h.Run(wait);
            CHECK(h.sm.Cancel(h.now).ok);
            CHECK(h.sm.State() == DriverState::Idle);
            CHECK(h.sm.Phase() == RecordingPhase::None);
            CHECK(h.Last().from == DriverState::Recording);
            CHECK(h.Last().cause == TransitionCause::Cancel);
            CHECK(h.events[h.events.size() - 2] == "record_aborted");
            // The window never finishes afterwards.
            h.Run(5);
            CHECK(std::find(h.events.begin(), h.events.end(), "window_end") == h.events.end());
        }
    }
}

TEST_CASE("hard timeout ends ACTIVE in triggers mode")
{
    Harness h;
    ArmAndActivate(h);
    h.Run(29.9);
    CHECK(h.sm.State() == DriverState::Active);
    CHECK(h.sm.RemainingSeconds(h.now) == doctest::Approx(0.1).epsilon(0.01));
    h.Run(0.2);
    CHECK(h.sm.State() == DriverState::Idle);
    CHECK(h.Last().cause == TransitionCause::HardTimeout);
    CHECK(h.sm.LastMessage() == "ACTIVE -> IDLE (hard timeout)");
    CHECK(h.events[h.events.size() - 2] == "leave_active:hard timeout");
}

TEST_CASE("timer mode")
{
    Config c;
    c.auto_end = AutoEnd::Timer;
    c.timer_seconds = 10;
    Harness h(c);
    ArmAndActivate(h);
    CHECK_FALSE(h.sm.UsesTriggers());
    CHECK(h.sm.RemainingSeconds(h.now) == doctest::Approx(10));

    // Triggers are ignored in timer mode.
    h.Run(5);
    CHECK_FALSE(h.sm.TriggersConfirmed(h.now));
    CHECK(h.sm.State() == DriverState::Active);

    h.Run(4.9);
    CHECK(h.sm.State() == DriverState::Active);
    h.Run(0.2);
    CHECK(h.sm.State() == DriverState::Idle);
    CHECK(h.Last().cause == TransitionCause::Timer);
    CHECK(h.sm.LastMessage() == "ACTIVE -> IDLE (timer)");
}

TEST_CASE("hard timeout caps a longer timer")
{
    Config c;
    c.auto_end = AutoEnd::Timer;
    c.timer_seconds = 60;
    c.hard_timeout_seconds = 30;
    Harness h(c);
    ArmAndActivate(h);
    CHECK(h.sm.RemainingSeconds(h.now) == doctest::Approx(30));
    h.Run(30.05);
    CHECK(h.sm.State() == DriverState::Idle);
    CHECK(h.Last().cause == TransitionCause::HardTimeout);
}

TEST_CASE("a single late tick past both deadlines reports the earlier one")
{
    Config c;
    c.auto_end = AutoEnd::Timer;
    c.timer_seconds = 10;
    Harness h(c);
    ArmAndActivate(h);
    h.Advance(100);
    CHECK(h.Last().cause == TransitionCause::Timer);
}

TEST_CASE("config changes apply from the next state entry")
{
    Harness h;
    ArmAndActivate(h);
    Config c;
    c.auto_end = AutoEnd::Timer;
    c.timer_seconds = 2;
    h.sm.SetConfig(c);
    CHECK(h.sm.UsesTriggers()); // latched at entry
    h.Run(3);
    CHECK(h.sm.State() == DriverState::Active);
    REQUIRE(h.sm.TriggersConfirmed(h.now));

    ArmAndActivate(h);
    CHECK_FALSE(h.sm.UsesTriggers());
    h.Run(2.05);
    CHECK(h.sm.State() == DriverState::Idle);
    CHECK(h.Last().cause == TransitionCause::Timer);
}

TEST_CASE("debug activate")
{
    SUBCASE("from idle")
    {
        Harness h;
        REQUIRE(h.sm.Activate(h.now).ok);
        CHECK(h.sm.State() == DriverState::Active);
        CHECK(h.Last().cause == TransitionCause::Activate);
        CHECK(h.sm.LastMessage() == "IDLE -> ACTIVE (activate)");
        CHECK(h.events == std::vector<std::string>{"enter_active", "transition"});
        h.Run(30.1);
        CHECK(h.Last().cause == TransitionCause::HardTimeout);
    }
    SUBCASE("from armed")
    {
        Harness h;
        REQUIRE(h.sm.Arm(h.now).ok);
        REQUIRE(h.sm.Activate(h.now).ok);
        CHECK(h.Last().from == DriverState::Armed);
    }
    SUBCASE("refusals")
    {
        Harness h;
        h.sm.SetHasSnapshot(false);
        CHECK(h.sm.Activate(h.now).error == "no snapshot recorded");
        h.sm.SetHasSnapshot(true);
        REQUIRE(h.sm.Activate(h.now).ok);
        CHECK(h.sm.Activate(h.now).error == "state is active");
        REQUIRE(h.sm.Cancel(h.now).ok);
        REQUIRE(h.sm.Record(h.now).ok);
        CHECK(h.sm.Activate(h.now).error == "state is recording");
    }
}

TEST_CASE("record: countdown, window, saved")
{
    Config c;
    c.record_countdown_seconds = 3;
    c.record_window_ms = 500;
    Harness h(c);
    REQUIRE(h.sm.Record(h.now).ok);
    CHECK(h.sm.State() == DriverState::Recording);
    CHECK(h.sm.Phase() == RecordingPhase::Countdown);
    CHECK(h.Last().cause == TransitionCause::Record);
    CHECK(h.sm.LastMessage() == "IDLE -> RECORDING (record)");
    CHECK(h.sm.CountdownSeconds(h.now) == doctest::Approx(3));
    CHECK(h.sm.RemainingSeconds(h.now) == doctest::Approx(3.5));

    h.Run(1);
    CHECK(h.sm.CountdownSeconds(h.now) == doctest::Approx(2));
    h.Run(1.95);
    CHECK(h.sm.Phase() == RecordingPhase::Countdown);
    h.Run(0.1);
    CHECK(h.sm.Phase() == RecordingPhase::Window);
    CHECK(h.sm.CountdownSeconds(h.now) == 0);
    CHECK(h.sm.RemainingSeconds(h.now) <= 0.5); // window started during the last Run
    CHECK(h.sm.RemainingSeconds(h.now) > 0.4);
    CHECK(h.logs.back() == "recording: countdown done, averaging for 500 ms");

    // Commands are refused while recording.
    CHECK(h.sm.Record(h.now).error == "state is recording");
    CHECK(h.sm.Arm(h.now).error == "state is recording");
    h.sm.DashboardChanged(h.now, false);
    CHECK_FALSE(h.sm.TriggersConfirmed(h.now));
    CHECK(h.sm.State() == DriverState::Recording);

    h.Run(0.3);
    CHECK(h.sm.State() == DriverState::Recording);
    h.Run(0.3);
    CHECK(h.sm.State() == DriverState::Idle);
    CHECK(h.sm.Phase() == RecordingPhase::None);
    CHECK(h.Last().cause == TransitionCause::RecordingDone);
    CHECK(h.sm.LastMessage() == "RECORDING -> IDLE (recording done)");
    CHECK(h.events == std::vector<std::string>{"countdown_start", "transition", "window_start", "window_end",
                                               "transition"});
}

TEST_CASE("record: recorder failure is reported")
{
    Harness h;
    h.record_ok = false;
    REQUIRE(h.sm.Record(h.now).ok);
    h.Run(4);
    CHECK(h.sm.State() == DriverState::Idle);
    CHECK(h.Last().cause == TransitionCause::RecordingFailed);
    CHECK(h.Last().detail == "no HMD samples");
    CHECK(h.sm.LastMessage() == "RECORDING -> IDLE (recording failed: no HMD samples)");
}

TEST_CASE("record: zero countdown starts the window at once")
{
    Config c;
    c.record_countdown_seconds = 0;
    c.record_window_ms = 100;
    Harness h(c);
    REQUIRE(h.sm.Record(h.now).ok);
    CHECK(h.sm.Phase() == RecordingPhase::Window);
    CHECK(h.events == std::vector<std::string>{"countdown_start", "transition", "window_start"});
    // Even a long first tick gives the window one frame before finishing it.
    h.Advance(0.05);
    CHECK(h.sm.State() == DriverState::Recording);
    h.Advance(0.06);
    CHECK(h.sm.State() == DriverState::Idle);
}

TEST_CASE("record: late tick still runs the window after the countdown")
{
    Harness h;
    REQUIRE(h.sm.Record(h.now).ok);
    h.Advance(10); // e.g. a stall: countdown over, window only starts now
    CHECK(h.sm.Phase() == RecordingPhase::Window);
    h.Advance(10);
    CHECK(h.Last().cause == TransitionCause::RecordingDone);
}

TEST_CASE("record refusals")
{
    SUBCASE("precondition")
    {
        Harness h;
        h.can_record = false;
        const CommandResult r = h.sm.Record(h.now);
        CHECK_FALSE(r.ok);
        CHECK(r.error == "no floor transform");
        CHECK(h.sm.State() == DriverState::Idle);
        CHECK(h.sm.LastMessage() == "record refused: no floor transform");
        CHECK(h.events.empty());
    }
    SUBCASE("armed / active")
    {
        Harness h;
        REQUIRE(h.sm.Arm(h.now).ok);
        CHECK(h.sm.Record(h.now).error == "state is armed");
        h.sm.DashboardChanged(h.now, false);
        CHECK(h.sm.Record(h.now).error == "state is active");
        CHECK(h.sm.State() == DriverState::Active);
    }
    SUBCASE("no snapshot needed to record")
    {
        Harness h;
        h.sm.SetHasSnapshot(false);
        CHECK(h.sm.Record(h.now).ok);
    }
}

TEST_CASE("works without any callbacks")
{
    StateMachine sm;
    sm.SetHasSnapshot(true);
    double t = 0;
    REQUIRE(sm.Arm(t).ok);
    sm.DashboardChanged(t, false);
    CHECK(sm.State() == DriverState::Active);
    CHECK(sm.TriggersConfirmed(t));
    REQUIRE(sm.Record(t).ok);
    for (int i = 0; i < 500; ++i)
        sm.Tick(t += 0.01);
    CHECK(sm.State() == DriverState::Idle);
    CHECK(sm.LastMessage() == "RECORDING -> IDLE (recording done)");
}

TEST_CASE("transition text")
{
    Transition t{DriverState::Armed, DriverState::Idle, TransitionCause::ArmTimeout, {}, 0};
    CHECK(t.ToString() == "ARMED -> IDLE (arm timeout)");
    t.cause = TransitionCause::Cancel;
    t.detail = "standby";
    CHECK(t.ToString() == "ARMED -> IDLE (cancel: standby)");
    CHECK(std::string(TransitionCauseName(TransitionCause::RecordingFailed)) == "recording failed");
}

TEST_CASE("triggers mode falls back to the timer when trigger detection is unavailable (8.2)")
{
    Config c;
    c.auto_end = AutoEnd::Triggers;
    c.timer_seconds = 12;
    bool available = false;
    int asked = 0;
    StateMachineCallbacks cb;
    cb.triggers_available = [&](std::string* why) {
        ++asked;
        if (!available)
            *why = "left: no controller";
        return available;
    };
    StateMachine sm(std::move(cb), c);
    sm.SetHasSnapshot(true);
    double now = 100;

    REQUIRE(sm.Activate(now).ok);
    CHECK(asked == 1);
    CHECK_FALSE(sm.UsesTriggers());
    CHECK(sm.LastMessage() ==
          "IDLE -> ACTIVE (activate: trigger detection unavailable, ending by timer after 12 s: left: no controller)");
    CHECK(sm.RemainingSeconds(now) == doctest::Approx(12));
    CHECK_FALSE(sm.TriggersConfirmed(now));
    sm.Tick(now + 11.9);
    CHECK(sm.State() == DriverState::Active);
    sm.Tick(now + 12.0);
    CHECK(sm.State() == DriverState::Idle);
    CHECK(sm.LastMessage() == "ACTIVE -> IDLE (timer)");

    // Available at the next activation: triggers mode again.
    available = true;
    now = 200;
    REQUIRE(sm.Activate(now).ok);
    CHECK(sm.UsesTriggers());
    CHECK(sm.LastMessage() == "IDLE -> ACTIVE (activate)");
    CHECK(sm.RemainingSeconds(now) == doctest::Approx(30));
    CHECK(sm.TriggersConfirmed(now + 1));

    // Timer mode never asks.
    c.auto_end = AutoEnd::Timer;
    sm.SetConfig(c);
    REQUIRE(sm.Activate(300).ok);
    CHECK(asked == 2);
    CHECK(sm.LastMessage() == "IDLE -> ACTIVE (activate)");
}
