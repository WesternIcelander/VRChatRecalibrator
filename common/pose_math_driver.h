#pragma once

// DriverPose_t <-> Pose adapters (driver side). Includes openvr_driver.h, so
// don't include this in a translation unit that also includes openvr.h.

#include <openvr_driver.h>

#include "pose_math.h"

namespace vrcr {

inline Quat ToQuat(const vr::HmdQuaternion_t& q) { return Normalize(Quat{q.w, q.x, q.y, q.z}); }
inline vr::HmdQuaternion_t ToHmdQuaternion(const Quat& q) { return {q.w, q.x, q.y, q.z}; }
inline Vec3 ToVec3(const double v[3]) { return {v[0], v[1], v[2]}; }
inline void FromVec3(const Vec3& v, double out[3])
{
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
}

// World (raw tracking space) pose of a submitted DriverPose_t:
// world = worldFromDriver * (vecPosition, qRotation) * driverFromHead.
// Zero / invalid quaternions are treated as identity.
inline Pose WorldPoseFromDriverPose(const vr::DriverPose_t& dp)
{
    const Pose worldFromDriver{ToVec3(dp.vecWorldFromDriverTranslation), ToQuat(dp.qWorldFromDriverRotation)};
    const Pose driverFromBody{ToVec3(dp.vecPosition), ToQuat(dp.qRotation)};
    const Pose bodyFromHead{ToVec3(dp.vecDriverFromHeadTranslation), ToQuat(dp.qDriverFromHeadRotation)};
    return Compose(Compose(worldFromDriver, driverFromBody), bodyFromHead);
}

// A DriverPose_t that places the device at the given world pose: identity
// worldFromDriver/driverFromHead, zero velocities and accelerations,
// poseIsValid, deviceIsConnected, TrackingResult_Running_OK.
inline vr::DriverPose_t MakeWorldDriverPose(const Pose& world)
{
    vr::DriverPose_t dp{};
    dp.poseTimeOffset = 0;
    dp.qWorldFromDriverRotation = {1, 0, 0, 0};
    dp.qDriverFromHeadRotation = {1, 0, 0, 0};
    FromVec3(world.position, dp.vecPosition);
    dp.qRotation = ToHmdQuaternion(Normalize(world.rotation));
    dp.result = vr::TrackingResult_Running_OK;
    dp.poseIsValid = true;
    dp.willDriftInYaw = false;
    dp.shouldApplyHeadModel = false;
    dp.deviceIsConnected = true;
    return dp;
}

} // namespace vrcr
