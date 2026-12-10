// TEST ONLY, never shipped: driver_testrig.dll.
//
// A virtual headset, two controllers and eight body trackers whose poses and
// inputs are scripted over the named pipe \\.\pipe\VRChatRecalibratorTestRig.
// Poses are submitted exactly as given (identity worldFromDriver and
// driverFromHead, zero velocities, no head model), so the raw tracking-space
// pose an app sees equals the scripted pose. See docs/TESTING.md.
//
// Pipe protocol: one request line in, one response line out. Responses start
// with "ok" (optionally followed by a space and a payload) or "error <message>".
//   ping                                     -> ok pong
//   list                                     -> ok <JSON array of devices>
//   preset <name>                            set poses from presets/<name>.json
//   set_pose <serial> px py pz qw qx qy qz   position in m, rotation quaternion
//   get_pose <serial>                        -> ok px py pz qw qx qy qz
//   set_input <serial> <path> <value>        e.g. /input/trigger/value 0.9, /input/system/click 1
//   remove_device <serial>                   report the device as disconnected
//   add_device <serial>                      create (if delayed) or reconnect the device
//   create_devices                           create every device not created yet
//   lose_tracking <serial> [on|off]          on: poseIsValid=false, Running_OutOfRange
//   submit_mode always|on_change             always: resubmit every RunFrame (<=250 Hz);
//                                            on_change: only when a pose/state changes
//   quit                                     ask vrserver to shut SteamVR down (VREvent_DriverRequestedQuit)
// Commands are executed on the RunFrame thread; the response is sent after the
// command has been applied (and the new pose submitted).
//
// Settings (section "driver_testrig", see resources/settings/default.vrsettings):
//   initial_preset              preset applied at Init (default standing_tpose)
//   device_creation_delay_ms    controllers/trackers are added this long after Init (HMD always at Init)
//   manual_device_creation      controllers/trackers are only added by add_device/create_devices
//   display_component           give the HMD an IVRDisplayComponent (desktop window)
//   window_x/_y/_width/_height, render_width/_height, display_frequency
#include <windows.h>

#include <openvr_driver.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "pipe_server.h"
#include "version.h"

#define HMD_DLL_EXPORT extern "C" __declspec(dllexport)

namespace testrig {
namespace {

constexpr const char* kSection = "driver_testrig";
constexpr const char* kPipeName = R"(\\.\pipe\VRChatRecalibratorTestRig)";
constexpr uint64_t kUniverseId = 0x7E57'0001;
using Clock = std::chrono::steady_clock;

void Log(const char* fmt, ...)
{
    char msg[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);
    if (vr::VRDriverLog()) {
        vr::VRDriverLog()->Log(msg);
    }
}

enum class Kind { Hmd, Controller, Tracker };

struct Spec {
    const char* serial;
    Kind kind;
    vr::ETrackedControllerRole role;
};

// Order = creation order (HMD first).
constexpr Spec kSpecs[] = {
    {"testrig-hmd", Kind::Hmd, vr::TrackedControllerRole_Invalid},
    {"testrig-left", Kind::Controller, vr::TrackedControllerRole_LeftHand},
    {"testrig-right", Kind::Controller, vr::TrackedControllerRole_RightHand},
    {"testrig-hip", Kind::Tracker, vr::TrackedControllerRole_OptOut},
    {"testrig-chest", Kind::Tracker, vr::TrackedControllerRole_OptOut},
    {"testrig-left_foot", Kind::Tracker, vr::TrackedControllerRole_OptOut},
    {"testrig-right_foot", Kind::Tracker, vr::TrackedControllerRole_OptOut},
    {"testrig-left_knee", Kind::Tracker, vr::TrackedControllerRole_OptOut},
    {"testrig-right_knee", Kind::Tracker, vr::TrackedControllerRole_OptOut},
    {"testrig-left_elbow", Kind::Tracker, vr::TrackedControllerRole_OptOut},
    {"testrig-right_elbow", Kind::Tracker, vr::TrackedControllerRole_OptOut},
};

struct Pose {
    std::array<double, 3> p{0, 0, 0};
    std::array<double, 4> q{1, 0, 0, 0}; // w, x, y, z
};

bool Normalize(Pose& pose)
{
    const double n = std::sqrt(pose.q[0] * pose.q[0] + pose.q[1] * pose.q[1] +
                               pose.q[2] * pose.q[2] + pose.q[3] * pose.q[3]);
    if (!(n > 1e-9) || !std::isfinite(n)) {
        return false;
    }
    for (double& c : pose.q) {
        c /= n;
    }
    for (double c : pose.p) {
        if (!std::isfinite(c)) {
            return false;
        }
    }
    return true;
}

std::wstring ModuleDirectory()
{
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&ModuleDirectory), &self);
    wchar_t path[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(self, path, static_cast<DWORD>(std::size(path)));
    std::wstring s(path, n);
    return s.substr(0, s.find_last_of(L"\\/"));
}

// <driver>/bin/win64/driver_testrig.dll -> <driver>/presets
std::wstring PresetDirectory()
{
    return ModuleDirectory() + L"\\..\\..\\presets";
}

// --- display ---------------------------------------------------------------

struct DisplayConfig {
    int32_t x = 0, y = 0, width = 640, height = 360;
    int32_t renderWidth = 640, renderHeight = 720;
    float frequency = 90.f;
};

class Display final : public vr::IVRDisplayComponent {
public:
    explicit Display(const DisplayConfig& c) : m_c(c) {}

    void GetWindowBounds(int32_t* x, int32_t* y, uint32_t* w, uint32_t* h) override
    {
        *x = m_c.x;
        *y = m_c.y;
        *w = static_cast<uint32_t>(m_c.width);
        *h = static_cast<uint32_t>(m_c.height);
    }
    bool IsDisplayOnDesktop() override { return true; }
    bool IsDisplayRealDisplay() override { return false; }
    void GetRecommendedRenderTargetSize(uint32_t* w, uint32_t* h) override
    {
        *w = static_cast<uint32_t>(m_c.renderWidth);
        *h = static_cast<uint32_t>(m_c.renderHeight);
    }
    void GetEyeOutputViewport(vr::EVREye eye, uint32_t* x, uint32_t* y, uint32_t* w,
                              uint32_t* h) override
    {
        *y = 0;
        *w = static_cast<uint32_t>(m_c.width / 2);
        *h = static_cast<uint32_t>(m_c.height);
        *x = eye == vr::Eye_Left ? 0 : *w;
    }
    void GetProjectionRaw(vr::EVREye, float* l, float* r, float* t, float* b) override
    {
        *l = -1.f;
        *r = 1.f;
        *t = -1.f;
        *b = 1.f;
    }
    vr::DistortionCoordinates_t ComputeDistortion(vr::EVREye, float u, float v) override
    {
        vr::DistortionCoordinates_t d{};
        d.rfBlue[0] = d.rfGreen[0] = d.rfRed[0] = u;
        d.rfBlue[1] = d.rfGreen[1] = d.rfRed[1] = v;
        return d;
    }
    bool ComputeInverseDistortion(vr::HmdVector2_t*, vr::EVREye, uint32_t, float, float) override
    {
        return false;
    }

private:
    DisplayConfig m_c;
};

// --- devices -----------------------------------------------------------------

class Device final : public vr::ITrackedDeviceServerDriver {
public:
    Device(const Spec& spec, std::unique_ptr<Display> display)
        : m_spec(spec), m_display(std::move(display))
    {
    }

    const Spec& spec() const { return m_spec; }
    bool created = false;   // TrackedDeviceAdded was called
    bool connected = true;  // deviceIsConnected
    bool tracking = true;   // poseIsValid + Running_OK
    Pose pose;
    std::map<std::string, float> inputValues;

    uint32_t index() const { return m_index; }

    vr::EVRInitError Activate(uint32_t objectId) override
    {
        m_index = objectId;
        auto* props = vr::VRProperties();
        const auto c = props->TrackedDeviceToPropertyContainer(objectId);
        m_container = c;

        props->SetStringProperty(c, vr::Prop_SerialNumber_String, m_spec.serial);
        props->SetStringProperty(c, vr::Prop_ManufacturerName_String, "VRChatRecalibrator");
        props->SetStringProperty(c, vr::Prop_TrackingSystemName_String, "testrig");
        props->SetUint64Property(c, vr::Prop_CurrentUniverseId_Uint64, kUniverseId);
        props->SetBoolProperty(c, vr::Prop_WillDriftInYaw_Bool, false);
        props->SetBoolProperty(c, vr::Prop_DeviceIsWireless_Bool, false);
        props->SetBoolProperty(c, vr::Prop_DeviceProvidesBatteryStatus_Bool, false);

        auto* input = vr::VRDriverInput();
        switch (m_spec.kind) {
        case Kind::Hmd:
            props->SetStringProperty(c, vr::Prop_ModelNumber_String, "testrig hmd");
            props->SetStringProperty(c, vr::Prop_RenderModelName_String, "generic_hmd");
            props->SetStringProperty(c, vr::Prop_InputProfilePath_String,
                                     "{testrig}/input/testrig_hmd_profile.json");
            props->SetFloatProperty(c, vr::Prop_UserIpdMeters_Float, 0.063f);
            props->SetFloatProperty(c, vr::Prop_UserHeadToEyeDepthMeters_Float, 0.f);
            props->SetFloatProperty(c, vr::Prop_DisplayFrequency_Float,
                                    vr::VRSettings()->GetFloat(kSection, "display_frequency"));
            props->SetFloatProperty(c, vr::Prop_SecondsFromVsyncToPhotons_Float, 0.011f);
            props->SetBoolProperty(c, vr::Prop_IsOnDesktop_Bool, false);
            props->SetBoolProperty(c, vr::Prop_DisplayDebugMode_Bool, true);
            input->CreateBooleanComponent(c, "/input/system/click", &m_bools["/input/system/click"]);
            break;
        case Kind::Controller:
            props->SetStringProperty(c, vr::Prop_ModelNumber_String, "testrig controller");
            props->SetStringProperty(c, vr::Prop_ControllerType_String, "testrig_controller");
            props->SetStringProperty(c, vr::Prop_RenderModelName_String, "vr_controller_vive_1_5");
            props->SetInt32Property(c, vr::Prop_ControllerRoleHint_Int32, m_spec.role);
            props->SetStringProperty(c, vr::Prop_InputProfilePath_String,
                                     "{testrig}/input/testrig_controller_profile.json");
            input->CreateBooleanComponent(c, "/input/system/click", &m_bools["/input/system/click"]);
            input->CreateBooleanComponent(c, "/input/trigger/click", &m_bools["/input/trigger/click"]);
            input->CreateScalarComponent(c, "/input/trigger/value", &m_scalars["/input/trigger/value"],
                                         vr::VRScalarType_Absolute,
                                         vr::VRScalarUnits_NormalizedOneSided);
            input->CreateHapticComponent(c, "/output/haptic", &m_haptic);
            break;
        case Kind::Tracker:
            props->SetStringProperty(c, vr::Prop_ModelNumber_String, "testrig tracker");
            props->SetStringProperty(c, vr::Prop_ControllerType_String, "testrig_tracker");
            props->SetStringProperty(c, vr::Prop_RenderModelName_String, "{htc}vr_tracker_vive_1_0");
            props->SetInt32Property(c, vr::Prop_ControllerRoleHint_Int32, m_spec.role);
            props->SetStringProperty(c, vr::Prop_InputProfilePath_String,
                                     "{testrig}/input/testrig_tracker_profile.json");
            break;
        }
        for (auto& [path, value] : inputValues) {
            ApplyInput(path, value);
        }
        Log("activated %s as device %u", m_spec.serial, objectId);
        return vr::VRInitError_None;
    }

    void Deactivate() override { m_index = vr::k_unTrackedDeviceIndexInvalid; }
    void EnterStandby() override {}

    void* GetComponent(const char* name) override
    {
        if (m_display && std::strcmp(name, vr::IVRDisplayComponent_Version) == 0) {
            return m_display.get();
        }
        return nullptr;
    }

    void DebugRequest(const char*, char* response, uint32_t size) override
    {
        if (size) {
            response[0] = 0;
        }
    }

    vr::DriverPose_t GetPose() override
    {
        vr::DriverPose_t d{};
        d.qWorldFromDriverRotation.w = 1;
        d.qDriverFromHeadRotation.w = 1;
        d.vecPosition[0] = pose.p[0];
        d.vecPosition[1] = pose.p[1];
        d.vecPosition[2] = pose.p[2];
        d.qRotation.w = pose.q[0];
        d.qRotation.x = pose.q[1];
        d.qRotation.y = pose.q[2];
        d.qRotation.z = pose.q[3];
        d.poseIsValid = connected && tracking;
        d.deviceIsConnected = connected;
        d.result = !connected  ? vr::TrackingResult_Uninitialized
                   : tracking ? vr::TrackingResult_Running_OK
                              : vr::TrackingResult_Running_OutOfRange;
        d.willDriftInYaw = false;
        d.shouldApplyHeadModel = false;
        return d;
    }

    void Submit()
    {
        if (m_index != vr::k_unTrackedDeviceIndexInvalid) {
            const vr::DriverPose_t d = GetPose();
            vr::VRServerDriverHost()->TrackedDevicePoseUpdated(m_index, d, sizeof(d));
        }
    }

    // Returns an error message or "".
    std::string SetInput(const std::string& path, float value)
    {
        if (!m_scalars.count(path) && !m_bools.count(path)) {
            if (m_index == vr::k_unTrackedDeviceIndexInvalid && m_spec.kind == Kind::Controller) {
                // Not activated yet: remembered and applied in Activate.
            } else {
                return "unknown input path " + path;
            }
        }
        inputValues[path] = value;
        ApplyInput(path, value);
        return {};
    }

private:
    void ApplyInput(const std::string& path, float value)
    {
        if (auto it = m_scalars.find(path); it != m_scalars.end()) {
            vr::VRDriverInput()->UpdateScalarComponent(it->second, value, 0);
        } else if (auto ib = m_bools.find(path); ib != m_bools.end()) {
            vr::VRDriverInput()->UpdateBooleanComponent(ib->second, value >= 0.5f, 0);
        }
    }

    Spec m_spec;
    std::unique_ptr<Display> m_display;
    uint32_t m_index = vr::k_unTrackedDeviceIndexInvalid;
    vr::PropertyContainerHandle_t m_container = vr::k_ulInvalidPropertyContainer;
    std::map<std::string, vr::VRInputComponentHandle_t> m_scalars;
    std::map<std::string, vr::VRInputComponentHandle_t> m_bools;
    vr::VRInputComponentHandle_t m_haptic = vr::k_ulInvalidInputComponentHandle;
};

// --- provider ----------------------------------------------------------------

struct Command {
    std::string line;
    std::promise<std::string> result;
};

class Provider final : public vr::IServerTrackedDeviceProvider {
public:
    vr::EVRInitError Init(vr::IVRDriverContext* ctx) override
    {
        VR_INIT_SERVER_DRIVER_CONTEXT(ctx);
        Log("testrig %s init", vrcr::Version());

        auto* s = vr::VRSettings();
        DisplayConfig dc;
        dc.x = s->GetInt32(kSection, "window_x");
        dc.y = s->GetInt32(kSection, "window_y");
        dc.width = s->GetInt32(kSection, "window_width");
        dc.height = s->GetInt32(kSection, "window_height");
        dc.renderWidth = s->GetInt32(kSection, "render_width");
        dc.renderHeight = s->GetInt32(kSection, "render_height");
        const bool display = s->GetBool(kSection, "display_component");
        m_creationDelay = std::chrono::milliseconds(
            std::max(0, s->GetInt32(kSection, "device_creation_delay_ms")));
        m_manualCreation = s->GetBool(kSection, "manual_device_creation");
        char preset[128] = {};
        s->GetString(kSection, "initial_preset", preset, sizeof(preset));

        for (const Spec& spec : kSpecs) {
            std::unique_ptr<Display> d;
            if (spec.kind == Kind::Hmd && display) {
                d = std::make_unique<Display>(dc);
            }
            m_devices.push_back(std::make_unique<Device>(spec, std::move(d)));
        }

        if (preset[0]) {
            const std::string err = LoadPreset(preset);
            Log("initial preset %s: %s", preset, err.empty() ? "ok" : err.c_str());
        }

        m_initTime = Clock::now();
        Create(*m_devices[0]); // HMD
        if (!m_manualCreation && m_creationDelay.count() == 0) {
            CreateAll();
        } else {
            Log("controllers/trackers delayed: delay %lld ms, manual %d",
                static_cast<long long>(m_creationDelay.count()), m_manualCreation ? 1 : 0);
        }

        m_pipe.Start(kPipeName, [this](const std::string& line) { return Enqueue(line); });
        return vr::VRInitError_None;
    }

    void Cleanup() override
    {
        m_pipe.Stop();
        {
            std::lock_guard lock(m_queueMutex);
            for (auto& c : m_queue) {
                c->result.set_value("error shutting down");
            }
            m_queue.clear();
            m_running = false;
        }
        Log("testrig cleanup");
        VR_CLEANUP_SERVER_DRIVER_CONTEXT();
        // Device objects are kept alive: vrserver may still hold pointers to them.
    }

    const char* const* GetInterfaceVersions() override { return vr::k_InterfaceVersions; }

    void RunFrame() override
    {
        std::deque<std::shared_ptr<Command>> commands;
        {
            std::lock_guard lock(m_queueMutex);
            commands.swap(m_queue);
        }
        for (auto& c : commands) {
            c->result.set_value(Execute(c->line));
        }

        if (!m_manualCreation && m_creationDelay.count() > 0 &&
            Clock::now() - m_initTime >= m_creationDelay) {
            CreateAll();
        }

        vr::VREvent_t ev;
        while (vr::VRServerDriverHost()->PollNextEvent(&ev, sizeof(ev))) {
        }

        const auto now = Clock::now();
        if (m_alwaysSubmit && now - m_lastSubmit >= std::chrono::milliseconds(4)) {
            m_lastSubmit = now;
            for (auto& d : m_devices) {
                d->Submit();
            }
        }
    }

    bool ShouldBlockStandbyMode() override { return false; }
    void EnterStandby() override {}
    void LeaveStandby() override {}

private:
    std::string Enqueue(const std::string& line)
    {
        auto cmd = std::make_shared<Command>();
        cmd->line = line;
        auto future = cmd->result.get_future();
        {
            std::lock_guard lock(m_queueMutex);
            if (!m_running) {
                return "error shutting down";
            }
            m_queue.push_back(cmd);
        }
        if (future.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
            return "error timeout (RunFrame not called)";
        }
        return future.get();
    }

    Device* Find(const std::string& serial)
    {
        for (auto& d : m_devices) {
            if (serial == d->spec().serial) {
                return d.get();
            }
        }
        return nullptr;
    }

    void Create(Device& d)
    {
        if (d.created) {
            return;
        }
        static constexpr vr::ETrackedDeviceClass kClass[] = {
            vr::TrackedDeviceClass_HMD, vr::TrackedDeviceClass_Controller,
            vr::TrackedDeviceClass_GenericTracker};
        d.created = vr::VRServerDriverHost()->TrackedDeviceAdded(
            d.spec().serial, kClass[static_cast<int>(d.spec().kind)], &d);
        Log("TrackedDeviceAdded %s -> %d", d.spec().serial, d.created ? 1 : 0);
        d.Submit();
    }

    void CreateAll()
    {
        for (auto& d : m_devices) {
            Create(*d);
        }
    }

    std::string LoadPreset(const std::string& name)
    {
        for (char ch : name) {
            if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-')) {
                return "invalid preset name";
            }
        }
        const std::wstring path =
            PresetDirectory() + L"\\" + std::wstring(name.begin(), name.end()) + L".json";
        std::ifstream f(path);
        if (!f) {
            return "preset not found: " + name;
        }
        nlohmann::json j;
        try {
            j = nlohmann::json::parse(f);
            std::vector<std::pair<Device*, Pose>> poses;
            for (auto& [serial, v] : j.at("devices").items()) {
                Device* d = Find(serial);
                if (!d) {
                    return "unknown device in preset: " + serial;
                }
                Pose p;
                for (int i = 0; i < 3; ++i) {
                    p.p[i] = v.at("position").at(i).get<double>();
                }
                for (int i = 0; i < 4; ++i) {
                    p.q[i] = v.at("rotation").at(i).get<double>();
                }
                if (!Normalize(p)) {
                    return "invalid pose for " + serial;
                }
                poses.emplace_back(d, p);
            }
            for (auto& [d, p] : poses) {
                d->pose = p;
            }
        } catch (const std::exception& e) {
            return std::string("bad preset json: ") + e.what();
        }
        return {};
    }

    static std::string FormatPose(const Pose& p)
    {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "%.9g %.9g %.9g %.9g %.9g %.9g %.9g", p.p[0], p.p[1],
                      p.p[2], p.q[0], p.q[1], p.q[2], p.q[3]);
        return buf;
    }

    std::string List()
    {
        nlohmann::json arr = nlohmann::json::array();
        for (auto& d : m_devices) {
            static constexpr const char* kKind[] = {"hmd", "controller", "tracker"};
            arr.push_back({{"serial", d->spec().serial},
                           {"kind", kKind[static_cast<int>(d->spec().kind)]},
                           {"created", d->created},
                           {"index", d->index() == vr::k_unTrackedDeviceIndexInvalid
                                         ? -1
                                         : static_cast<int>(d->index())},
                           {"connected", d->connected},
                           {"tracking", d->tracking},
                           {"position", d->pose.p},
                           {"rotation", d->pose.q},
                           {"inputs", d->inputValues}});
        }
        return arr.dump();
    }

    // Runs on the RunFrame thread.
    std::string Execute(const std::string& line)
    {
        std::istringstream in(line);
        std::string cmd, serial;
        in >> cmd;
        auto needDevice = [&](Device*& d) -> std::string {
            if (!(in >> serial)) {
                return "error missing serial";
            }
            d = Find(serial);
            return d ? std::string() : "error unknown device " + serial;
        };
        Device* d = nullptr;
        std::string err;

        if (cmd == "ping") {
            return "ok pong";
        }
        if (cmd == "list") {
            return "ok " + List();
        }
        if (cmd == "preset") {
            std::string name;
            in >> name;
            err = LoadPreset(name);
            if (!err.empty()) {
                return "error " + err;
            }
            SubmitAll();
            return "ok";
        }
        if (cmd == "set_pose") {
            if (!(err = needDevice(d)).empty()) {
                return err;
            }
            Pose p;
            if (!(in >> p.p[0] >> p.p[1] >> p.p[2] >> p.q[0] >> p.q[1] >> p.q[2] >> p.q[3]) ||
                !Normalize(p)) {
                return "error usage: set_pose <serial> px py pz qw qx qy qz";
            }
            d->pose = p;
            d->Submit();
            return "ok";
        }
        if (cmd == "get_pose") {
            if (!(err = needDevice(d)).empty()) {
                return err;
            }
            return "ok " + FormatPose(d->pose);
        }
        if (cmd == "set_input") {
            if (!(err = needDevice(d)).empty()) {
                return err;
            }
            std::string path;
            float value = 0;
            if (!(in >> path >> value)) {
                return "error usage: set_input <serial> <path> <value>";
            }
            err = d->SetInput(path, value);
            return err.empty() ? "ok" : "error " + err;
        }
        if (cmd == "remove_device" || cmd == "add_device") {
            if (!(err = needDevice(d)).empty()) {
                return err;
            }
            if (cmd == "add_device") {
                d->connected = true;
                if (!d->created) {
                    Create(*d);
                    return d->created ? "ok" : "error TrackedDeviceAdded failed";
                }
            } else {
                d->connected = false;
            }
            d->Submit();
            return "ok";
        }
        if (cmd == "create_devices") {
            CreateAll();
            return "ok";
        }
        if (cmd == "lose_tracking") {
            if (!(err = needDevice(d)).empty()) {
                return err;
            }
            std::string mode = "on";
            in >> mode;
            d->tracking = mode == "off";
            d->Submit();
            return "ok";
        }
        if (cmd == "submit_mode") {
            std::string mode;
            in >> mode;
            if (mode != "always" && mode != "on_change") {
                return "error usage: submit_mode always|on_change";
            }
            m_alwaysSubmit = mode == "always";
            return "ok";
        }
        if (cmd == "quit") {
            // Asks vrserver to shut SteamVR down gracefully (every driver's Cleanup runs,
            // apps get VREvent_Quit). Used by scripts/steamvr-test.ps1 stop: closing the
            // vrmonitor window does not quit a SteamVR that is already up.
            vr::VREvent_Data_t data{};
            vr::VRServerDriverHost()->VendorSpecificEvent(0, vr::VREvent_DriverRequestedQuit, data, 0);
            return "ok";
        }
        return "error unknown command '" + cmd + "'";
    }

    void SubmitAll()
    {
        for (auto& d : m_devices) {
            d->Submit();
        }
    }

    std::vector<std::unique_ptr<Device>> m_devices;
    PipeServer m_pipe;
    std::mutex m_queueMutex;
    std::deque<std::shared_ptr<Command>> m_queue;
    bool m_running = true;
    bool m_alwaysSubmit = true;
    bool m_manualCreation = false;
    std::chrono::milliseconds m_creationDelay{0};
    Clock::time_point m_initTime;
    Clock::time_point m_lastSubmit;
};

Provider g_provider;

} // namespace
} // namespace testrig

HMD_DLL_EXPORT void* HmdDriverFactory(const char* pInterfaceName, int* pReturnCode)
{
    if (std::strcmp(pInterfaceName, vr::IServerTrackedDeviceProvider_Version) == 0) {
        return &testrig::g_provider;
    }
    if (pReturnCode) {
        *pReturnCode = vr::VRInitError_Init_InterfaceNotFound;
    }
    return nullptr;
}
