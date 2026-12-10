// Replay: activation heading, A * snapshot pose, the published table used by
// the pose detour (substitution, held anchor when the headset loses tracking).
#include <doctest/doctest.h>

#include <cmath>

#include "pose_math_driver.h"
#include "pose_state.h"
#include "replay.h"

using namespace vrcr;

namespace {

bool Near(double a, double b, double eps = 1e-9) { return std::fabs(a - b) <= eps; }
bool Near(const Vec3& a, const Vec3& b, double eps = 1e-9)
{
    return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps);
}
bool Near(const Quat& a, const Quat& b, double eps = 1e-9) { return std::fabs(std::fabs(Dot(a, b)) - 1) <= eps; }
bool NearAngle(double a, double b, double eps = 1e-9) { return std::fabs(WrapAngle(a - b)) <= eps; }

const double kA = std::sqrt(0.5);

// A driver pose that lands at `world` through a non-trivial worldFromDriver.
vr::DriverPose_t DriverPoseAt(const Pose& world, bool valid = true, bool connected = true)
{
    const Pose worldFromDriver{{0.3, -0.1, 0.25}, Normalize(Quat{0.96, 0, 0.28, 0})};
    const Pose local = Compose(Inverse(worldFromDriver), world);
    vr::DriverPose_t p{};
    p.qWorldFromDriverRotation = ToHmdQuaternion(worldFromDriver.rotation);
    FromVec3(worldFromDriver.position, p.vecWorldFromDriverTranslation);
    p.qDriverFromHeadRotation = {1, 0, 0, 0};
    FromVec3(local.position, p.vecPosition);
    p.qRotation = ToHmdQuaternion(local.rotation);
    p.vecVelocity[1] = 2.0;
    p.poseIsValid = valid;
    p.deviceIsConnected = connected;
    p.result = valid ? vr::TrackingResult_Running_OK : vr::TrackingResult_Running_OutOfRange;
    return p;
}

void Store(uint32_t index, const vr::DriverPose_t& p) { pose_state::Store(index, p, sizeof p); }

// Floor 5 cm below raw y = 0 (standing = raw + 5 cm).
const Pose kRawToStanding{{0, 0.05, 0}, {}};

replay::Plan TestPlan()
{
    replay::Plan plan;
    plan.hmd_index = 0;
    plan.heading = kPi; // facing +Z
    plan.raw_to_standing = kRawToStanding;
    plan.initial_anchor = {1, 0.7, 2};
    plan.devices.push_back({0, {{0, 1.75, 0}, {}}});      // headset at its recorded height
    plan.devices.push_back({3, {{0, 1.05, -0.08}, {}}});  // hip
    plan.devices.push_back({4, {{-0.8, 1.5, -0.05}, {kA, 0, 0, kA}}}); // left hand
    return plan;
}

void CheckWorldDriverPose(const vr::DriverPose_t& p)
{
    CHECK(p.poseIsValid);
    CHECK(p.deviceIsConnected);
    CHECK(p.result == vr::TrackingResult_Running_OK);
    CHECK(p.qWorldFromDriverRotation.w == 1.0);
    CHECK(p.qDriverFromHeadRotation.w == 1.0);
    CHECK(p.vecWorldFromDriverTranslation[0] == 0.0);
    CHECK(p.vecVelocity[0] == 0.0);
    CHECK(p.vecVelocity[1] == 0.0);
    CHECK(p.vecAngularVelocity[2] == 0.0);
    CHECK(p.poseTimeOffset == 0.0);
}

} // namespace

TEST_CASE("replay: activation heading from the config")
{
    Config c;
    // auto, standing upright turned 30 deg left: forward rule.
    replay::Heading h = replay::ActivationHeading(c, Yaw(DegToRad(30)), {});
    CHECK(NearAngle(h.yaw, DegToRad(30)));
    CHECK(h.source == HeadingSource::Forward);
    // auto, lying on the back with the top of the head toward +Z: up rule, +Z.
    h = replay::ActivationHeading(c, Quat{kA, kA, 0, 0}, {});
    CHECK(NearAngle(h.yaw, kPi));
    CHECK(h.source == HeadingSource::Up);
    // auto, lying on the right side (testrig lying_side: forward +X, up +Z).
    // Exactly horizontal forward and up are a tie, which goes to forward
    // (+X); with the face turned 15 deg toward the mattress up wins (+Z).
    h = replay::ActivationHeading(c, Quat{0.5, 0.5, -0.5, -0.5} * QuatFromAxisAngle({0, 1, 0}, DegToRad(15)), {});
    CHECK(NearAngle(h.yaw, kPi));
    CHECK(h.source == HeadingSource::Up);
    // fixed: the configured standing-space angle, converted to raw space.
    c.heading_mode = HeadingMode::Fixed;
    c.fixed_heading_deg = 90;
    h = replay::ActivationHeading(c, Quat{kA, kA, 0, 0}, {});
    CHECK(NearAngle(h.yaw, kPi / 2));
    CHECK(h.source == HeadingSource::Fixed);
    const Pose rotated{{0.4, 0, 0}, Yaw(DegToRad(30))};
    h = replay::ActivationHeading(c, {}, rotated);
    CHECK(NearAngle(h.yaw, StandingYawToRaw(kPi / 2, rotated)));
}

TEST_CASE("replay: world pose is A * snapshot pose under the headset X/Z")
{
    const Pose p = replay::ReplayedWorldPose({1, 0.7, 2}, kPi, kRawToStanding, {{0, 1.05, -0.08}, {}});
    CHECK(Near(p.position, {1, 1.0, 2.08}));
    CHECK(Near(p.rotation, Yaw(kPi)));
}

TEST_CASE("replay: published table substitutes snapshot devices only")
{
    pose_state::Reset();
    replay::ReleaseRetired();
    vr::DriverPose_t out{};
    CHECK_FALSE(replay::IsActive());
    CHECK_FALSE(replay::Substitute(3, DriverPoseAt({}), out));

    // Real headset lying on its back at (1, 0.7, 2).
    const vr::DriverPose_t hmdReal = DriverPoseAt({{1, 0.7, 2}, {kA, kA, 0, 0}});
    Store(0, hmdReal);
    replay::Publish(TestPlan());
    CHECK(replay::IsActive());
    CHECK(replay::ReplayedIndices() == std::vector<uint32_t>{0, 3, 4});

    // Hip: anchored under the headset, facing +Z, floor at raw y = -0.05.
    REQUIRE(replay::Substitute(3, DriverPoseAt({{5, 0.2, 5}, {}}), out));
    CheckWorldDriverPose(out);
    CHECK(Near(ToVec3(out.vecPosition), {1, 1.0, 2.08}));
    CHECK(Near(ToQuat(out.qRotation), Yaw(kPi)));
    CHECK(Near(WorldPoseFromDriverPose(out).position, {1, 1.0, 2.08}));

    // Left hand: position and rotation turned by the heading.
    REQUIRE(replay::Substitute(4, DriverPoseAt({}), out));
    CHECK(Near(ToVec3(out.vecPosition), {1.8, 1.45, 2.05}));
    CHECK(Near(ToQuat(out.qRotation), Yaw(kPi) * Quat{kA, 0, 0, kA}));

    // The headset itself: real X/Z, recorded height, heading rotation.
    REQUIRE(replay::Substitute(0, hmdReal, out));
    CHECK(Near(ToVec3(out.vecPosition), {1, 1.70, 2}));
    CHECK(Near(ToQuat(out.qRotation), Yaw(kPi)));

    // Not in the snapshot, out of range, or disconnected: pass through.
    CHECK_FALSE(replay::Substitute(5, DriverPoseAt({}), out));
    CHECK_FALSE(replay::Substitute(200, DriverPoseAt({}), out));
    CHECK_FALSE(replay::Substitute(3, DriverPoseAt({}, false, false), out));
    // Lost tracking but connected: still replayed.
    CHECK(replay::Substitute(3, DriverPoseAt({}, false, true), out));

    // The anchor follows the real headset.
    Store(0, DriverPoseAt({{-2, 0.6, 0.5}, {kA, kA, 0, 0}}));
    REQUIRE(replay::Substitute(3, DriverPoseAt({}), out));
    CHECK(Near(ToVec3(out.vecPosition), {-2, 1.0, 0.58}));
    // ... also for re-submission from the latest real poses.
    Store(3, DriverPoseAt({{9, 9, 9}, {}}));
    REQUIRE(replay::CurrentReplayedPose(3, out));
    CHECK(Near(ToVec3(out.vecPosition), {-2, 1.0, 0.58}));
    CHECK_FALSE(replay::CurrentReplayedPose(4, out)); // no real pose of index 4 yet
    CHECK_FALSE(replay::CurrentReplayedPose(5, out));

    replay::Unpublish();
    CHECK_FALSE(replay::IsActive());
    CHECK(replay::ReplayedIndices().empty());
    CHECK_FALSE(replay::Substitute(3, DriverPoseAt({}), out));
    CHECK_FALSE(replay::CurrentReplayedPose(3, out));
    replay::ReleaseRetired();
}

TEST_CASE("replay: the last tracked anchor is held while the headset loses tracking")
{
    pose_state::Reset();
    replay::ReleaseRetired();
    vr::DriverPose_t out{};

    // Headset not tracked at activation: the activation position is held.
    Store(0, DriverPoseAt({{7, 0.7, 7}, {}}, false));
    replay::Publish(TestPlan()); // initial_anchor (1, 0.7, 2)
    replay::UpdateHeldAnchor();  // headset invalid: anchor unchanged
    REQUIRE(replay::Substitute(3, DriverPoseAt({}), out));
    CHECK(Near(ToVec3(out.vecPosition), {1, 1.0, 2.08}));

    // Tracked again at (3, 0.7, -1): followed, and held by RunFrame.
    Store(0, DriverPoseAt({{3, 0.7, -1}, {}}));
    replay::UpdateHeldAnchor();
    REQUIRE(replay::Substitute(3, DriverPoseAt({}), out));
    CHECK(Near(ToVec3(out.vecPosition), {3, 1.0, -0.92}));

    // Lost again with garbage position: the held anchor is used for every
    // device, including the headset itself.
    const vr::DriverPose_t lost = DriverPoseAt({{50, -3, 50}, {}}, false);
    Store(0, lost);
    REQUIRE(replay::Substitute(3, DriverPoseAt({}), out));
    CHECK(Near(ToVec3(out.vecPosition), {3, 1.0, -0.92}));
    REQUIRE(replay::Substitute(0, lost, out));
    CHECK(Near(ToVec3(out.vecPosition), {3, 1.70, -1}));
    replay::UpdateHeldAnchor(); // still lost: anchor kept
    REQUIRE(replay::Substitute(3, DriverPoseAt({}), out));
    CHECK(Near(ToVec3(out.vecPosition), {3, 1.0, -0.92}));

    // Re-publishing during ACTIVE (new device mapping) keeps the held anchor.
    replay::Plan plan = TestPlan();
    plan.devices.push_back({6, {{0.45, 1.5, 0}, {}}});
    replay::Publish(plan, true);
    REQUIRE(replay::Substitute(6, DriverPoseAt({}), out));
    CHECK(Near(ToVec3(out.vecPosition), {3 - 0.45, 1.45, -1}));
    replay::Unpublish();
    replay::ReleaseRetired();
}
