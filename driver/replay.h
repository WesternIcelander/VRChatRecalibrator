// Pose replay while ACTIVE (step 7.1): poses of snapshot devices are replaced
// by the recorded T-pose, anchored under the real headset.
//
// Replayed world pose of a snapshot device:
//   A = FloorFrame(real headset X/Z, heading, rawToStanding)   (floor Y there)
//   world = A * (device pose in snapshot frame S)
// The headset's own pose in S is (0, height, 0) facing -Z, so the replayed
// headset keeps the real X/Z at the recorded height. The heading is latched
// at activation (config heading_mode auto: HeadingAuto of the real headset
// rotation; fixed: fixed_heading_deg in standing space); the anchor X/Z
// follows the real headset. If the headset loses tracking (pose invalid or
// disconnected), the last anchor seen while it was tracked is held.
//
// Threading: Publish/Unpublish/UpdateHeldAnchor run on the RunFrame thread.
// Substitute runs in the TrackedDevicePoseUpdated detour on any driver's
// thread: it reads an immutable table through an atomic pointer, the latest
// headset pose from pose_state (seqlock) and the held anchor (seqlock); it
// never allocates, locks or throws. Published tables are only freed by
// ReleaseRetired() after the hooks are removed (activations are rare, a table
// is ~4 KB), so a detour can never read a freed table.
#pragma once

#include <openvr_driver.h>

#include <cstdint>
#include <vector>

#include "config.h"
#include "pose_math.h"

namespace vrcr::replay {

// --- Pure helpers -----------------------------------------------------------

struct Heading {
    double yaw = 0; // raw tracking space, radians
    HeadingSource source = HeadingSource::Forward;
};

// Heading for the anchor frame A, latched at activation.
Heading ActivationHeading(const Config& config, const Quat& hmdWorldRotation, const Pose& rawToStanding);

// A * framePose with A = FloorFrame(hmdWorldPosition, heading, rawToStanding).
Pose ReplayedWorldPose(const Vec3& hmdWorldPosition, double heading, const Pose& rawToStanding,
                       const Pose& framePose);

// --- Published replay table --------------------------------------------------

struct DeviceEntry {
    uint32_t index = vr::k_unTrackedDeviceIndexInvalid;
    Pose frame_pose; // pose in snapshot frame S
};

struct Plan {
    uint32_t hmd_index = vr::k_unTrackedDeviceIndexInvalid; // real headset (anchor)
    double heading = 0;
    Pose raw_to_standing;
    Vec3 initial_anchor; // headset world position at activation (held until a tracked pose is seen)
    std::vector<DeviceEntry> devices;
};

// Makes `plan` the active replay table (RunFrame thread). The held anchor is
// set to plan.initial_anchor unless `keepHeldAnchor` (re-publishing during
// ACTIVE after a device appeared).
void Publish(const Plan& plan, bool keepHeldAnchor = false);
// Stops replay: the detour passes every pose through again (RunFrame thread).
// A detour that already loaded the table may still finish one substitution.
void Unpublish();
bool IsActive() noexcept;
// Device indexes of the active table (empty when inactive).
std::vector<uint32_t> ReplayedIndices();

// RunFrame thread: if the headset's latest real pose is tracked, it becomes
// the held anchor.
void UpdateHeldAnchor() noexcept;

// Detour: if `index` is replayed and the real pose reports the device as
// connected, writes the replayed pose (MakeWorldDriverPose) to `out` and
// returns true. `real` is the pose being submitted (for the headset it is the
// anchor source itself; other devices use pose_state's latest headset pose).
bool Substitute(uint32_t index, const vr::DriverPose_t& real, vr::DriverPose_t& out) noexcept;

// Replayed pose of `index` from the latest real poses (re-submission, 7.2).
// False if inactive, not replayed, or the device's latest real pose is missing
// or disconnected.
bool CurrentReplayedPose(uint32_t index, vr::DriverPose_t& out) noexcept;

// Frees every table published so far. Only when no detour can run any more
// (after hooks::Uninstall) or in tests.
void ReleaseRetired();

} // namespace vrcr::replay
