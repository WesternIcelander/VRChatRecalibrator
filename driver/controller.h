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

#include "config.h"
#include "ipc_protocol.h"
#include "ipc_server.h"
#include "pose_math.h"
#include "recorder.h"
#include "snapshot.h"
#include "state_machine.h"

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

private:
    double Now() const;
    ipc::Response HandleRequest(const ipc::Request& request);
    ipc::Status BuildStatus(double now) const;
    void LoadSnapshotFile();

    // Recording (6.2)
    bool CanRecord(std::string* error) const;
    void StartRecordingWindow();
    void CollectRecordingSamples();
    bool FinishRecording(std::string* error);
    // Index of the connected headset with a valid pose, or k_unTrackedDeviceIndexInvalid.
    uint32_t FindHmdIndex(bool requireValid) const;

    std::filesystem::path dataDir_;
    std::filesystem::path configPath_;
    std::filesystem::path snapshotPath_;

    Config config_;
    Snapshot snapshot_;
    bool hasSnapshot_ = false;
    std::string snapshotLoadError_;

    bool floorKnown_ = false;
    Pose rawToStanding_; // raw -> standing, from the app (ipc floor)

    Recorder recorder_;
    uint64_t recordLastUpdates_[64] = {}; // pose_state update counters already sampled

    std::unique_ptr<StateMachine> sm_;
    ipc::IpcServer ipc_;
    bool ipcRunning_ = false;
};

// Snapshot/status role name for a device: "hmd", "left_hand", "right_hand",
// or "" (trackers and controllers without a hand role).
std::string RoleNameFor(int deviceClass, int roleHint);

} // namespace vrcr
