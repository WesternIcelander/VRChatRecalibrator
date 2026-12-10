#include "controller.h"

#include <openvr_driver.h>

#include <exception>

#include "device_map.h"
#include "hooks.h"
#include "log.h"
#include "pose_state.h"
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
    cb.on_record_window_end = [](std::string* error) {
        if (error) *error = "recorder not implemented";
        return false;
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

void Controller::RunFrame()
{
    if (!sm_) {
        return;
    }
    if (ipcRunning_) {
        ipc_.ProcessPending([this](const ipc::Request& r) { return HandleRequest(r); });
    }
    sm_->Tick(Now());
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
        apply(sm_->Arm(now));
        break;
    case ipc::Command::Cancel:
        apply(sm_->Cancel(now, "user"));
        break;
    case ipc::Command::Record:
        apply(sm_->Record(now));
        break;
    case ipc::Command::Activate:
        if (!ipc::kDebugCommandsEnabled) {
            resp.ok = false;
            resp.error = "'activate' is only available in debug builds";
        } else {
            apply(sm_->Activate(now));
        }
        break;
    case ipc::Command::Dashboard:
        sm_->DashboardChanged(now, request.dashboard_open);
        break;
    case ipc::Command::Floor: {
        rawToStanding_ = PoseFromRowMajor34(std::span<const double, 12>(request.raw_to_standing));
        if (!floorKnown_) {
            const Vec3 o = TransformPoint(Inverse(rawToStanding_), {});
            VRCR_LOG("floor transform received: standing origin at raw (%.3f, %.3f, %.3f)", o.x, o.y, o.z);
        }
        floorKnown_ = true;
        break;
    }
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
    s.config = config_;

    const hooks::Status hs = hooks::GetStatus();
    s.hooks.pose_hook = hs.poseHookActive;
    s.hooks.interface_version = hs.poseHookVersions.empty() ? std::string() : hs.poseHookVersions.front();
    s.hooks.error = hs.error;

    s.triggers.available = false;
    s.triggers.reason = "not implemented";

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

} // namespace vrcr
