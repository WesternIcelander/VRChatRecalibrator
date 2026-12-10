// vrchatrecal_overlay.exe: the SteamVR dashboard page of the T-pose
// calibrator. Started by the driver (step 12.1); talks to it over the pipe.
//
// VR mode: VR_Init(VRApplication_Overlay) (after checking with a Background
// init that vrserver is running, so the overlay never starts SteamVR), a
// dashboard overlay "vrchatrecal.dashboard" with thumbnail and mouse input,
// ImGui rendered into a D3D11 texture (30 Hz while visible, 1 Hz otherwise).
// Dashboard open/close is reported to the driver (ARMED -> ACTIVE happens when
// it closes); the floor transform is sent on (re)connect, on chaperone changes,
// before record/arm and whenever it changed (checked at ~4 Hz: space drag in
// OpenVR Advanced Settings moves the standing zero without an event), with the
// play-space offset against the saved chaperone (9.6). Exits on VREvent_Quit
// and when the driver's status
// says overlay_should_quit.
//
// Offline mode (--render-png): see options.h and offline.cpp.

#include <windows.h>

#include <shellapi.h>

#include <openvr.h>

#include <imgui.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "chaperone_vr.h"
#include "config.h"
#include "driver_link.h"
#include "input.h"
#include "ipc_protocol.h"
#include "log.h"
#include "options.h"
#include "renderer_d3d11.h"
#include "ui.h"
#include "version.h"

namespace vrcr::overlay {

namespace {

using Clock = std::chrono::steady_clock;

constexpr char kOverlayKey[] = "vrchatrecal.dashboard";
constexpr char kOverlayName[] = "T-Pose Calibrator";
constexpr wchar_t kMutexName[] = L"Local\\VRChatRecalibratorOverlay";
constexpr auto kVrInitTimeout = std::chrono::seconds(60); // started by the driver while vrserver starts
constexpr auto kNoticeDuration = std::chrono::seconds(8);

std::string Narrow(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::filesystem::path ExeDir()
{
    wchar_t buf[MAX_PATH * 4] = {};
    GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return std::filesystem::path(buf).parent_path();
}

// Package: bin/win64/vrchatrecal_overlay.exe + resources/thumbnail.png;
// dev build: build/bin/<Config>/resources/thumbnail.png (copied post-build).
std::filesystem::path FindThumbnail()
{
    const std::filesystem::path dir = ExeDir();
    for (const auto& p : {dir / ".." / ".." / "resources" / "thumbnail.png", dir / "resources" / "thumbnail.png"}) {
        std::error_code ec;
        if (std::filesystem::exists(p, ec))
            return std::filesystem::weakly_canonical(p, ec);
    }
    return {};
}

// The driver's data folder (setting driver_vrchatrecal.data_dir, as the
// driver reads it), else %APPDATA%\VRChatRecalibrator.
std::filesystem::path DataDir()
{
    char buf[1024] = {};
    vr::EVRSettingsError err = vr::VRSettingsError_None;
    if (vr::VRSettings())
        vr::VRSettings()->GetString("driver_vrchatrecal", "data_dir", buf, sizeof(buf), &err);
    if (err == vr::VRSettingsError_None && buf[0]) {
        wchar_t wide[1024] = {};
        MultiByteToWideChar(CP_UTF8, 0, buf, -1, wide, static_cast<int>(std::size(wide)));
        wchar_t expanded[2048] = {};
        if (ExpandEnvironmentStringsW(wide, expanded, static_cast<DWORD>(std::size(expanded))) > 0)
            return std::filesystem::path(expanded);
    }
    return AppDataDir();
}

std::array<double, 12> FloorTransform()
{
    const vr::HmdMatrix34_t m = vr::VRSystem()->GetRawZeroPoseToStandingAbsoluteTrackingPose();
    std::array<double, 12> a{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c)
            a[static_cast<std::size_t>(r * 4 + c)] = m.m[r][c];
    }
    return a;
}

std::string StringProp(vr::TrackedDeviceIndex_t i, vr::ETrackedDeviceProperty prop)
{
    char buf[vr::k_unMaxPropertyStringSize] = {};
    vr::VRSystem()->GetStringTrackedDeviceProperty(i, prop, buf, sizeof(buf));
    return buf;
}

// serial -> SteamVR tracker role (settings section "trackers",
// key "/devices/<Prop_RegisteredDeviceType_String>").
std::map<std::string, std::string> ReadTrackerRoles()
{
    std::map<std::string, std::string> roles;
    for (vr::TrackedDeviceIndex_t i = 0; i < vr::k_unMaxTrackedDeviceCount; ++i) {
        if (vr::VRSystem()->GetTrackedDeviceClass(i) != vr::TrackedDeviceClass_GenericTracker)
            continue;
        const std::string serial = StringProp(i, vr::Prop_SerialNumber_String);
        if (serial.empty())
            continue;
        // Device path "<driver>/<device>", e.g. "htc/vive_trackerLHR-1234" or "testrig/testrig-hip".
        std::string type = StringProp(i, vr::Prop_RegisteredDeviceType_String);
        if (type.empty())
            type = StringProp(i, vr::Prop_TrackingSystemName_String) + "/" + serial;
        char buf[256] = {};
        vr::EVRSettingsError err = vr::VRSettingsError_None;
        vr::VRSettings()->GetString("trackers", ("/devices/" + type).c_str(), buf, sizeof(buf), &err);
        if (err == vr::VRSettingsError_None && buf[0])
            roles[serial] = buf;
    }
    return roles;
}

// VR_Init as an overlay app, retried while vrserver starts. The Background
// init first fails if vrserver isn't running (it never starts SteamVR).
vr::IVRSystem* InitVr()
{
    const auto deadline = Clock::now() + kVrInitTimeout;
    vr::EVRInitError err = vr::VRInitError_None;
    for (int attempt = 1;; ++attempt) {
        if (vr::VR_Init(&err, vr::VRApplication_Background)) {
            vr::VR_Shutdown();
            if (vr::IVRSystem* sys = vr::VR_Init(&err, vr::VRApplication_Overlay)) {
                Log("VR_Init ok (attempt " + std::to_string(attempt) + ")");
                return sys;
            }
        }
        if (Clock::now() >= deadline) {
            Log(std::string("VR_Init failed: ") + vr::VR_GetVRInitErrorAsEnglishDescription(err));
            return nullptr;
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

class VrApp {
public:
    explicit VrApp(const Options& opts) : opts_(opts) {}
    int Run();

private:
    bool CreateOverlay();
    void PollEvents();
    void SendFloor(const char* why);
    void CheckFloor();
    void ReportDashboard(bool open);
    void HandleActions(const std::vector<UiAction>& actions);
    void RenderFrame(float dt);

    const Options& opts_;
    DriverLink link_;
    Renderer renderer_;
    Ui ui_;
    TestClicker clicker_;
    vr::VROverlayHandle_t overlay_ = vr::k_ulOverlayHandleInvalid;
    vr::VROverlayHandle_t thumbnail_ = vr::k_ulOverlayHandleInvalid;
    bool quit_ = false;
    int reportedDashboard_ = -1; // -1 unknown, 0 closed, 1 open
    std::uint64_t linkGeneration_ = 0;
    std::map<std::string, std::string> trackerRoles_;
    Clock::time_point lastPng_{};
    bool clicksStarted_ = false;
    std::array<double, 12> lastFloor_{};
    std::optional<double> lastOffset_;
    bool floorSent_ = false;
    Clock::time_point lastFloorCheck_{};
    Clock::time_point lastOffsetRead_{};
};

bool VrApp::CreateOverlay()
{
    vr::IVROverlay* ov = vr::VROverlay();
    vr::EVROverlayError e = ov->CreateDashboardOverlay(kOverlayKey, kOverlayName, &overlay_, &thumbnail_);
    if (e != vr::VROverlayError_None) {
        Log(std::string("CreateDashboardOverlay failed: ") + ov->GetOverlayErrorNameFromEnum(e));
        return false;
    }
    ov->SetOverlayWidthInMeters(overlay_, 2.5f);
    ov->SetOverlayInputMethod(overlay_, vr::VROverlayInputMethod_Mouse);
    vr::HmdVector2_t scale{{static_cast<float>(kTextureWidth), static_cast<float>(kTextureHeight)}};
    ov->SetOverlayMouseScale(overlay_, &scale);
    ov->SetOverlayFlag(overlay_, vr::VROverlayFlags_SendVRDiscreteScrollEvents, true);

    const std::filesystem::path thumb = FindThumbnail();
    if (thumb.empty()) {
        Log("thumbnail.png not found next to the overlay");
    } else {
        e = ov->SetOverlayFromFile(thumbnail_, PathText(thumb).c_str());
        Log("thumbnail " + PathText(thumb) + ": " + ov->GetOverlayErrorNameFromEnum(e));
    }
    return true;
}

void VrApp::SendFloor(const char* why)
{
    ipc::Request r;
    r.command = ipc::Command::Floor;
    r.raw_to_standing = FloorTransform();
    r.play_space_offset = chaperone::ReadPlaySpaceOffset(r.raw_to_standing);
    lastOffsetRead_ = Clock::now();
    lastFloor_ = r.raw_to_standing;
    lastOffset_ = r.play_space_offset;
    floorSent_ = true;
    link_.Post(r);
    char off[64] = "unknown";
    if (r.play_space_offset)
        std::snprintf(off, sizeof off, "%+.3f m", *r.play_space_offset);
    Log(std::string("floor sent (") + why + "), standing y " + std::to_string(r.raw_to_standing[7]) +
        ", play space offset " + off);
}

// Status-poll rate (~4 Hz): resend the floor when the transform changed (a
// space drag doesn't always come with a chaperone event) or the play-space
// offset changed; the offset (saved chaperone export) is re-read once a second.
void VrApp::CheckFloor()
{
    const Clock::time_point now = Clock::now();
    if (!floorSent_ || now - lastFloorCheck_ < std::chrono::milliseconds(250))
        return;
    lastFloorCheck_ = now;
    const std::array<double, 12> floor = FloorTransform();
    bool changed = false;
    for (std::size_t i = 0; i < floor.size(); ++i)
        changed = changed || std::abs(floor[i] - lastFloor_[i]) > 1e-4;
    if (changed) {
        SendFloor("changed");
        return;
    }
    if (now - lastOffsetRead_ >= std::chrono::seconds(1)) {
        lastOffsetRead_ = now;
        const std::optional<double> off = chaperone::ReadPlaySpaceOffset(floor);
        if (off.has_value() != lastOffset_.has_value() || (off && std::abs(*off - *lastOffset_) > 0.005))
            SendFloor("play space offset changed");
    }
}

void VrApp::ReportDashboard(bool open)
{
    if (reportedDashboard_ == (open ? 1 : 0))
        return;
    reportedDashboard_ = open ? 1 : 0;
    ipc::Request r;
    r.command = ipc::Command::Dashboard;
    r.dashboard_open = open;
    link_.Post(r);
    Log(std::string("dashboard ") + (open ? "opened" : "closed"));
}

void VrApp::PollEvents()
{
    vr::VREvent_t e{};
    while (vr::VRSystem()->PollNextEvent(&e, sizeof(e))) {
        switch (e.eventType) {
        case vr::VREvent_Quit:
            Log("VREvent_Quit: exiting");
            vr::VRSystem()->AcknowledgeQuit_Exiting();
            quit_ = true;
            break;
        case vr::VREvent_DashboardActivated:
            ReportDashboard(true);
            break;
        case vr::VREvent_DashboardDeactivated:
            ReportDashboard(false);
            break;
        case vr::VREvent_ChaperoneUniverseHasChanged:
        case vr::VREvent_ChaperoneDataHasChanged:
        case vr::VREvent_ChaperoneSettingsHaveChanged:
        case vr::VREvent_ChaperoneFlushCache:
        case vr::VREvent_ChaperoneRoomSetupCommitted:
        case vr::VREvent_SeatedZeroPoseReset: {
            const std::string name = vr::VRSystem()->GetEventTypeNameFromEnum(static_cast<vr::EVREventType>(e.eventType));
            if (opts_.ignore_chaperone_events)
                Log("ignored " + name);
            else
                SendFloor(name.c_str());
            break;
        }
        default:
            break;
        }
    }
    while (vr::VROverlay()->PollNextOverlayEvent(overlay_, &e, sizeof(e))) {
        FeedOverlayEvent(e, static_cast<float>(kTextureHeight));
    }
}

void VrApp::HandleActions(const std::vector<UiAction>& actions)
{
    for (const auto& a : actions) {
        if (a.type == UiAction::Type::Arm || a.type == UiAction::Type::Record)
            SendFloor(a.type == UiAction::Type::Arm ? "before arm" : "before record");
        const ipc::Request r = ToRequest(a);
        Log(std::string("ui: ") + ipc::RequestToJson(r).dump());
        link_.Post(r);
    }
}

void VrApp::RenderFrame(float dt)
{
    static const float clear[4] = {0, 0, 0, 1};
    if (opts_.test_image) {
        renderer_.RenderTestPattern();
    } else {
        const DriverLink::State ls = link_.Get();
        UiInput in;
        in.driver_connected = ls.connected;
        in.link_error = ls.error;
        in.status = ls.status;
        if (!ls.notice.empty() && Clock::now() - ls.notice_at < kNoticeDuration)
            in.notice = ls.notice;
        in.tracker_roles = trackerRoles_;
        in.now = std::time(nullptr);

        renderer_.BeginFrame(dt);
        std::vector<UiAction> actions;
        ui_.Draw(in, actions);
        renderer_.EndFrame(clear);
        HandleActions(actions);
    }

    vr::Texture_t tex{renderer_.Texture(), vr::TextureType_DirectX, vr::ColorSpace_Auto};
    const vr::EVROverlayError e = vr::VROverlay()->SetOverlayTexture(overlay_, &tex);
    static int lastError = -1; // log the first result and every change
    if (static_cast<int>(e) != lastError) {
        Log(std::string("SetOverlayTexture: ") + vr::VROverlay()->GetOverlayErrorNameFromEnum(e));
        lastError = static_cast<int>(e);
    }

    if (!opts_.dump_png.empty() && Clock::now() - lastPng_ >= std::chrono::seconds(1)) {
        lastPng_ = Clock::now();
        std::string err;
        if (!renderer_.SavePng(Utf8Path(opts_.dump_png), &err))
            Log("dump-png: " + err);
    }
}

int VrApp::Run()
{
    if (!InitVr())
        return 2;
    LogOpen(opts_.log_path.empty() ? DataDir() / "overlay.log" : Utf8Path(opts_.log_path));

    int code = 0;
    if (!CreateOverlay()) {
        vr::VR_Shutdown();
        return 3;
    }
    int32_t adapter = -1;
    vr::VRSystem()->GetDXGIOutputInfo(&adapter);
    std::string err;
    if (!renderer_.Init(adapter, kTextureWidth, kTextureHeight, &err)) {
        Log("renderer: " + err);
        vr::VROverlay()->DestroyOverlay(overlay_);
        vr::VR_Shutdown();
        return 3;
    }
    Log("renderer: " + renderer_.AdapterName() + (opts_.test_image ? ", test image" : ""));
    std::string warning;
    if (!ui_.Setup(&warning))
        Log("fonts: " + warning);
    for (const auto& c : opts_.test_clicks)
        clicker_.Add(c);

    link_.Start();
    ReportDashboard(vr::VROverlay()->IsDashboardVisible());

    Clock::time_point lastFrame = Clock::now() - std::chrono::seconds(10);
    Clock::time_point lastRoles{};
    while (!quit_) {
        PollEvents();
        if (quit_)
            break;

        const DriverLink::State ls = link_.Get();
        if (ls.connected && ls.generation != linkGeneration_) {
            // (Re)connected: the driver may have restarted, resend what it needs.
            linkGeneration_ = ls.generation;
            reportedDashboard_ = -1;
            ReportDashboard(vr::VROverlay()->IsDashboardVisible());
            SendFloor("connected");
        }
        if (ls.connected && ls.status && ls.status->overlay_should_quit) {
            Log("driver asked the overlay to quit");
            break;
        }
        if (ls.connected)
            CheckFloor();
        // Events can be missed (e.g. while starting): compare with the real state.
        ReportDashboard(vr::VROverlay()->IsDashboardVisible());

        const Clock::time_point now = Clock::now();
        if (now - lastRoles >= std::chrono::seconds(2)) {
            lastRoles = now;
            trackerRoles_ = ReadTrackerRoles();
        }

        const bool visible = vr::VROverlay()->IsOverlayVisible(overlay_);
        // Like a real pointer: clicks only once the page is shown and has a status.
        if (!clicksStarted_ && clicker_.Busy() && ls.status && visible) {
            clicksStarted_ = true;
            Log("test-click: starting");
        }
        const bool clicking = clicksStarted_ && clicker_.Busy();
        const auto interval = (visible || clicking) ? std::chrono::milliseconds(33) : std::chrono::milliseconds(1000);
        if (now - lastFrame >= interval) {
            const float dt = std::chrono::duration<float>(now - lastFrame).count();
            lastFrame = now;
            if (clicking) {
                clicker_.Pump([&](const std::string& spec, float& x, float& y) {
                    return ParseClickPoint(spec, x, y) || ui_.FindWidget(spec, x, y);
                },
                              static_cast<float>(kTextureHeight), [](const std::string& l) { Log(l); });
            }
            RenderFrame(dt);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(visible || clicking ? 10 : 50));
    }

    link_.Stop();
    renderer_.Shutdown();
    vr::VROverlay()->DestroyOverlay(overlay_);
    vr::VR_Shutdown();
    Log("exit");
    return code;
}

} // namespace

int RunVr(const Options& opts)
{
    // Single instance (the driver also checks this mutex before starting us).
    HANDLE mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex)
            CloseHandle(mutex);
        LogOpen(opts.log_path.empty() ? AppDataDir() / "overlay.log" : Utf8Path(opts.log_path));
        Log("another vrchatrecal_overlay is running: exiting");
        return 4;
    }
    Log(std::string("vrchatrecal_overlay ") + Version() + " starting (pid " + std::to_string(GetCurrentProcessId()) +
        ")");
    VrApp app(opts);
    const int code = app.Run();
    if (code == 2)
        LogOpen(opts.log_path.empty() ? AppDataDir() / "overlay.log" : Utf8Path(opts.log_path));
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return code;
}

} // namespace vrcr::overlay

namespace {

int Usage(const std::string& msg)
{
    vrcr::overlay::Log("usage error: " + msg);
    return 1;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    using namespace vrcr::overlay;

    // Offline runs from a console print their log there.
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* f = nullptr;
        freopen_s(&f, "CONOUT$", "w", stderr);
        LogToStderr(true);
    }

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i)
        args.push_back(Narrow(argv[i]));
    LocalFree(argv);

    Options opts;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        const bool hasValue = i + 1 < args.size();
        if (a == "--log" && hasValue) {
            opts.log_path = args[++i];
        } else if (a == "--ignore-chaperone-events") {
            opts.ignore_chaperone_events = true;
        } else if (a == "--test-image") {
            opts.test_image = true;
        } else if (a == "--dump-png" && hasValue) {
            opts.dump_png = args[++i];
        } else if (a == "--test-click" && hasValue) {
            opts.test_clicks.push_back(args[++i]);
        } else if (a == "--render-png" && hasValue) {
            opts.render_png = args[++i];
        } else if (a == "--fake-status" && hasValue) {
            opts.fake_status = args[++i];
        } else if (a == "--actions-out" && hasValue) {
            opts.actions_out = args[++i];
        } else if (a == "--layout-json" && hasValue) {
            opts.layout_json = args[++i];
        } else if (a == "--live-pipe" && hasValue) {
            opts.live_pipe = args[++i];
        } else {
            return Usage("unknown or incomplete option " + a);
        }
    }

    if (!opts.render_png.empty()) {
        if (!opts.log_path.empty())
            LogOpen(Utf8Path(opts.log_path));
        return RunOffline(opts);
    }
    if (!opts.fake_status.empty() || !opts.actions_out.empty() || !opts.layout_json.empty() || !opts.live_pipe.empty())
        return Usage("--fake-status, --live-pipe, --actions-out and --layout-json need --render-png");
#ifndef VRCR_DEBUG_COMMANDS
    if (!opts.test_clicks.empty())
        return Usage("--test-click is only available in debug builds (or with --render-png)");
#endif
    return RunVr(opts);
}
