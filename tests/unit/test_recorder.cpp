// Recorder: sample accumulation, averaging and snapshot building.
#include <doctest/doctest.h>

#include <cmath>
#include <string>
#include <vector>

#include "recorder.h"
#include "temp_dir.h"

using namespace vrcr;

namespace {

bool Near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }
bool Near(const Vec3& a, const Vec3& b, double eps)
{
    return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps);
}
bool Near(const Quat& a, const Quat& b, double eps) { return std::fabs(std::fabs(Dot(a, b)) - 1) <= eps; }

constexpr int kHmd = 1, kController = 2, kTracker = 3;

struct Dev {
    RecorderDeviceMeta meta;
    Pose local; // in the standing person's frame (floor under the headset, facing -Z)
};

std::vector<Dev> TPose()
{
    const double a = std::sqrt(0.5);
    return {
        {{"hmd-1", kHmd, "hmd", "HMD"}, {{0, 1.70, 0}, {}}},
        {{"left-1", kController, "left_hand", "Ctl"}, {{-0.80, 1.45, -0.05}, {a, 0, 0, a}}},
        {{"right-1", kController, "right_hand", "Ctl"}, {{0.80, 1.45, -0.05}, {a, 0, 0, -a}}},
        {{"hip-1", kTracker, "", "Trk"}, {{0, 1.00, -0.08}, {}}},
        {{"elbow-1", kTracker, "", "Trk"}, {{-0.45, 1.45, 0}, Normalize(Quat{0.9, 0.1, 0.3, 0})}},
    };
}

// Raw space differs from standing space: yaw 30 deg, translated.
Pose RawToStandingTransform() { return {{0.2, 0.05, -0.1}, Yaw(DegToRad(30))}; }

} // namespace

TEST_CASE("recorder: averages jittery samples and builds the snapshot in frame S")
{
    const Pose rawToStanding = RawToStandingTransform();
    // The person stands at standing (1.0, floor, 2.0) facing 40 deg left.
    const Pose personStanding{{1.0, 0, 2.0}, Yaw(DegToRad(40))};

    Recorder rec;
    rec.AddSample(TPose()[0].meta, {}); // not collecting: ignored
    CHECK(rec.DeviceCount() == 0);
    rec.Begin();
    for (int k = 0; k < 20; ++k) {
        const double j = 0.001 * ((k % 5) - 2); // +-2 mm, mean 0
        for (const Dev& d : TPose()) {
            Pose world = StandingToRaw(rawToStanding, Compose(personStanding, d.local));
            world.position = world.position + Vec3{j, -j, j};
            const Quat wobble = QuatFromAxisAngle({0, 1, 0}, 0.002 * ((k % 5) - 2));
            world.rotation = world.rotation * wobble;
            if (k % 3 == 0) {
                world.rotation = Quat{-world.rotation.w, -world.rotation.x, -world.rotation.y, -world.rotation.z};
            }
            rec.AddSample(d.meta, world);
        }
    }
    // Too few samples (or none at all after being registered): skipped.
    rec.AddSample({"knee-1", kTracker, "", "Trk"}, {{0, 0.5, 0}, {}});
    rec.AddDevice({"foot-1", kTracker, "", "Trk"});
    CHECK(rec.SampleCount("hmd-1") == 20);
    CHECK(rec.SampleCount("knee-1") == 1);
    CHECK(rec.SampleCount("foot-1") == 0);
    CHECK(rec.DeviceCount() == 7);

    Recorder::Result r;
    std::string err;
    REQUIRE_MESSAGE(rec.Finish(rawToStanding, 3, r, &err), err);
    CHECK_FALSE(rec.Collecting());
    CHECK(rec.DeviceCount() == 0);
    CHECK(r.hmd_samples == 20);
    CHECK_FALSE(r.hmd_looks_lying);
    REQUIRE(r.skipped.size() == 2);
    CHECK(r.skipped[0] == "knee-1 (1 samples)");
    CHECK(r.skipped[1] == "foot-1 (0 samples)");

    const Snapshot& s = r.snapshot;
    CHECK(s.version == kSnapshotVersion);
    CHECK(s.heading_source == HeadingSource::Forward);
    CHECK(s.recorded_at.size() == 20);
    CHECK(Near(s.headset_height, 1.70, 1e-6));
    REQUIRE(s.devices.size() == 5);
    CHECK(s.devices[0].serial == "hmd-1"); // headset first, then first-seen order
    CHECK(s.devices[1].serial == "left-1");
    CHECK(s.devices[4].serial == "elbow-1");
    for (const Dev& d : TPose()) {
        const SnapshotDevice* sd = s.Find(d.meta.serial);
        REQUIRE(sd != nullptr);
        CHECK(sd->device_class == d.meta.device_class);
        CHECK(sd->role == d.meta.role);
        CHECK(sd->model == d.meta.model);
        // In S the person is at the origin facing -Z: the local T-pose layout.
        CHECK_MESSAGE(Near(sd->pose.position, d.local.position, 1e-6), d.meta.serial);
        CHECK_MESSAGE(Near(sd->pose.rotation, d.local.rotation, 1e-6), d.meta.serial);
    }

    // The snapshot survives a save/load round trip.
    test::TempDir dir;
    REQUIRE(SaveSnapshot(dir / "snapshot.json", s, &err));
    Snapshot loaded;
    REQUIRE(LoadSnapshot(dir / "snapshot.json", loaded, &err) == LoadStatus::Ok);
    CHECK(loaded.devices.size() == 5);
    CHECK(Near(loaded.headset_height, s.headset_height, 1e-9));
}

TEST_CASE("recorder: recording then replaying at another place gives the T-pose there")
{
    const Pose rawToStanding = RawToStandingTransform();
    Recorder rec;
    rec.Begin();
    for (int k = 0; k < 5; ++k)
        for (const Dev& d : TPose())
            rec.AddSample(d.meta, StandingToRaw(rawToStanding, Compose(Pose{{-0.5, 0, 0.7}, Yaw(1.0)}, d.local)));
    Recorder::Result r;
    REQUIRE(rec.Finish(rawToStanding, 3, r));
    // Anchor elsewhere (raw space), heading 0: devices = A * local.
    const Pose anchor = FloorFrame({2.0, 0.3, -1.0}, 0.0, rawToStanding);
    for (const Dev& d : TPose()) {
        const Pose replayed = FromFrame(anchor, r.snapshot.Find(d.meta.serial)->pose);
        CHECK(Near(replayed.position, TransformPoint(anchor, d.local.position), 1e-9));
        CHECK(Near(HeightAboveFloor(rawToStanding, replayed.position), d.local.position.y, 1e-9));
    }
}

TEST_CASE("recorder: fails without a headset or with too few headset samples")
{
    Recorder rec;
    std::string err;
    Recorder::Result r;

    rec.Begin();
    for (int k = 0; k < 10; ++k) rec.AddSample({"hip-1", kTracker, "", ""}, {{0, 1, 0}, {}});
    CHECK_FALSE(rec.Finish({}, 3, r, &err));
    CHECK(err.find("no headset") != std::string::npos);
    CHECK_FALSE(rec.Collecting());

    rec.Begin();
    rec.AddSample({"hmd-1", kHmd, "hmd", ""}, {{0, 1.7, 0}, {}});
    rec.AddSample({"hmd-1", kHmd, "hmd", ""}, {{0, 1.7, 0}, {}});
    CHECK_FALSE(rec.Finish({}, 3, r, &err));
    CHECK(err.find("too few headset poses (2, need 3)") != std::string::npos);

    // Empty serials are ignored; Abort drops everything.
    rec.Begin();
    rec.AddSample({"", kHmd, "", ""}, {});
    CHECK(rec.DeviceCount() == 0);
    rec.AddSample({"hmd-1", kHmd, "hmd", ""}, {});
    rec.Abort();
    CHECK(rec.DeviceCount() == 0);
    CHECK_FALSE(rec.Collecting());
}

TEST_CASE("recorder: flags a tilted (lying) headset")
{
    Recorder rec;
    rec.Begin();
    const Quat lyingBack = QuatFromAxisAngle({1, 0, 0}, DegToRad(90));
    for (int k = 0; k < 3; ++k) rec.AddSample({"hmd-1", kHmd, "hmd", ""}, {{0, 0.7, 0}, lyingBack});
    Recorder::Result r;
    REQUIRE(rec.Finish({}, 3, r));
    CHECK(r.hmd_looks_lying);
    CHECK(Near(r.snapshot.headset_height, 0.7, 1e-9));
}
