#include "controller.h"

#include <openvr_driver.h>

#include <cmath>
#include <cstdio>
#include <exception>

#include "chaperone.h"
#include "device_map.h"
#include "hooks.h"
#include "log.h"
#include "pose_math_driver.h"
#include "pose_state.h"
#include "replay.h"
#include "trigger_watch.h"
#include "version.h"

namespace vrcr {

std::string RoleNameFor(int deviceClass, int roleHint)
{
    if (deviceClass == vr::TrackedDeviceClass_HMD) {
        return "hmd";
    }
    if (roleHint == vr::TrackedControllerRole_LeftHand) {
        return "left_hand";
    }
    if (roleHint == vr::TrackedControllerRole_RightHand) {
        return "right_hand";
    }
    return {};
}

double Controller::Now() const
{
    return static_cast<double>(pose_state::SteadyNowNs()) * 1e-9;
}

void Controller::Init(const std::filesystem::path& dataDir)
{
    dataDir_ = dataDir;
    configPath_ = dataDir / L"config.json";
    snapshotPath_ = dataDir / L"snapshot.json";
    VRCR_LOG("data folder: %s", PathText(dataDir_).c_str());

    std::string err;
    const LoadStatus cs = LoadConfig(configPath_, config_, &err);
    VRCR_LOG("config: %s%s%s", LoadStatusName(cs), err.empty() ? "" : ": ", err.c_str());
    LoadSnapshotFile();

    StateMachineCallbacks cb;
    cb.log = [](const std::string& text) { VRCR_LOG("state: %s", text.c_str()); };
    cb.can_record = [this](std::string* error) { return CanRecord(error); };
    cb.on_record_countdown_start = [this](double) {
        VRCR_LOG("recording: countdown %.1f s, then averaging %d ms", config_.record_countdown_seconds,
                 config_.record_window_ms);
    };
    cb.on_record_window_start = [this](double) { StartRecordingWindow(); };
    cb.on_record_window_end = [this](std::string* error) { return FinishRecording(error); };
    cb.can_activate = [this](std::string* error) { return CanActivate(error); };
    cb.on_enter_active = [this](double) { EnterActive(); };
    cb.triggers_available = [](std::string* why) {
        const trigger_watch::Status& ts = trigger_watch::Current();
        if (!ts.available && why) {
            *why = ts.reason;
        }
        return ts.available;
    };
    cb.on_leave_active = [this](TransitionCause cause) { LeaveActive(cause); };
    cb.on_record_aborted = [this] {
        recorder_.Abort();
        VRCR_LOG("recording: aborted, samples dropped");
    };
    sm_ = std::make_unique<StateMachine>(std::move(cb), config_);
    sm_->SetHasSnapshot(hasSnapshot_);

    ipc::IpcServer::Options opts;
    opts.log = [](const std::string& text) { VRCR_LOG("%s", text.c_str()); };
    std::string ipcErr;
    ipcRunning_ = ipc_.Start(std::move(opts), &ipcErr);
    if (!ipcRunning_) {
        VRCR_LOG("ipc: server NOT started: %s", ipcErr.c_str());
    }
}

void Controller::Shutdown()
{
    ipc_.Stop();
    ipcRunning_ = false;
    if (sm_ && sm_->State() != DriverState::Idle) {
        sm_->Cancel(Now(), "driver shutdown");
    }
}

void Controller::ServeIpc()
{
    if (sm_ && ipcRunning_) {
        ipc_.ProcessPending([this](const ipc::Request& r) { return HandleRequest(r); });
    }
}

void Controller::LoadSnapshotFile()
{
    std::string err;
    const LoadStatus st = LoadSnapshot(snapshotPath_, snapshot_, &err);
    hasSnapshot_ = st == LoadStatus::Ok;
    snapshotLoadError_ = st == LoadStatus::Corrupt ? err : std::string();
    if (hasSnapshot_) {
        VRCR_LOG("snapshot: loaded (%zu devices, recorded %s, headset height %.3f m)", snapshot_.devices.size(),
                 snapshot_.recorded_at.c_str(), snapshot_.headset_height);
    } else {
        VRCR_LOG("snapshot: %s%s%s", LoadStatusName(st), err.empty() ? "" : ": ", err.c_str());
    }
}

// Fake T-pose (arm) re-reads snapshot.json so a file replaced while SteamVR runs is used.
// Only while IDLE: an armed/active replay keeps the snapshot it started with.
void Controller::ReloadSnapshotIfIdle()
{
    if (sm_->State() != DriverState::Idle) {
        return;
    }
    LoadSnapshotFile();
    sm_->SetHasSnapshot(hasSnapshot_);
}

void Controller::RunFrame()
{
    if (!sm_) {
        return;
    }
    if (ipcRunning_) {
        ipc_.ProcessPending([this](const ipc::Request& r) { return HandleRequest(r); });
    }
    if (recorder_.Collecting()) {
        CollectRecordingSamples();
    }
    if (sm_->State() == DriverState::Active && replay::IsActive()) {
        replay::UpdateHeldAnchor();
        ResubmitReplayed();
        // A snapshot device that appears (or gets a new index) during ACTIVE
        // is picked up; checked twice a second.
        const double now = Now();
        if (now - lastMappingCheck_ >= 0.5) {
            lastMappingCheck_ = now;
            if (MappedSnapshotIndices() != activeIndices_) {
                PublishReplay(true);
                VRCR_LOG("replay: device mapping changed, %zu devices replayed", activeIndices_.size());
            }
        }
    }
    if (sm_->UsesTriggers()) {
        EvaluateTriggers(Now());
    }
    sm_->Tick(Now());
    sm_->SetHasSnapshot(hasSnapshot_);
    LogOverhead();
}

ipc::Response Controller::HandleRequest(const ipc::Request& request)
{
    const double now = Now();
    ipc::Response resp;
    auto apply = [&](const CommandResult& r) {
        resp.ok = r.ok;
        resp.error = r.error;
    };

    switch (request.command) {
    case ipc::Command::Status:
        break;
    case ipc::Command::Arm:
        ReloadSnapshotIfIdle();
        apply(sm_->Arm(now));
        break;
    case ipc::Command::Cancel:
        apply(sm_->Cancel(now, "user"));
        break;
    case ipc::Command::Record:
        if (!floorWarning_.empty() && sm_->State() == DriverState::Idle)
            VRCR_LOG("record: %s", floorWarning_.c_str());
        apply(sm_->Record(now));
        break;
    case ipc::Command::Activate:
        if (!ipc::kDebugCommandsEnabled) {
            resp.ok = false;
            resp.error = "'activate' is only available in debug builds";
        } else {
            ReloadSnapshotIfIdle();
            apply(sm_->Activate(now));
        }
        break;
    case ipc::Command::Dashboard:
        sm_->DashboardChanged(now, request.dashboard_open);
        break;
    case ipc::Command::Floor:
        ApplyFloor(request);
        break;
    case ipc::Command::SetConfig: {
        Config updated = config_;
        std::string err;
        if (!ApplyConfigJson(request.config, updated, &err)) {
            resp.ok = false;
            resp.error = "invalid config: " + err;
            break;
        }
        if (!(updated == config_)) {
            if (!SaveConfig(configPath_, updated, &err)) {
                resp.ok = false;
                resp.error = "could not save config: " + err;
                VRCR_LOG("config: save failed: %s", err.c_str());
                break;
            }
            config_ = updated;
            sm_->SetConfig(config_);
            VRCR_LOG("config: updated and saved: %s", ConfigToJson(config_).dump().c_str());
        }
        break;
    }
    }
    resp.status = BuildStatus(now);
    return resp;
}

// Floor transform from the overlay / ipc_cli: sent on connect, before arm /
// record, on chaperone events and whenever it changed (overlay status poll,
// ~4 Hz; space drag in OpenVR Advanced Settings changes it without an event).
// While replaying, the new transform is applied at once (9.6): the replayed
// poses keep their recorded height above the new floor and follow it; the
// heading (raw space) and the held anchor stay latched.
void Controller::ApplyFloor(const ipc::Request& request)
{
    const Pose next = PoseFromRowMajor34(std::span<const double, 12>(request.raw_to_standing));
    const auto differs = [](const Pose& a, const Pose& b) {
        constexpr double eps = 1e-5;
        return std::abs(a.position.x - b.position.x) > eps || std::abs(a.position.y - b.position.y) > eps ||
               std::abs(a.position.z - b.position.z) > eps || std::abs(a.rotation.w - b.rotation.w) > eps ||
               std::abs(a.rotation.x - b.rotation.x) > eps || std::abs(a.rotation.y - b.rotation.y) > eps ||
               std::abs(a.rotation.z - b.rotation.z) > eps;
    };
    const bool first = !floorKnown_;
    const bool changed = first || differs(next, rawToStanding_);
    const Vec3 o = TransformPoint(Inverse(next), {});
    if (first) {
        VRCR_LOG("floor transform received: standing origin at raw (%.3f, %.3f, %.3f)", o.x, o.y, o.z);
    } else if (changed) {
        const Vec3 was = TransformPoint(Inverse(rawToStanding_), {});
        VRCR_LOG("floor transform changed: standing origin at raw (%.3f, %.3f, %.3f), was (%.3f, %.3f, %.3f)", o.x,
                 o.y, o.z, was.x, was.y, was.z);
    }
    rawToStanding_ = next;
    floorKnown_ = true;
    if (changed && !first && replay::IsActive()) {
        PublishReplay(true);
        VRCR_LOG("replay: floor changed during ACTIVE, replayed poses follow the new floor");
    }

    playSpaceOffset_ = request.play_space_offset;
    std::string warning;
    if (playSpaceOffset_ && std::abs(*playSpaceOffset_) > chaperone::kOffsetWarnMetres) {
        char buf[160];
        std::snprintf(buf, sizeof buf,
                      "play space is offset %+.2f m vertically from the saved chaperone (space drag?): reset it "
                      "before recording",
                      *playSpaceOffset_);
        warning = buf;
    }
    if (warning != floorWarning_) {
        VRCR_LOG("floor: %s", warning.empty() ? "play space offset cleared" : warning.c_str());
        floorWarning_ = std::move(warning);
    }
}

ipc::Status Controller::BuildStatus(double now) const
{
    ipc::Status s;
    s.driver_version = Version();
    s.state = sm_->State();
    s.remaining_seconds = sm_->RemainingSeconds(now);
    s.countdown_seconds = sm_->CountdownSeconds(now);
    s.last_message = sm_->LastMessage();
    s.dashboard_open = sm_->DashboardOpen();
    s.floor_known = floorKnown_;
    s.play_space_offset = playSpaceOffset_;
    s.floor_warning = floorWarning_;
    s.overlay_should_quit = overlayShouldQuit_;
    s.config = config_;

    const hooks::Status hs = hooks::GetStatus();
    s.hooks.pose_hook = hs.poseHookActive;
    s.hooks.interface_version = hs.poseHookVersions.empty() ? std::string() : hs.poseHookVersions.front();
    s.hooks.error = hs.error;
    s.hooks.order = hs.order;
    s.hooks.hooked_before = hs.hookedBefore;
    s.hooks.hooked_after = hs.hookedAfter;
    s.hooks.warning = hs.warning;

    const trigger_watch::Status& ts = trigger_watch::Current();
    s.triggers.available = ts.available;
    s.triggers.reason = ts.reason;
    s.triggers.left = ts.left;
    s.triggers.right = ts.right;

    const std::vector<device_map::DeviceInfo> devices = device_map::Devices();
    auto connectedNow = [](uint32_t index) {
        return pose_state::IsConnected(index) && pose_state::IsValid(index);
    };
    for (const auto& d : devices) {
        ipc::DeviceSummary ds;
        ds.serial = d.serial;
        ds.device_class = d.deviceClass;
        ds.role = RoleNameFor(d.deviceClass, d.role);
        ds.model = d.model;
        ds.connected = connectedNow(d.index);
        ds.in_snapshot = hasSnapshot_ && snapshot_.Find(d.serial) != nullptr;
        s.devices.push_back(std::move(ds));
    }

    s.snapshot.exists = hasSnapshot_;
    s.snapshot.load_error = snapshotLoadError_;
    if (hasSnapshot_) {
        s.snapshot.recorded_at = snapshot_.recorded_at;
        s.snapshot.headset_height = snapshot_.headset_height;
        s.snapshot.heading_source = HeadingSourceName(snapshot_.heading_source);
        for (const SnapshotDevice& sd : snapshot_.devices) {
            ipc::DeviceSummary ds;
            ds.serial = sd.serial;
            ds.device_class = sd.device_class;
            ds.role = sd.role;
            ds.model = sd.model;
            ds.in_snapshot = true;
            for (const auto& d : devices) {
                if (d.serial == sd.serial) {
                    ds.connected = connectedNow(d.index);
                }
            }
            s.snapshot.devices.push_back(std::move(ds));
        }
    }
    return s;
}

// --- Recording ------------------------------------------------------------

namespace {
RecorderDeviceMeta MetaFor(const device_map::DeviceInfo& d)
{
    RecorderDeviceMeta meta;
    meta.serial = d.serial;
    meta.device_class = d.deviceClass;
    meta.role = RoleNameFor(d.deviceClass, d.role);
    meta.model = d.model;
    return meta;
}
} // namespace

uint32_t Controller::FindHmdIndex(bool requireValid) const
{
    for (const auto& d : device_map::Devices()) {
        if (d.deviceClass != vr::TrackedDeviceClass_HMD) {
            continue;
        }
        if (!requireValid || (pose_state::IsConnected(d.index) && pose_state::IsValid(d.index))) {
            return d.index;
        }
    }
    return vr::k_unTrackedDeviceIndexInvalid;
}

bool Controller::CanRecord(std::string* error) const
{
    if (!hooks::PoseHookActive()) {
        if (error) *error = "pose hook not active";
        return false;
    }
    if (!floorKnown_) {
        if (error) *error = "no floor transform (start SteamVR room setup / send floor first)";
        return false;
    }
    if (FindHmdIndex(true) == vr::k_unTrackedDeviceIndexInvalid) {
        if (error) *error = "no tracked headset";
        return false;
    }
    return true;
}

void Controller::StartRecordingWindow()
{
    recorder_.Begin();
    // Only poses submitted from now on count.
    for (uint32_t i = 0; i < pose_state::kMaxDevices; ++i) {
        recordLastUpdates_[i] = pose_state::UpdateCount(i);
    }
    // Devices tracked now are expected in the snapshot; if one then sends too
    // few poses it is reported as skipped.
    for (const auto& d : device_map::Devices()) {
        if (pose_state::IsConnected(d.index) && pose_state::IsValid(d.index)) {
            recorder_.AddDevice(MetaFor(d));
        }
    }
}

void Controller::CollectRecordingSamples()
{
    for (const auto& d : device_map::Devices()) {
        if (d.index >= pose_state::kMaxDevices) {
            continue;
        }
        pose_state::Sample sample;
        if (!pose_state::Latest(d.index, sample) || sample.updates == recordLastUpdates_[d.index]) {
            continue;
        }
        recordLastUpdates_[d.index] = sample.updates;
        if (!sample.pose.deviceIsConnected || !sample.pose.poseIsValid) {
            continue;
        }
        recorder_.AddSample(MetaFor(d), WorldPoseFromDriverPose(sample.pose));
    }
}

bool Controller::FinishRecording(std::string* error)
{
    CollectRecordingSamples(); // poses that arrived since the last frame
    if (!floorKnown_) {
        recorder_.Abort();
        if (error) *error = "no floor transform";
        return false;
    }
    Recorder::Result result;
    std::string err;
    if (!recorder_.Finish(rawToStanding_, Recorder::kDefaultMinSamples, result, &err)) {
        VRCR_LOG("recording failed: %s", err.c_str());
        if (error) *error = err;
        return false;
    }
    for (const auto& s : result.skipped) {
        VRCR_LOG("recording: skipped %s: too few poses in the window", s.c_str());
    }
    if (result.hmd_looks_lying) {
        VRCR_LOG("recording: warning: the headset is tilted more than 45 degrees; record standing upright");
    }
    std::string warning;
    if (!SaveSnapshot(snapshotPath_, result.snapshot, &err, &warning)) {
        VRCR_LOG("recording: saving %s failed: %s", PathText(snapshotPath_).c_str(), err.c_str());
        if (error) *error = "could not save the snapshot: " + err;
        return false;
    }
    if (!warning.empty()) {
        VRCR_LOG("recording: %s", warning.c_str());
    }
    snapshot_ = std::move(result.snapshot);
    hasSnapshot_ = true;
    snapshotLoadError_.clear();
    std::string list;
    for (const auto& d : snapshot_.devices) {
        list += (list.empty() ? "" : ", ") + d.serial;
    }
    VRCR_LOG("recording: snapshot saved to %s: %zu devices (%s), headset height %.3f m, %d headset samples",
             PathText(snapshotPath_).c_str(), snapshot_.devices.size(), list.c_str(), snapshot_.headset_height,
             result.hmd_samples);
    return true;
}


// --- Replay -----------------------------------------------------------------

bool Controller::CanActivate(std::string* error) const
{
    if (!hooks::PoseHookActive()) {
        if (error) *error = "pose hook not active";
        return false;
    }
    if (!floorKnown_) {
        if (error) *error = "no floor transform (send floor first)";
        return false;
    }
    if (FindAnchorHmdIndex() == vr::k_unTrackedDeviceIndexInvalid) {
        if (error) *error = "no headset";
        return false;
    }
    return true;
}

uint32_t Controller::FindAnchorHmdIndex() const
{
    for (const SnapshotDevice& sd : snapshot_.devices) {
        if (sd.device_class != vr::TrackedDeviceClass_HMD) {
            continue;
        }
        const uint32_t i = device_map::FindIndexBySerial(sd.serial);
        if (i < pose_state::kMaxDevices && pose_state::UpdateCount(i) > 0) {
            return i;
        }
    }
    for (const auto& d : device_map::Devices()) {
        if (d.deviceClass == vr::TrackedDeviceClass_HMD && pose_state::UpdateCount(d.index) > 0) {
            return d.index;
        }
    }
    return vr::k_unTrackedDeviceIndexInvalid;
}

std::vector<uint32_t> Controller::MappedSnapshotIndices() const
{
    std::vector<uint32_t> out;
    for (const SnapshotDevice& sd : snapshot_.devices) {
        out.push_back(device_map::FindIndexBySerial(sd.serial)); // invalid index if unknown
    }
    return out;
}

void Controller::PublishReplay(bool keepHeldAnchor)
{
    replay::Plan plan;
    plan.hmd_index = activeHmdIndex_;
    plan.heading = activeHeading_;
    plan.raw_to_standing = rawToStanding_;
    plan.initial_anchor = activeAnchor_;
    activeIndices_ = MappedSnapshotIndices();
    for (std::size_t k = 0; k < snapshot_.devices.size(); ++k) {
        if (activeIndices_[k] < pose_state::kMaxDevices) {
            plan.devices.push_back({activeIndices_[k], snapshot_.devices[k].pose});
        }
    }
    replay::Publish(plan, keepHeldAnchor);
}

void Controller::EnterActive()
{
    // Triggers held while entering ACTIVE must be released first (8.3).
    triggerEnd_.Reset();
    triggerPhaseLogged_ = triggerEnd_.GetPhase();
    activeHmdIndex_ = FindAnchorHmdIndex();
    pose_state::Sample hmd;
    if (activeHmdIndex_ == vr::k_unTrackedDeviceIndexInvalid || !pose_state::Latest(activeHmdIndex_, hmd)) {
        VRCR_LOG("replay: no headset pose, nothing is replayed");
        return;
    }
    const Pose hmdWorld = WorldPoseFromDriverPose(hmd.pose);
    const replay::Heading heading = replay::ActivationHeading(config_, hmdWorld.rotation, rawToStanding_);
    activeHeading_ = heading.yaw;
    activeAnchor_ = hmdWorld.position;
    lastMappingCheck_ = Now();
    PublishReplay(false);

    std::string replayed, missing;
    for (std::size_t k = 0; k < snapshot_.devices.size(); ++k) {
        const std::string& serial = snapshot_.devices[k].serial;
        // A disconnected device stays in the table (it is replayed again if it
        // reconnects) but passes through while disconnected (replay::Substitute).
        if (activeIndices_[k] < pose_state::kMaxDevices && pose_state::IsConnected(activeIndices_[k])) {
            replayed += (replayed.empty() ? "" : ", ") + serial + "[" + std::to_string(activeIndices_[k]) + "]";
        } else {
            missing += (missing.empty() ? "" : ", ") + serial;
        }
    }
    VRCR_LOG("replay: active, heading %.1f deg (%s), anchor headset [%u] at (%.3f, %.3f, %.3f)%s; replayed: %s; "
             "not connected: %s",
             RadToDeg(heading.yaw), HeadingSourceName(heading.source), activeHmdIndex_, activeAnchor_.x,
             activeAnchor_.y, activeAnchor_.z, hmd.pose.poseIsValid ? "" : " (headset not tracked)",
             replayed.empty() ? "none" : replayed.c_str(), missing.empty() ? "none" : missing.c_str());
}

void Controller::LeaveActive(TransitionCause cause)
{
    const bool wasReplaying = replay::IsActive();
    const std::vector<uint32_t> replayed = replay::ReplayedIndices();
    replay::Unpublish();
    activeIndices_.clear();
    if (!wasReplaying) {
        return;
    }
    // A detour that loaded the table just before may still submit one
    // replayed pose; let it finish so the real pose below comes last.
    const bool settled = hooks::WaitForDetours(5);
    RestoreRealPoses(replayed);
    VRCR_LOG("replay: stopped (%s), real poses re-submitted for %zu devices%s", TransitionCauseName(cause),
             replayed.size(), settled ? "" : " (detours still running after 5 ms)");
}

void Controller::ResubmitReplayed()
{
    constexpr int64_t kIntervalNs = 4000000; // 250 Hz
    const int64_t now = pose_state::SteadyNowNs();
    for (const uint32_t i : replay::ReplayedIndices()) {
        pose_state::Sample real;
        if (!pose_state::Latest(i, real)) {
            continue;
        }
        // A device that submitted recently already got its replayed pose
        // through the detour.
        if (now - real.timeNs < kIntervalNs || now - lastResubmitNs_[i] < kIntervalNs) {
            continue;
        }
        vr::DriverPose_t pose;
        vr::IVRServerDriverHost* host = pose_state::HostOf(i);
        if (!host || !replay::CurrentReplayedPose(i, pose)) {
            continue;
        }
        lastResubmitNs_[i] = now;
        hooks::SubmitPoseUnprocessed(host, i, pose);
    }
}

void Controller::RestoreRealPoses(const std::vector<uint32_t>& indices)
{
    for (const uint32_t i : indices) {
        pose_state::Sample real;
        vr::IVRServerDriverHost* host = pose_state::HostOf(i);
        if (host && pose_state::Latest(i, real)) {
            hooks::SubmitPoseUnprocessed(host, i, real.pose);
        }
        lastResubmitNs_[i] = 0;
    }
}

// --- Trigger end (8.3) --------------------------------------------------------

void Controller::EvaluateTriggers(double now)
{
    const trigger_watch::Status& ts = trigger_watch::Current();
    const bool confirmed = triggerEnd_.Update(now, ts.left, ts.right, config_.trigger_threshold,
                                              config_.trigger_confirm_delay_ms / 1000.0);
    const TriggerEndDetector::Phase phase = triggerEnd_.GetPhase();
    if (phase != triggerPhaseLogged_) {
        const TriggerEndDetector::Phase previous = triggerPhaseLogged_;
        triggerPhaseLogged_ = phase;
        const double l = ts.left.value_or(-1), r = ts.right.value_or(-1);
        switch (phase) {
        case TriggerEndDetector::Phase::WaitRelease:
            break;
        case TriggerEndDetector::Phase::WaitPull:
            (void)previous;
            VRCR_LOG("triggers: both released, waiting for both >= %.2f (left %.2f, right %.2f)",
                     config_.trigger_threshold, l, r);
            break;
        case TriggerEndDetector::Phase::Pressed:
            VRCR_LOG("triggers: both pulled (left %.2f, right %.2f), ending when both are let go", l, r);
            break;
        case TriggerEndDetector::Phase::Confirming:
            VRCR_LOG("triggers: both let go (left %.2f, right %.2f), ending in %d ms", l, r,
                     config_.trigger_confirm_delay_ms);
            break;
        case TriggerEndDetector::Phase::Confirmed:
            VRCR_LOG("triggers: confirmed (left %.2f, right %.2f; left %s, right %s)", l, r,
                     ts.left_serials.empty() ? "-" : ts.left_serials.front().c_str(),
                     ts.right_serials.empty() ? "-" : ts.right_serials.front().c_str());
            break;
        }
    }
    if (confirmed) {
        sm_->TriggersConfirmed(now);
    }
}

} // namespace vrcr

namespace vrcr {

// --- Pass-through overhead (9.4) ----------------------------------------------

void Controller::LogOverhead()
{
    constexpr double kWindowSeconds = 10.0;
    const double now = Now();
    if (sm_->State() != DriverState::Idle) {
        overheadBusy_ = true;
    }
    if (overheadWindowStart_ > 0 && now - overheadWindowStart_ < kWindowSeconds) {
        return;
    }
    const hooks::Overhead o = hooks::TakeOverhead();
    if (overheadWindowStart_ > 0 && hooks::PoseHookActive() && o.seconds > 0) {
        VRCR_LOG("pose hook overhead (%.1f s, %s): %llu calls (%.0f/s), mean %.0f ns, max %.1f us per call in our "
                 "detour before the original (TSC %.2f GHz)",
                 o.seconds, overheadBusy_ ? "not idle" : "idle", static_cast<unsigned long long>(o.calls),
                 static_cast<double>(o.calls) / o.seconds, o.meanNs, o.maxNs / 1000.0, o.tscGhz);
    }
    overheadWindowStart_ = now;
    overheadBusy_ = sm_->State() != DriverState::Idle;
}

} // namespace vrcr

namespace vrcr {

void Controller::OnStandby()
{
    if (!sm_) {
        return;
    }
    if (sm_->State() == DriverState::Idle) {
        VRCR_LOG("standby: nothing to cancel");
        return;
    }
    sm_->Cancel(Now(), "SteamVR standby");
}

} // namespace vrcr
