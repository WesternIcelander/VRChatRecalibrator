#pragma once

// Driver state machine (pure logic: no OpenVR, no Windows, no threads).
//
//   IDLE --arm--> ARMED --dashboard closed--> ACTIVE --triggers confirmed--> IDLE
//                   |                           |--timer elapsed (timer mode)--> IDLE
//                   |--arm timeout--> IDLE      |--hard timeout---------------> IDLE
//                   |--cancel-------> IDLE      |--cancel / standby-----------> IDLE
//   IDLE --record--> RECORDING (countdown, then averaging window) --> IDLE
//
// Time is passed in by the caller (seconds on any monotonic clock), so tests
// use a fake clock. Every method must be called from one thread (the driver's
// RunFrame thread; IPC commands are queued to it). Tick(now) drives the
// timers; call it every frame.
//
// Durations are latched from the config when a state is entered, so a
// set_config during ARMED/ACTIVE/RECORDING applies from the next time.
//
// Callbacks run synchronously inside the call that caused them and must not
// call back into the state machine. Order of one transition:
//   exit hook (on_leave_active / on_record_aborted / on_record_window_end)
//   -> state changes -> enter hook (on_enter_active / on_record_*_start)
//   -> log(text) -> on_transition(transition).

#include <functional>
#include <string>

#include "config.h"
#include "ipc_protocol.h" // DriverState

namespace vrcr {

// Why a transition happened.
enum class TransitionCause {
    Arm,             // IDLE -> ARMED
    DashboardClosed, // ARMED -> ACTIVE
    Activate,        // IDLE/ARMED -> ACTIVE (debug command)
    Cancel,          // ARMED/ACTIVE/RECORDING -> IDLE (user or external, see detail)
    ArmTimeout,      // ARMED -> IDLE
    Triggers,        // ACTIVE -> IDLE (both triggers confirmed, triggers mode)
    Timer,           // ACTIVE -> IDLE (timer mode)
    HardTimeout,     // ACTIVE -> IDLE
    Record,          // IDLE -> RECORDING
    RecordingDone,   // RECORDING -> IDLE, snapshot saved
    RecordingFailed, // RECORDING -> IDLE, recorder reported an error
};
const char* TransitionCauseName(TransitionCause c); // e.g. "dashboard closed"

struct Transition {
    DriverState from = DriverState::Idle;
    DriverState to = DriverState::Idle;
    TransitionCause cause = TransitionCause::Arm;
    std::string detail; // cancel reason, recording error, ...; may be empty
    double time = 0;
    // "ARMED -> ACTIVE (dashboard closed)", "... (cancel: standby)"
    std::string ToString() const;
};

enum class RecordingPhase { None, Countdown, Window };

// Result of a command. ok=false means refused; the state is unchanged.
struct CommandResult {
    bool ok = true;
    std::string error;
    static CommandResult Ok() { return {}; }
    static CommandResult Refused(std::string why) { return {false, std::move(why)}; }
};

struct StateMachineCallbacks {
    // Text of every transition and refusal, for the driver log.
    std::function<void(const std::string&)> log;
    // After every transition.
    std::function<void(const Transition&)> on_transition;

    // Extra precondition for arm/activate besides "a snapshot exists"
    // (return false + *error to refuse). Optional.
    std::function<bool(std::string* error)> can_activate;
    // Precondition for record, e.g. HMD present and floor known (6.2).
    // Optional.
    std::function<bool(std::string* error)> can_record;

    // ACTIVE entered: latch replay anchor heading (7.1), reset trigger
    // detection so triggers must be released first (8.3).
    std::function<void(double now)> on_enter_active;
    // Triggers mode only: asked when ACTIVE is entered. If it returns false
    // (trigger detection unavailable, e.g. controllers created before our
    // input hooks, 8.2), this ACTIVE period ends by the timer instead, as in
    // timer mode; the transition detail says so. Optional (default: available).
    std::function<bool(std::string* why)> triggers_available;
    // ACTIVE left (any reason): re-submit real poses (7.2).
    std::function<void(TransitionCause cause)> on_leave_active;

    // RECORDING: countdown started (cause Record).
    std::function<void(double now)> on_record_countdown_start;
    // RECORDING: averaging window starts; the recorder starts collecting.
    std::function<void(double now)> on_record_window_start;
    // RECORDING: window over; the recorder averages and saves. Return false
    // + *error on failure. If unset, recording counts as done.
    std::function<bool(std::string* error)> on_record_window_end;
    // RECORDING cancelled before the window ended; drop collected samples.
    std::function<void()> on_record_aborted;
};

class StateMachine {
public:
    explicit StateMachine(StateMachineCallbacks callbacks = {}, Config config = {});

    // --- Inputs ---
    void SetConfig(const Config& c) { config_ = c; }
    const Config& GetConfig() const { return config_; }
    void SetHasSnapshot(bool has) { has_snapshot_ = has; }
    bool HasSnapshot() const { return has_snapshot_; }

    // IDLE -> ARMED. Refused without a snapshot or unless IDLE.
    CommandResult Arm(double now);
    // ARMED/ACTIVE/RECORDING -> IDLE. Ok (no-op) when already IDLE.
    // `reason` ends up in the transition detail ("user", "standby", ...).
    CommandResult Cancel(double now, const std::string& reason = "user");
    // IDLE -> RECORDING. Refused unless IDLE or if can_record refuses.
    CommandResult Record(double now);
    // Debug: IDLE/ARMED -> ACTIVE at once. Same preconditions as Arm.
    CommandResult Activate(double now);
    // Dashboard visibility from the overlay. ARMED + closed -> ACTIVE.
    void DashboardChanged(double now, bool open);
    // Both triggers released, pulled and held for the confirm delay (8.3).
    // ACTIVE + triggers mode -> IDLE. Returns true if it ended ACTIVE.
    bool TriggersConfirmed(double now);
    // Timers: arm timeout, timer mode, hard timeout, countdown, window.
    void Tick(double now);

    // --- Queries ---
    DriverState State() const { return state_; }
    RecordingPhase Phase() const { return phase_; }
    bool DashboardOpen() const { return dashboard_open_; }
    // Seconds until the current state ends by itself (0 when IDLE).
    double RemainingSeconds(double now) const;
    // RECORDING countdown seconds left (0 outside the countdown).
    double CountdownSeconds(double now) const;
    // Text of the last transition or refusal, for status.last_message.
    const std::string& LastMessage() const { return last_message_; }
    // Whether trigger confirmation can end the current ACTIVE period.
    bool UsesTriggers() const { return state_ == DriverState::Active && active_uses_triggers_; }

private:
    CommandResult Refuse(const char* command, std::string why);
    CommandResult CheckCanActivate(const char* command);
    void EnterActive(double now, TransitionCause cause);
    void GoIdle(double now, TransitionCause cause, std::string detail);
    void StartWindow(double now);
    void FinishRecording(double now);
    void Report(const Transition& t);

    StateMachineCallbacks cb_;
    Config config_;
    bool has_snapshot_ = false;
    bool dashboard_open_ = false;

    DriverState state_ = DriverState::Idle;
    RecordingPhase phase_ = RecordingPhase::None;
    double entered_at_ = 0;
    // Deadlines (absolute times), valid in the matching state.
    double arm_deadline_ = 0;
    double timer_deadline_ = 0; // ACTIVE in timer mode
    double hard_deadline_ = 0;  // ACTIVE
    bool active_uses_triggers_ = true;
    double countdown_end_ = 0;  // RECORDING
    double window_ms_ = 0;      // RECORDING, latched
    double window_end_ = 0;     // RECORDING, valid in the Window phase
    std::string last_message_;
};

} // namespace vrcr
