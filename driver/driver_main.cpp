// Entry point of driver_vrchatrecal.dll: HmdDriverFactory and the
// IServerTrackedDeviceProvider. The provider adds no devices of its own; it
// hosts the hooks, and the Controller (state machine, IPC, recording, replay).
#include <windows.h>

#include <openvr_driver.h>

#include <atomic>
#include <cstring>
#include <exception>
#include <filesystem>
#include <string>

#include "controller.h"
#include "device_map.h"
#include "hooks.h"
#include "log.h"
#include "overlay_launcher.h"
#include "pose_state.h"
#include "replay.h"
#include "trigger_watch.h"
#include "version.h"

#define HMD_DLL_EXPORT extern "C" __declspec(dllexport)

namespace vrcr {
namespace {

constexpr const char* kSettingsSection = "driver_vrchatrecal";

// Optional string setting driver_vrchatrecal.data_dir: folder for config.json,
// snapshot.json and driver.log instead of %APPDATA%\VRChatRecalibrator
// (used by the integration tests so they never touch the user's files).
// Environment variables (%LOCALAPPDATA%) are expanded. Empty if unset.
std::wstring DataDirSetting()
{
    vr::IVRSettings* settings = vr::VRSettings();
    if (!settings) {
        return {};
    }
    char buf[1024] = {};
    vr::EVRSettingsError err = vr::VRSettingsError_None;
    settings->GetString(kSettingsSection, "data_dir", buf, sizeof buf, &err);
    if (err != vr::VRSettingsError_None || buf[0] == '\0') {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, buf, -1, nullptr, 0);
    if (n <= 1) {
        return {};
    }
    std::wstring raw(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, buf, -1, raw.data(), n);
    raw.resize(static_cast<size_t>(n - 1));
    const DWORD m = ExpandEnvironmentStringsW(raw.c_str(), nullptr, 0);
    if (m == 0) {
        return raw;
    }
    std::wstring expanded(m, L'\0');
    ExpandEnvironmentStringsW(raw.c_str(), expanded.data(), m);
    expanded.resize(m - 1);
    return expanded;
}

// String setting of the driver_vrchatrecal section, "" if unset.
std::string StringSetting(const char* key)
{
    vr::IVRSettings* settings = vr::VRSettings();
    if (!settings) {
        return {};
    }
    char buf[256] = {};
    vr::EVRSettingsError err = vr::VRSettingsError_None;
    settings->GetString(kSettingsSection, key, buf, sizeof buf, &err);
    return err == vr::VRSettingsError_None ? std::string(buf) : std::string();
}

// Bool setting of the driver_vrchatrecal section, `fallback` if unset.
bool BoolSetting(const char* key, bool fallback)
{
    vr::IVRSettings* settings = vr::VRSettings();
    if (!settings) {
        return fallback;
    }
    vr::EVRSettingsError err = vr::VRSettingsError_None;
    const bool value = settings->GetBool(kSettingsSection, key, &err);
    return err == vr::VRSettingsError_None ? value : fallback;
}

class DeviceProvider final : public vr::IServerTrackedDeviceProvider {
public:
    vr::EVRInitError Init(vr::IVRDriverContext* pDriverContext) override
    {
        VR_INIT_SERVER_DRIVER_CONTEXT(pDriverContext);
        const std::wstring dataDirOverride = DataDirSetting();
        log::SetDataDirectory(dataDirOverride);
        log::Init();
        VRCR_LOG("vrchatrecal %s loaded (pid %lu)", Version(), GetCurrentProcessId());
        if (!dataDirOverride.empty()) {
            VRCR_LOG("data folder from setting %s.data_dir", kSettingsSection);
        }
        pose_state::Reset();
        device_map::Reset();
        // Test-only fault injection (9.3): driver_vrchatrecal.debug_hook_failure.
        if (const std::string failure = StringSetting("debug_hook_failure"); !failure.empty()) {
            hooks::SetDebugFailure(failure);
        }
        if (!hooks::Install()) {
            VRCR_LOG("pose hook unavailable: %s", hooks::GetStatus().error.c_str());
        }
        // Input components created from now on are seen; ones created before
        // (drivers loaded earlier) are not (8.2).
        trigger_watch::Install();
        try {
            m_controller.Init(std::filesystem::path(log::DataDirectory()));
        } catch (const std::exception& ex) {
            VRCR_LOG("controller init failed: %s", ex.what());
        } catch (...) {
            VRCR_LOG("controller init failed");
        }
        // Dashboard overlay (12.1); driver_vrchatrecal.launch_overlay = false turns
        // this off (test mode does, so tests start their own overlay).
        if (BoolSetting("launch_overlay", true)) {
            overlay_launcher::Start();
        } else {
            VRCR_LOG("overlay: not started (%s.launch_overlay is false)", kSettingsSection);
        }
        return vr::VRInitError_None;
    }

    void Cleanup() override
    {
        VRCR_LOG("vrchatrecal cleanup");
        try {
            // The overlay polls status at ~4 Hz and exits when it says
            // overlay_should_quit; keep answering while waiting for it (12.1).
            m_controller.RequestOverlayQuit();
            overlay_launcher::Stop([this] { m_controller.ServeIpc(); }, 2000);
        } catch (...) {
            VRCR_LOG("overlay stop: exception");
        }
        try {
            m_controller.Shutdown();
        } catch (...) {
            VRCR_LOG("controller shutdown: exception");
        }
        hooks::Uninstall();
        replay::ReleaseRetired(); // no detour can read a replay table any more
        log::Shutdown();
        VR_CLEANUP_SERVER_DRIVER_CONTEXT();
    }

    const char* const* GetInterfaceVersions() override { return vr::k_InterfaceVersions; }

    void RunFrame() override
    {
        try {
            PollEvents();
            if (m_standby.exchange(false)) {
                m_controller.OnStandby();
            }
            hooks::CheckChain();
            device_map::RefreshDeviceInfo();
            trigger_watch::RunFrame();
            m_controller.RunFrame();
            const int64_t now = pose_state::SteadyNowNs();
            if (now - m_lastDeviceLogNs >= kDeviceLogIntervalNs) {
                m_lastDeviceLogNs = now;
                device_map::LogDeviceList();
            }
        } catch (const std::exception& ex) {
            VRCR_LOG("RunFrame: exception: %s", ex.what());
        } catch (...) {
            VRCR_LOG("RunFrame: exception");
        }
    }

    bool ShouldBlockStandbyMode() override { return false; }
    // SteamVR standby (headset idle/off): anything in progress is cancelled
    // on the RunFrame thread (9.5); also VREvent_EnterStandbyMode in PollEvents.
    void EnterStandby() override
    {
        VRCR_LOG("SteamVR: EnterStandby");
        m_standby.store(true);
    }
    void LeaveStandby() override { VRCR_LOG("SteamVR: LeaveStandby"); }

private:
    static constexpr int64_t kDeviceLogIntervalNs = 5000000000LL;

    void PollEvents()
    {
        vr::IVRServerDriverHost* host = vr::VRServerDriverHost();
        if (!host) {
            return;
        }
        vr::VREvent_t event{};
        while (host->PollNextEvent(&event, sizeof event)) {
            if (event.eventType == vr::VREvent_EnterStandbyMode) {
                VRCR_LOG("SteamVR: VREvent_EnterStandbyMode");
                m_standby.store(true);
            } else if (event.eventType == vr::VREvent_LeaveStandbyMode) {
                VRCR_LOG("SteamVR: VREvent_LeaveStandbyMode");
            }
            if (event.eventType == vr::VREvent_TrackedDeviceActivated) {
                pose_state::RequestRefresh(event.trackedDeviceIndex);
            }
        }
    }

    int64_t m_lastDeviceLogNs = 0;
    std::atomic<bool> m_standby{false};
    Controller m_controller;
};

DeviceProvider g_provider;

} // namespace
} // namespace vrcr

HMD_DLL_EXPORT void* HmdDriverFactory(const char* pInterfaceName, int* pReturnCode)
{
    if (std::strcmp(pInterfaceName, vr::IServerTrackedDeviceProvider_Version) == 0) {
        return &vrcr::g_provider;
    }
    if (pReturnCode) {
        *pReturnCode = vr::VRInitError_Init_InterfaceNotFound;
    }
    return nullptr;
}
