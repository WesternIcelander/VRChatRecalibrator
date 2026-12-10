#pragma once

// Header-only OpenVR client side of chaperone.h (overlay, ipc_cli, vrprobe:
// everything that links openvr_api). Needs a VR_Init'ed process.

#include <openvr.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>

#include "chaperone.h"

namespace vrcr::chaperone {

// GetRawZeroPoseToStandingAbsoluteTrackingPose, row-major 3x4.
inline std::array<double, 12> ReadRawToStanding()
{
    const vr::HmdMatrix34_t m = vr::VRSystem()->GetRawZeroPoseToStandingAbsoluteTrackingPose();
    std::array<double, 12> a{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c)
            a[static_cast<std::size_t>(r * 4 + c)] = m.m[r][c];
    }
    return a;
}

// The saved chaperone (IVRChaperoneSetup::ExportLiveToBuffer; a working-set
// preview doesn't change it), "" if unavailable.
inline std::string ExportSavedChaperone()
{
    vr::IVRChaperoneSetup* cs = vr::VRChaperoneSetup();
    if (!cs)
        return {};
    uint32_t len = 0;
    cs->ExportLiveToBuffer(nullptr, &len, false);
    if (len == 0 || len > 4 * 1024 * 1024)
        return {};
    std::string buf(len, '\0');
    if (!cs->ExportLiveToBuffer(buf.data(), &len, false))
        return {};
    buf.resize(std::strlen(buf.c_str()));
    return buf;
}

// PlaySpaceVerticalOffset for the running SteamVR.
inline std::optional<double> ReadPlaySpaceOffset(const std::array<double, 12>& rawToStanding)
{
    const std::string saved = ExportSavedChaperone();
    if (saved.empty())
        return std::nullopt;
    const uint64_t universe = vr::VRSystem()->GetUint64TrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd,
                                                                             vr::Prop_CurrentUniverseId_Uint64);
    return PlaySpaceVerticalOffset(saved, universe, rawToStanding);
}

} // namespace vrcr::chaperone
