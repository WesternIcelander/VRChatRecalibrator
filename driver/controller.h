// The driver's application logic on the RunFrame thread: owns the state
// machine, the IPC server, config, snapshot and the floor transform, and
// answers IPC requests (status, arm, record, ...).
//
// Threading: every method runs on vrserver's RunFrame thread (Init/Cleanup
// included). IPC requests arrive on the pipe threads and are executed here via
// IpcServer::ProcessPending.
#pragma once

#include <filesystem>
#include <memory>
#include <cstdint>
#include <string>
#include <vector>

#include "config.h"
#include "ipc_protocol.h"
#include "ipc_server.h"
#include "pose_math.h"
#include "recorder.h"
#include "snapshot.h"
#include "state_machine.h"
#include "trigger_logic.h"

namespace vrcr {

class Controller {
public:
    // Loads config.json / snapshot.json from `dataDir` and starts the IPC
    // server (failure is logged; the driver keeps running without IPC).
    void Init(const std::filesystem::path& dataDir);
    // Stops the IPC server. Call before the hooks are removed.
    void Shutdown();
    // Executes queued IPC requests and drives the state machine timers.
    void RunFrame();
    // SteamVR entered standby: cancels ARMED / ACTIVE / RECORDING (9.5).
    void OnStandby();
    // Cleanup (12.1): from now on every status says overlay_should_quit.
    void RequestOverlayQuit() { overlayShouldQuit_ = true; }
    // Executes queued IPC requests only (Cleanup, while waiting for the overlay).
    void ServeIpc();

private:
    double Now() const;
    ipc::Response HandleRequest(const ipc::Request& request);
    ipc::Status BuildStatus(double now) const;
    void LoadSnapshotFile();
    void ReloadSnapshotIfIdle();

    // Recording (6.2)
    bool CanRecord(std::string* error) const;
    void StartRecordingWindow();
    void CollectRecordingSamples();
    bool FinishRecording(std::string* error);
    // Index of the connected headset with a valid pose, or k_unTrackedDeviceIndexInvalid.
    uint32_t FindHmdIndex(bool requireValid) const;

    // Replay (7.1)
    bool CanActivate(std::string* error) const;
    // Headset used as the replay anchor: the snapshot's headset if it is
    // known, else any headset; must have submitted a pose. Invalid if none.
    uint32_t FindAnchorHmdIndex() const;
    void EnterActive();
    void LeaveActive(TransitionCause cause);
    // Publishes the replay table for the current serial -> index mapping.
    void PublishReplay(bool keepHeldAnchor);
    void ApplyFloor(const ipc::Request& request);
    // Snapshot devices currently known to device_map: index per device.
    std::vector<uint32_t> MappedSnapshotIndices() const;
    // 7.2: re-submits replayed poses of devices that haven't sent a pose
    // recently (drivers that only send on change), at most every 4 ms each.
    void ResubmitReplayed();
    // 7.2: after replay stopped, re-submits each replayed device's latest real pose.
    void RestoreRealPoses(const std::vector<uint32_t>& indices);

    // Trigger end condition (8.3): feeds the trigger levels to triggerEnd_ while
    // ACTIVE in triggers mode and ends ACTIVE once both are confirmed.
    void EvaluateTriggers(double now);

    // Logs the pose hook's pass-through overhead every 10 s (9.4).
    void LogOverhead();
    double overheadWindowStart_ = 0;
    bool overheadBusy_ = false;

    std::filesystem::path dataDir_;
    std::filesystem::path configPath_;
    std::filesystem::path snapshotPath_;

    Config config_;
    Snapshot snapshot_;
    bool hasSnapshot_ = false;
    std::string snapshotLoadError_;

    bool floorKnown_ = false;
    Pose rawToStanding_; // raw -> standing, from the app (ipc floor)
    std::optional<double> playSpaceOffset_; // overlay: vertical offset vs the saved chaperone (9.6)
    std::string floorWarning_;
    double lastFloorLog_ = -1e9;

    Recorder recorder_;
    uint64_t recordLastUpdates_[64] = {}; // pose_state update counters already sampled

    // Replay state while ACTIVE (RunFrame thread).
    uint32_t activeHmdIndex_ = 0xFFFFFFFFu;
    double activeHeading_ = 0;
    Vec3 activeAnchor_;
    std::vector<uint32_t> activeIndices_;
    double lastMappingCheck_ = 0;
    int64_t lastResubmitNs_[64] = {};

    // Trigger end detection while ACTIVE (RunFrame thread); reset in EnterActive.
    TriggerEndDetector triggerEnd_;
    TriggerEndDetector::Phase triggerPhaseLogged_ = TriggerEndDetector::Phase::WaitRelease;

    std::unique_ptr<StateMachine> sm_;
    ipc::IpcServer ipc_;
    bool ipcRunning_ = false;
    bool overlayShouldQuit_ = false;
};

// Snapshot/status role name for a device: "hmd", "left_hand", "right_hand",
// or "" (trackers and controllers without a hand role).
std::string RoleNameFor(int deviceClass, int roleHint);

} // namespace vrcr
