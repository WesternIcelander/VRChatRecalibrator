#pragma once

// Play-space offset detection (step 9.6).
//
// Tools like OpenVR Advanced Settings' "space drag" move the standing zero at
// runtime with a working-set preview (IVRChaperoneSetup working copy +
// ShowWorkingSetPreview): GetRawZeroPoseToStandingAbsoluteTrackingPose
// changes, but the saved chaperone (IVRChaperoneSetup::ExportLiveToBuffer,
// i.e. chaperone_info.vrchap) does not. Its universe's "standing"
// {"translation":[x,y,z],"yaw":deg} is the raw -> standing translation
// (measured in test mode: committing a standing zero 0.2 m up in raw space
// exported translation y = -0.2 and raw_to_standing m[1][3] = -0.2), so the
// vertical offset of the play space is raw_to_standing m[1][3] minus the
// saved translation y (yaw is about Y and doesn't change it).

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace vrcr::chaperone {

// Above this the play space counts as offset (metres).
inline constexpr double kOffsetWarnMetres = 0.02;

// Vertical offset (metres) of the live standing space against the saved
// chaperone `exportJson` (ExportLiveToBuffer) for universe `universeId`
// (Prop_CurrentUniverseId_Uint64): positive = standing heights are higher than
// with the saved chaperone (the floor was dragged down). If no universe has
// that id but the file has exactly one, that one is used. nullopt if the JSON
// can't be parsed or has no usable standing translation.
std::optional<double> PlaySpaceVerticalOffset(std::string_view exportJson, uint64_t universeId,
                                              const std::array<double, 12>& rawToStanding);

} // namespace vrcr::chaperone
