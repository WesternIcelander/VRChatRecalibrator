// Entry point of driver_vrchatrecal.dll: HmdDriverFactory and the
// IServerTrackedDeviceProvider. The provider adds no devices of its own; it
// only hosts the hooks, state machine and IPC (later phases).
#include <windows.h>

#include <openvr_driver.h>

#include <cstring>

#include "hooks.h"
#include "log.h"
#include "pose_state.h"
#include "version.h"

#define HMD_DLL_EXPORT extern "C" __declspec(dllexport)

namespace vrcr {
namespace {

class DeviceProvider final : public vr::IServerTrackedDeviceProvider {
public:
    vr::EVRInitError Init(vr::IVRDriverContext* pDriverContext) override
    {
        VR_INIT_SERVER_DRIVER_CONTEXT(pDriverContext);
        log::Init();
        VRCR_LOG("vrchatrecal %s loaded (pid %lu)", Version(), GetCurrentProcessId());
        pose_state::Reset();
        if (!hooks::Install()) {
            VRCR_LOG("pose hook unavailable: %s", hooks::GetStatus().error.c_str());
        }
        return vr::VRInitError_None;
    }

    void Cleanup() override
    {
        VRCR_LOG("vrchatrecal cleanup");
        hooks::Uninstall();
        log::Shutdown();
        VR_CLEANUP_SERVER_DRIVER_CONTEXT();
    }

    const char* const* GetInterfaceVersions() override { return vr::k_InterfaceVersions; }

    void RunFrame() override {}

    bool ShouldBlockStandbyMode() override { return false; }
    void EnterStandby() override {}
    void LeaveStandby() override {}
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
