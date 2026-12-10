// Latest real pose per tracked device index.
//
// Written by the TrackedDevicePoseUpdated detour (any driver's thread), read
// by RunFrame / recorder / IPC. One slot per device index with a sequence
// lock: writers never block on readers and never allocate; readers retry if a
// write was in progress.
//
// The detour also flags an index when its first pose arrives or when it
// reconnects (deviceIsConnected false -> true), so device_map can read the
// index's properties later on the RunFrame thread (property reads don't
// belong on another driver's thread).
#pragma once

#include <openvr_driver.h>

#include <cstdint>

namespace vrcr::pose_state {

constexpr uint32_t kMaxDevices = vr::k_unMaxTrackedDeviceCount;

struct Sample {
    vr::DriverPose_t pose{};   // exactly as submitted (raw driver pose)
    int64_t timeNs = 0;        // SteadyNowNs() when stored
    uint64_t updates = 0;      // poses stored for this index so far (incl. this one)
};

// Monotonic clock in nanoseconds (QueryPerformanceCounter).
int64_t SteadyNowNs() noexcept;

// Clears every slot. Call from Init (no detour may run concurrently).
void Reset() noexcept;

// Detour side: stores a copy of the pose for `index` (ignored if out of range).
// Copies min(poseStructSize, sizeof(DriverPose_t)) bytes, zero-fills the rest.
// `host` is the host object the pose was submitted on (the submitting
// driver's), remembered for re-submission (HostOf). Lock-free, no allocation,
// never throws. If two threads write the same index at the same moment, one
// sample may be dropped.
void Store(uint32_t index, const vr::DriverPose_t& pose, uint32_t poseStructSize,
           vr::IVRServerDriverHost* host = nullptr) noexcept;

// Host object of the latest Store with a non-null host for `index`, or null.
vr::IVRServerDriverHost* HostOf(uint32_t index) noexcept;

// Latest pose of `index`. False if none was stored yet (or index out of range).
bool Latest(uint32_t index, Sample& out) noexcept;

// Number of poses stored for `index` (0 if none / out of range).
uint64_t UpdateCount(uint32_t index) noexcept;

// deviceIsConnected / poseIsValid of the latest pose (false if none).
bool IsConnected(uint32_t index) noexcept;
bool IsValid(uint32_t index) noexcept;

// Bit i set = a pose was stored for index i since Reset.
uint64_t SeenMask() noexcept;

// Refresh flag: set by Store on an index's first pose and on reconnect, or by
// RequestRefresh. TakeRefreshFlag returns it and clears it.
void RequestRefresh(uint32_t index) noexcept;
bool TakeRefreshFlag(uint32_t index) noexcept;

} // namespace vrcr::pose_state
