// Recording of the T-pose snapshot (pure logic, unit-tested).
//
// The state machine drives the timing (countdown, averaging window; see
// state_machine.h). During the window the controller feeds every new world
// pose of every connected, validly tracked device (one sample per new pose
// update seen on the RunFrame thread). At the end Finish() averages each
// device's samples, builds the snapshot frame S from the averaged headset
// pose (heading from its forward vector: recording happens standing) and
// expresses every device in S:
//   S = FloorFrame(hmd.position, HeadingFromForward(hmd.rotation), rawToStanding)
//   device pose in S = Inverse(S) * averaged world pose
//   headset_height = height of the averaged headset position above the floor
// Devices with fewer than minSamples samples are skipped (reported in
// Result::skipped); without a headset with enough samples recording fails.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "pose_math.h"
#include "snapshot.h"

namespace vrcr {

struct RecorderDeviceMeta {
    std::string serial;
    int device_class = 0; // vr::ETrackedDeviceClass
    std::string role;     // "hmd", "left_hand", "right_hand" or ""
    std::string model;
};

class Recorder {
public:
    static constexpr int kDefaultMinSamples = 3;

    struct Result {
        Snapshot snapshot;
        std::vector<std::string> skipped; // "serial (n samples)"
        int hmd_samples = 0;
        bool hmd_looks_lying = false; // up vector more horizontal than forward: not standing?
    };

    // Starts a new collection (drops earlier samples).
    void Begin();
    // Stops collecting and drops the samples.
    void Abort();
    bool Collecting() const { return collecting_; }

    // Registers a device expected to deliver samples (connected and tracked at
    // the start of the window), so it is reported as skipped if it then sends
    // too few poses. Ignored unless collecting or if the serial is empty.
    void AddDevice(const RecorderDeviceMeta& meta);
    // One world (raw tracking space) pose sample of a device, keyed by serial.
    // The meta data of the first sample is kept. Ignored unless collecting or
    // if the serial is empty.
    void AddSample(const RecorderDeviceMeta& meta, const Pose& world);
    int SampleCount(const std::string& serial) const;
    int DeviceCount() const { return static_cast<int>(devices_.size()); }

    // Averages and builds the snapshot (recorded_at = now, heading_source =
    // forward). Stops collecting either way. False + *error if there is no
    // headset (device_class 1) with at least minSamples samples.
    bool Finish(const Pose& rawToStanding, int minSamples, Result& out, std::string* error = nullptr);

private:
    struct DeviceSamples {
        RecorderDeviceMeta meta;
        std::vector<Pose> samples;
        int order = 0; // first-seen order, for a stable device order in the snapshot
    };

    DeviceSamples* Register(const RecorderDeviceMeta& meta);

    bool collecting_ = false;
    std::map<std::string, DeviceSamples> devices_;
};

} // namespace vrcr
