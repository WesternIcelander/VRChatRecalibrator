#include "recorder.h"

#include <algorithm>
#include <cmath>

namespace vrcr {

namespace {
constexpr int kHmdClass = 1; // vr::TrackedDeviceClass_HMD
}

void Recorder::Begin()
{
    devices_.clear();
    collecting_ = true;
}

void Recorder::Abort()
{
    devices_.clear();
    collecting_ = false;
}

Recorder::DeviceSamples* Recorder::Register(const RecorderDeviceMeta& meta)
{
    if (!collecting_ || meta.serial.empty()) {
        return nullptr;
    }
    auto [it, inserted] = devices_.try_emplace(meta.serial);
    if (inserted) {
        it->second.meta = meta;
        it->second.order = static_cast<int>(devices_.size());
        it->second.samples.reserve(256);
    }
    return &it->second;
}

void Recorder::AddDevice(const RecorderDeviceMeta& meta)
{
    Register(meta);
}

void Recorder::AddSample(const RecorderDeviceMeta& meta, const Pose& world)
{
    if (DeviceSamples* d = Register(meta)) {
        d->samples.push_back(world);
    }
}

int Recorder::SampleCount(const std::string& serial) const
{
    const auto it = devices_.find(serial);
    return it == devices_.end() ? 0 : static_cast<int>(it->second.samples.size());
}

bool Recorder::Finish(const Pose& rawToStanding, int minSamples, Result& out, std::string* error)
{
    collecting_ = false;
    out = Result{};
    minSamples = std::max(1, minSamples);

    // Headset: the HMD-class device with the most samples.
    const DeviceSamples* hmd = nullptr;
    for (const auto& [serial, d] : devices_) {
        if (d.meta.device_class == kHmdClass && (!hmd || d.samples.size() > hmd->samples.size())) {
            hmd = &d;
        }
    }
    if (!hmd) {
        if (error) *error = "no headset pose during the recording window";
        devices_.clear();
        return false;
    }
    out.hmd_samples = static_cast<int>(hmd->samples.size());
    if (out.hmd_samples < minSamples) {
        if (error) {
            *error = "too few headset poses (" + std::to_string(out.hmd_samples) + ", need " +
                     std::to_string(minSamples) + ")";
        }
        devices_.clear();
        return false;
    }

    const Pose hmdWorld = AveragePoses(hmd->samples);
    const Vec3 up = UpOf(hmdWorld.rotation);
    const Vec3 fwd = ForwardOf(hmdWorld.rotation);
    out.hmd_looks_lying = std::hypot(up.x, up.z) > std::hypot(fwd.x, fwd.z);

    const double heading = HeadingFromForward(hmdWorld.rotation);
    const Pose frame = FloorFrame(hmdWorld.position, heading, rawToStanding);

    Snapshot& s = out.snapshot;
    s.version = kSnapshotVersion;
    s.recorded_at = CurrentTimeIso8601Utc();
    s.headset_height = HeightAboveFloor(rawToStanding, hmdWorld.position);
    s.heading_source = HeadingSource::Forward;

    std::vector<const DeviceSamples*> ordered;
    for (const auto& [serial, d] : devices_) {
        ordered.push_back(&d);
    }
    std::sort(ordered.begin(), ordered.end(), [](const DeviceSamples* a, const DeviceSamples* b) {
        // Headset first, then first-seen order.
        if ((a->meta.device_class == kHmdClass) != (b->meta.device_class == kHmdClass))
            return a->meta.device_class == kHmdClass;
        return a->order < b->order;
    });
    for (const DeviceSamples* d : ordered) {
        const int n = static_cast<int>(d->samples.size());
        if (n < minSamples) {
            out.skipped.push_back(d->meta.serial + " (" + std::to_string(n) + " samples)");
            continue;
        }
        SnapshotDevice sd;
        sd.serial = d->meta.serial;
        sd.device_class = d->meta.device_class;
        sd.role = d->meta.role;
        sd.model = d->meta.model;
        sd.pose = ToFrame(frame, AveragePoses(d->samples));
        s.devices.push_back(std::move(sd));
    }
    devices_.clear();
    return true;
}

} // namespace vrcr
