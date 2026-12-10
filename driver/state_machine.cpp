#include "state_machine.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <iterator>

namespace vrcr {

namespace {

constexpr const char* kCauseNames[] = {
    "arm",   "dashboard closed", "activate",     "cancel", "arm timeout",      "triggers",
    "timer", "hard timeout",     "record",       "recording done", "recording failed",
};

std::string Upper(const char* s)
{
    std::string out(s);
    for (char& c : out)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

} // namespace

const char* TransitionCauseName(TransitionCause c)
{
    const auto i = static_cast<std::size_t>(c);
    return i < std::size(kCauseNames) ? kCauseNames[i] : "?";
}

std::string Transition::ToString() const
{
    std::string s = Upper(DriverStateName(from)) + " -> " + Upper(DriverStateName(to)) + " (" +
                    TransitionCauseName(cause);
    if (!detail.empty())
        s += ": " + detail;
    s += ")";
    return s;
}

StateMachine::StateMachine(StateMachineCallbacks callbacks, Config config)
    : cb_(std::move(callbacks)), config_(config)
{
}

// --- Commands ---

CommandResult StateMachine::Refuse(const char* command, std::string why)
{
    last_message_ = std::string(command) + " refused: " + why;
    if (cb_.log)
        cb_.log(last_message_);
    return CommandResult::Refused(std::move(why));
}

CommandResult StateMachine::CheckCanActivate(const char* command)
{
    if (!has_snapshot_)
        return Refuse(command, "no snapshot recorded");
    std::string err;
    if (cb_.can_activate && !cb_.can_activate(&err))
        return Refuse(command, err.empty() ? "not possible right now" : err);
    return CommandResult::Ok();
}

CommandResult StateMachine::Arm(double now)
{
    if (state_ != DriverState::Idle)
        return Refuse("arm", std::string("state is ") + DriverStateName(state_));
    if (CommandResult r = CheckCanActivate("arm"); !r.ok)
        return r;

    state_ = DriverState::Armed;
    entered_at_ = now;
    arm_deadline_ = now + config_.arm_timeout_seconds;
    Report({DriverState::Idle, DriverState::Armed, TransitionCause::Arm, {}, now});
    return CommandResult::Ok();
}

CommandResult StateMachine::Activate(double now)
{
    if (state_ != DriverState::Idle && state_ != DriverState::Armed)
        return Refuse("activate", std::string("state is ") + DriverStateName(state_));
    if (CommandResult r = CheckCanActivate("activate"); !r.ok)
        return r;
    EnterActive(now, TransitionCause::Activate);
    return CommandResult::Ok();
}

CommandResult StateMachine::Cancel(double now, const std::string& reason)
{
    if (state_ == DriverState::Idle)
        return CommandResult::Ok();
    GoIdle(now, TransitionCause::Cancel, reason);
    return CommandResult::Ok();
}

CommandResult StateMachine::Record(double now)
{
    if (state_ != DriverState::Idle)
        return Refuse("record", std::string("state is ") + DriverStateName(state_));
    std::string err;
    if (cb_.can_record && !cb_.can_record(&err))
        return Refuse("record", err.empty() ? "not possible right now" : err);

    state_ = DriverState::Recording;
    phase_ = RecordingPhase::Countdown;
    entered_at_ = now;
    countdown_end_ = now + config_.record_countdown_seconds;
    window_ms_ = config_.record_window_ms;
    if (cb_.on_record_countdown_start)
        cb_.on_record_countdown_start(now);
    Report({DriverState::Idle, DriverState::Recording, TransitionCause::Record, {}, now});
    if (now >= countdown_end_)
        StartWindow(now);
    return CommandResult::Ok();
}

void StateMachine::DashboardChanged(double now, bool open)
{
    dashboard_open_ = open;
    if (!open && state_ == DriverState::Armed)
        EnterActive(now, TransitionCause::DashboardClosed);
}

bool StateMachine::TriggersConfirmed(double now)
{
    if (!UsesTriggers())
        return false;
    GoIdle(now, TransitionCause::Triggers, {});
    return true;
}

void StateMachine::Tick(double now)
{
    switch (state_) {
    case DriverState::Idle:
        break;
    case DriverState::Armed:
        if (now >= arm_deadline_)
            GoIdle(now, TransitionCause::ArmTimeout, {});
        break;
    case DriverState::Active:
        if (!active_uses_triggers_ && timer_deadline_ <= hard_deadline_ && now >= timer_deadline_)
            GoIdle(now, TransitionCause::Timer, {});
        else if (now >= hard_deadline_)
            GoIdle(now, TransitionCause::HardTimeout, {});
        break;
    case DriverState::Recording:
        if (phase_ == RecordingPhase::Countdown) {
            if (now >= countdown_end_)
                StartWindow(now); // the window is collected over the following frames
        } else if (phase_ == RecordingPhase::Window) {
            if (now >= window_end_)
                FinishRecording(now);
        }
        break;
    }
}

// --- Queries ---

double StateMachine::RemainingSeconds(double now) const
{
    double end = now;
    switch (state_) {
    case DriverState::Idle:
        break;
    case DriverState::Armed:
        end = arm_deadline_;
        break;
    case DriverState::Active:
        end = active_uses_triggers_ ? hard_deadline_ : std::min(timer_deadline_, hard_deadline_);
        break;
    case DriverState::Recording:
        end = phase_ == RecordingPhase::Window ? window_end_ : countdown_end_ + window_ms_ / 1000.0;
        break;
    }
    return std::max(0.0, end - now);
}

double StateMachine::CountdownSeconds(double now) const
{
    if (state_ != DriverState::Recording || phase_ != RecordingPhase::Countdown)
        return 0;
    return std::max(0.0, countdown_end_ - now);
}

// --- Internals ---

void StateMachine::EnterActive(double now, TransitionCause cause)
{
    const DriverState from = state_;
    state_ = DriverState::Active;
    entered_at_ = now;
    active_uses_triggers_ = config_.auto_end == AutoEnd::Triggers;
    std::string detail;
    if (active_uses_triggers_ && cb_.triggers_available) {
        std::string why;
        if (!cb_.triggers_available(&why)) {
            active_uses_triggers_ = false;
            char secs[32];
            std::snprintf(secs, sizeof secs, "%g", config_.timer_seconds);
            detail = std::string("trigger detection unavailable, ending by timer after ") + secs + " s";
            if (!why.empty())
                detail += ": " + why;
        }
    }
    timer_deadline_ = now + config_.timer_seconds;
    hard_deadline_ = now + config_.hard_timeout_seconds;
    if (cb_.on_enter_active)
        cb_.on_enter_active(now);
    Report({from, DriverState::Active, cause, std::move(detail), now});
}

void StateMachine::GoIdle(double now, TransitionCause cause, std::string detail)
{
    const DriverState from = state_;
    if (from == DriverState::Active && cb_.on_leave_active)
        cb_.on_leave_active(cause);
    if (from == DriverState::Recording && cause == TransitionCause::Cancel && cb_.on_record_aborted)
        cb_.on_record_aborted();
    state_ = DriverState::Idle;
    phase_ = RecordingPhase::None;
    entered_at_ = now;
    Report({from, DriverState::Idle, cause, std::move(detail), now});
}

void StateMachine::StartWindow(double now)
{
    phase_ = RecordingPhase::Window;
    window_end_ = now + window_ms_ / 1000.0;
    if (cb_.on_record_window_start)
        cb_.on_record_window_start(now);
    if (cb_.log)
        cb_.log("recording: countdown done, averaging for " + std::to_string(static_cast<int>(window_ms_)) +
                " ms");
}

void StateMachine::FinishRecording(double now)
{
    std::string err;
    bool ok = true;
    if (cb_.on_record_window_end)
        ok = cb_.on_record_window_end(&err);
    if (ok)
        GoIdle(now, TransitionCause::RecordingDone, {});
    else
        GoIdle(now, TransitionCause::RecordingFailed, err.empty() ? "unknown error" : err);
}

void StateMachine::Report(const Transition& t)
{
    last_message_ = t.ToString();
    if (cb_.log)
        cb_.log(last_message_);
    if (cb_.on_transition)
        cb_.on_transition(t);
}

} // namespace vrcr
