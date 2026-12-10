#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <vector>

#include "pose_math.h"
#include "pose_math_driver.h"

using namespace vrcr;

namespace {

constexpr double kEps = 1e-9;

bool Near(double a, double b, double eps = kEps) { return std::fabs(a - b) <= eps; }

bool Near(const Vec3& a, const Vec3& b, double eps = kEps)
{
    return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps);
}

// Same rotation (q and -q are equal).
bool Near(const Quat& a, const Quat& b, double eps = kEps)
{
    return std::fabs(std::fabs(Dot(a, b)) - 1) <= eps;
}

bool Near(const Pose& a, const Pose& b, double eps = kEps)
{
    return Near(a.position, b.position, eps) && Near(a.rotation, b.rotation, eps);
}

bool NearAngle(double a, double b, double eps = kEps) { return std::fabs(WrapAngle(a - b)) <= eps; }

const Vec3 kX{1, 0, 0};
const Vec3 kY{0, 1, 0};
const Vec3 kZ{0, 0, 1};

Quat RotX(double deg) { return QuatFromAxisAngle(kX, DegToRad(deg)); }
Quat RotY(double deg) { return QuatFromAxisAngle(kY, DegToRad(deg)); }
Quat RotZ(double deg) { return QuatFromAxisAngle(kZ, DegToRad(deg)); }

} // namespace

TEST_CASE("angles wrap to (-pi, pi]")
{
    CHECK(Near(WrapAngle(0), 0));
    CHECK(Near(WrapAngle(kPi), kPi));
    CHECK(Near(WrapAngle(-kPi), kPi));
    CHECK(Near(WrapAngle(3 * kPi / 2), -kPi / 2));
    CHECK(Near(WrapAngle(-5 * kPi / 2), -kPi / 2));
    CHECK(Near(RadToDeg(DegToRad(37.5)), 37.5));
}

TEST_CASE("quaternion basics")
{
    SUBCASE("rotation about Y by 90 deg turns -Z into -X")
    {
        CHECK(Near(Rotate(RotY(90), {0, 0, -1}), {-1, 0, 0}));
        CHECK(Near(Rotate(Yaw(DegToRad(90)), {0, 0, -1}), {-1, 0, 0}));
        CHECK(Near(RotY(90), Yaw(DegToRad(90))));
    }
    SUBCASE("composition order: (a*b) applies b first")
    {
        const Quat a = RotX(90), b = RotY(90);
        const Vec3 v{0.3, -0.7, 1.1};
        CHECK(Near(Rotate(a * b, v), Rotate(a, Rotate(b, v))));
    }
    SUBCASE("conjugate is the inverse")
    {
        const Quat q = Normalize(Quat{0.3, -0.5, 0.7, 0.1});
        CHECK(Near(q * Conjugate(q), Quat{}));
        const Vec3 v{1, 2, 3};
        CHECK(Near(Rotate(Conjugate(q), Rotate(q, v)), v));
    }
    SUBCASE("normalize guards against garbage")
    {
        CHECK(Near(Normalize(Quat{0, 0, 0, 0}), Quat{}));
        CHECK(Near(Normalize(Quat{NAN, 0, 0, 0}), Quat{}));
        CHECK(Near(Normalize(Quat{2, 0, 0, 0}), Quat{}));
        CHECK(Near(Normalize(Vec3{}), Vec3{}));
    }
    SUBCASE("axes of identity")
    {
        CHECK(Near(ForwardOf({}), {0, 0, -1}));
        CHECK(Near(UpOf({}), {0, 1, 0}));
        CHECK(Near(RightOf({}), {1, 0, 0}));
    }
    SUBCASE("angle between")
    {
        CHECK(Near(AngleBetween(RotZ(10), RotZ(40)), DegToRad(30)));
        const Quat q = RotX(20);
        CHECK(Near(AngleBetween(q, Quat{-q.w, -q.x, -q.y, -q.z}), 0, 1e-6));
    }
}

TEST_CASE("pose compose / inverse round trips")
{
    const Pose a{{1, 2, 3}, Normalize(RotY(30) * RotX(-20))};
    const Pose b{{-0.5, 0.25, 4}, Normalize(RotZ(70) * RotY(-110))};

    CHECK(Near(Compose(a, Inverse(a)), Pose{}));
    CHECK(Near(Compose(Inverse(a), a), Pose{}));
    CHECK(Near(Inverse(Inverse(b)), b));
    CHECK(Near(Inverse(Compose(a, b)), Compose(Inverse(b), Inverse(a))));

    const Vec3 p{0.1, -0.2, 0.3};
    CHECK(Near(TransformPoint(Compose(a, b), p), TransformPoint(a, TransformPoint(b, p))));
    CHECK(Near(TransformPoint(Inverse(a), TransformPoint(a, p)), p));

    // ToFrame / FromFrame are inverse to each other.
    CHECK(Near(FromFrame(a, ToFrame(a, b)), b));
    CHECK(Near(ToFrame(a, FromFrame(a, b)), b));
}

TEST_CASE("3x4 matrix conversion")
{
    SUBCASE("known matrix: yaw 90 + translation")
    {
        // Rotation about Y by +90: x -> -z, z -> x.
        const std::array<double, 12> m = {
            0, 0, 1, 5,
            0, 1, 0, 6,
            -1, 0, 0, 7,
        };
        const Pose p = PoseFromRowMajor34(m);
        CHECK(Near(p.position, {5, 6, 7}));
        CHECK(Near(p.rotation, RotY(90)));
        CHECK(Near(TransformPoint(p, {1, 0, 0}), {5, 6, 6}));
    }
    SUBCASE("round trips including 180 deg rotations (all Shepperd branches)")
    {
        const Quat rots[] = {
            Quat{}, RotX(180), RotY(180), RotZ(180), RotX(179.9), RotY(-150),
            Normalize(RotZ(170) * RotX(90)), Normalize(RotY(45) * RotX(-30) * RotZ(12)),
            QuatFromAxisAngle({1, 1, 1}, DegToRad(175)),
        };
        for (const Quat& q : rots) {
            const Pose p{{0.5, -1.5, 2.5}, q};
            std::array<double, 12> m{};
            RowMajor34FromPose(p, m);
            CHECK(Near(PoseFromRowMajor34(m), p));
        }
    }
    SUBCASE("template accepts HmdMatrix34_t")
    {
        vr::HmdMatrix34_t m{};
        m.m[0][0] = 1;
        m.m[1][1] = 1;
        m.m[2][2] = 1;
        m.m[0][3] = 1.5f;
        m.m[1][3] = -2.0f;
        m.m[2][3] = 0.25f;
        const Pose p = PoseFromMatrix34(m);
        CHECK(Near(p, Pose{{1.5, -2.0, 0.25}, {}}));
    }
}

TEST_CASE("DriverPose_t to world pose")
{
    vr::DriverPose_t dp{};
    dp.qWorldFromDriverRotation = ToHmdQuaternion(RotY(90));
    dp.vecWorldFromDriverTranslation[0] = 10;
    dp.vecWorldFromDriverTranslation[1] = 0;
    dp.vecWorldFromDriverTranslation[2] = 0;
    dp.vecPosition[0] = 1;
    dp.vecPosition[1] = 2;
    dp.vecPosition[2] = 0;
    dp.qRotation = ToHmdQuaternion(RotX(90));
    dp.qDriverFromHeadRotation = ToHmdQuaternion(RotZ(90));
    dp.vecDriverFromHeadTranslation[0] = 0;
    dp.vecDriverFromHeadTranslation[1] = 0;
    dp.vecDriverFromHeadTranslation[2] = 0.1;

    const Pose world = WorldPoseFromDriverPose(dp);

    // Hand computed: driver position (1, 2, 0) rotated by Y90 -> (0, 2, -1),
    // plus (10, 0, 0) = (10, 2, -1). Head offset (0, 0, 0.1) rotated by
    // Y90*X90: X90 maps +Z to -Y, Y90 leaves -Y -> (0, -0.1, 0).
    CHECK(Near(world.position, {10, 1.9, -1}));
    CHECK(Near(world.rotation, RotY(90) * RotX(90) * RotZ(90)));

    SUBCASE("zero quaternions count as identity")
    {
        vr::DriverPose_t z{};
        z.vecPosition[1] = 1.7;
        const Pose w = WorldPoseFromDriverPose(z);
        CHECK(Near(w, Pose{{0, 1.7, 0}, {}}));
    }

    SUBCASE("MakeWorldDriverPose round trips and is clean")
    {
        const vr::DriverPose_t out = MakeWorldDriverPose(world);
        CHECK(Near(WorldPoseFromDriverPose(out), world));
        CHECK(out.poseIsValid);
        CHECK(out.deviceIsConnected);
        CHECK(out.result == vr::TrackingResult_Running_OK);
        for (int i = 0; i < 3; ++i) {
            CHECK(out.vecVelocity[i] == 0);
            CHECK(out.vecAcceleration[i] == 0);
            CHECK(out.vecAngularVelocity[i] == 0);
            CHECK(out.vecAngularAcceleration[i] == 0);
            CHECK(out.vecWorldFromDriverTranslation[i] == 0);
            CHECK(out.vecDriverFromHeadTranslation[i] == 0);
        }
        CHECK(out.qWorldFromDriverRotation.w == 1);
        CHECK(out.qDriverFromHeadRotation.w == 1);
    }
}

TEST_CASE("quaternion averaging with flipped signs")
{
    const Quat base = Normalize(RotY(40) * RotX(10));
    const Quat a = Normalize(base * RotZ(2));
    const Quat b = Normalize(base * RotZ(-2));
    const Quat c = Normalize(base * RotX(1));
    const Quat d = Normalize(base * RotX(-1));
    const Quat neg{-b.w, -b.x, -b.y, -b.z};
    const Quat negd = Quat{-d.w, -d.x, -d.y, -d.z};

    const std::vector<Quat> plain{a, b, c, d};
    const std::vector<Quat> flipped{a, neg, c, negd};
    CHECK(Near(AverageQuats(plain), base, 1e-9));
    CHECK(Near(AverageQuats(flipped), base, 1e-9));

    // Naive summation of the flipped set would be far off; ours isn't.
    CHECK(AngleBetween(AverageQuats(flipped), base) < 1e-6);

    // First sample negative: still the same rotation.
    const std::vector<Quat> firstFlipped{neg, a, c, d};
    CHECK(Near(AverageQuats(firstFlipped), base, 1e-9));

    CHECK(Near(AverageQuats(std::vector<Quat>{}), Quat{}));

    SUBCASE("pose averaging")
    {
        const std::vector<Pose> poses{
            {{1, 2, 3}, a}, {{1.2, 2, 3}, neg}, {{0.8, 2.2, 3}, c}, {{1, 1.8, 3}, negd}};
        const Pose avg = AveragePoses(poses);
        CHECK(Near(avg.position, {1, 2, 3}));
        CHECK(Near(avg.rotation, base, 1e-9));
        CHECK(Near(AveragePoses(std::vector<Pose>{}), Pose{}));
    }
}

TEST_CASE("heading from the up/forward rule")
{
    SUBCASE("direction to yaw")
    {
        CHECK(NearAngle(YawOfDirection({0, 0, -1}), 0));
        CHECK(NearAngle(YawOfDirection({-1, 0, 0}), DegToRad(90)));
        CHECK(NearAngle(YawOfDirection({1, 0, 0}), DegToRad(-90)));
        CHECK(NearAngle(YawOfDirection({0, 0, 1}), kPi));
        // Yaw(ψ) maps -Z to a direction of heading ψ.
        for (double deg : {-170.0, -45.0, 0.0, 30.0, 135.0}) {
            CHECK(NearAngle(YawOfDirection(Rotate(Yaw(DegToRad(deg)), {0, 0, -1})), DegToRad(deg)));
        }
    }

    for (double beta : {0.0, 30.0, -120.0, 179.0}) {
        CAPTURE(beta);
        const Quat yaw = RotY(beta);
        const double b = DegToRad(beta);

        // Upright, also looking a bit down/up and tilted: forward wins.
        for (const Quat& local : {Quat{}, RotX(-30), RotX(40), RotZ(25)}) {
            const Heading h = HeadingAuto(yaw * local);
            CHECK(h.source == HeadingSource::Forward);
            CHECK(NearAngle(h.yaw, b));
            CHECK(NearAngle(HeadingFromForward(yaw * local), b));
        }

        // Lying on the back: face up, top of the head points +Z rotated by
        // beta (toward the headboard). Heading = direction of the up vector.
        {
            const Quat q = yaw * RotX(90);
            CHECK(Near(ForwardOf(q), {0, 1, 0}));
            const Heading h = HeadingAuto(q);
            CHECK(h.source == HeadingSource::Up);
            CHECK(NearAngle(h.yaw, b + kPi));
            // Nodding the head a bit (chin to chest) doesn't flip it.
            const Heading h2 = HeadingAuto(yaw * RotX(70));
            CHECK(h2.source == HeadingSource::Up);
            CHECK(NearAngle(h2.yaw, b + kPi));
        }

        // Lying on the side: body axis along +Z (rotated), face turned to
        // the left (-X). Exactly horizontal forward and up vectors are a tie;
        // with the head tilted a little either way the larger one wins.
        {
            const Quat side = yaw * RotX(90) * RotY(90);
            CHECK(Near(ForwardOf(side), Rotate(yaw, {-1, 0, 0})));
            CHECK(Near(UpOf(side), Rotate(yaw, {0, 0, 1})));

            // Face tilted toward the mattress: forward gets a vertical part.
            const Heading faceDown = HeadingAuto(side * RotY(15));
            CHECK(faceDown.source == HeadingSource::Up);
            CHECK(NearAngle(faceDown.yaw, b + kPi, 0.3));

            // Head top tilted down toward the mattress: up gets a vertical part.
            const Heading headDown = HeadingAuto(side * RotZ(15));
            CHECK(headDown.source == HeadingSource::Forward);
            CHECK(NearAngle(headDown.yaw, b + kPi / 2, 0.3));
        }
    }

    SUBCASE("names")
    {
        HeadingSource s{};
        CHECK(ParseHeadingSource("up", s));
        CHECK(s == HeadingSource::Up);
        CHECK(ParseHeadingSource(HeadingSourceName(HeadingSource::Fixed), s));
        CHECK(s == HeadingSource::Fixed);
        CHECK_FALSE(ParseHeadingSource("sideways", s));
        CHECK_FALSE(ParseHeadingSource(nullptr, s));
    }
}

TEST_CASE("raw / standing space and floor")
{
    // Standing = raw rotated by 40 deg about Y, shifted; floor is raw y = -0.8.
    const Pose rawToStanding{{0.3, 0.8, -1.2}, RotY(40)};
    const Pose raw{{1, 1.0, 2}, Normalize(RotY(10) * RotX(5))};

    const Pose standing = RawToStanding(rawToStanding, raw);
    CHECK(Near(StandingToRaw(rawToStanding, standing), raw));
    CHECK(Near(standing.position.y, 1.8));

    CHECK(Near(FloorYRaw(rawToStanding, 1, 2), -0.8));
    CHECK(Near(FloorYRaw(rawToStanding, -7, 3), -0.8));
    CHECK(Near(HeightAboveFloor(rawToStanding, raw.position), 1.8));

    // A point on the raw floor is at standing y = 0.
    CHECK(Near(HeightAboveFloor(rawToStanding, {5, FloorYRaw(rawToStanding, 5, -4), -4}), 0));

    // From a 3x4 matrix as sent by an app.
    std::array<double, 12> m{};
    RowMajor34FromPose(rawToStanding, m);
    CHECK(Near(PoseFromRowMajor34(m), rawToStanding));

    SUBCASE("slightly tilted transform still solves for standing y = 0")
    {
        const Pose tilted{{0.1, 0.5, 0.2}, Normalize(RotY(20) * RotX(3))};
        const double y = FloorYRaw(tilted, 0.7, -0.4);
        CHECK(Near(HeightAboveFloor(tilted, {0.7, y, -0.4}), 0));
    }

    SUBCASE("fixed standing heading to raw")
    {
        // A raw direction with raw yaw r has standing yaw r + 40 deg.
        const double raw30 = StandingYawToRaw(DegToRad(70), rawToStanding);
        CHECK(NearAngle(raw30, DegToRad(30)));
        const Vec3 dirRaw = Rotate(Yaw(raw30), {0, 0, -1});
        CHECK(NearAngle(YawOfDirection(Rotate(rawToStanding.rotation, dirRaw)), DegToRad(70)));
    }
}

namespace {


// A standing T-pose in "body" coordinates: feet on the floor at the origin,
// facing -Z. Returns poses of hmd, left, right, hip, left foot, left elbow.
std::vector<Pose> BodyTPose()
{
    return {
        {{0, 1.70, -0.05}, RotX(-5)},                  // hmd, looking slightly down
        {{-0.80, 1.45, 0}, Normalize(RotZ(90) * RotX(-90))}, // left controller
        {{0.80, 1.45, 0}, Normalize(RotZ(-90) * RotX(-90))}, // right controller
        {{0, 1.00, 0.05}, RotY(3)},                    // hip
        {{-0.12, 0.08, 0}, RotY(-10)},                 // left foot
        {{-0.45, 1.45, 0.02}, RotZ(85)},               // left elbow
    };
}

} // namespace

TEST_CASE("record then replay at a different position and heading")
{
    // Raw tracking space: floor at raw y = -0.8, standing yawed by 25 deg.
    const Pose rawToStanding{{0.4, 0.8, 0.9}, RotY(25)};
    const double floorRaw = -0.8;

    // Person stands at raw (1.5, floor, -2) facing raw heading 30 deg.
    const double recYaw = DegToRad(30);
    const Pose bodyAtRecord{{1.5, floorRaw, -2}, Yaw(recYaw)};
    std::vector<Pose> recordedWorld;
    for (const Pose& p : BodyTPose())
        recordedWorld.push_back(Compose(bodyAtRecord, p));

    // --- Record ---
    const Pose& hmd = recordedWorld[0];
    const double psi = HeadingFromForward(hmd.rotation);
    CHECK(NearAngle(psi, recYaw));
    const Pose S = FloorFrame(hmd.position, psi, rawToStanding);
    CHECK(Near(S.position, {hmd.position.x, floorRaw, hmd.position.z}));
    const double headsetHeight = HeightAboveFloor(rawToStanding, hmd.position);
    CHECK(Near(headsetHeight, 1.70));

    std::vector<Pose> snapshot;
    for (const Pose& w : recordedWorld)
        snapshot.push_back(ToFrame(S, w));

    // Snapshot is heading independent: HMD at (0, height, 0) facing -Z with
    // the recorded pitch, others relative to it as in the body pose.
    CHECK(Near(snapshot[0].position, {0, 1.70, 0}));
    CHECK(NearAngle(HeadingFromForward(snapshot[0].rotation), 0));
    CHECK(Near(snapshot[0].rotation, RotX(-5)));
    CHECK(Near(snapshot[1].position, {-0.80, 1.45, 0.05}));
    CHECK(Near(snapshot[2].position, {0.80, 1.45, 0.05}));

    // --- Replay: person lies on the back somewhere else ---
    const Pose rawHmdLying{{-3, floorRaw + 0.6, 4}, Normalize(RotY(-100) * RotX(90))};
    const Heading h = HeadingAuto(rawHmdLying.rotation);
    CHECK(h.source == HeadingSource::Up);
    CHECK(NearAngle(h.yaw, DegToRad(80)));

    const Pose A = FloorFrame(rawHmdLying.position, h.yaw, rawToStanding);
    CHECK(Near(A.position, {-3, floorRaw, 4}));

    // Expected: the body T-pose standing on the floor under the real HMD X/Z,
    // turned to heading 80 deg. The body origin sits 0.05 m in front of the HMD
    // (hmd at body z = -0.05) so shift it accordingly.
    const Pose bodyAtReplay{
        TransformPoint(Pose{{-3, floorRaw, 4}, Yaw(h.yaw)}, {0, 0, 0.05}), Yaw(h.yaw)};
    const std::vector<Pose> body = BodyTPose();
    for (size_t i = 0; i < snapshot.size(); ++i) {
        CAPTURE(i);
        const Pose replayed = FromFrame(A, snapshot[i]);
        const Pose expected = Compose(bodyAtReplay, body[i]);
        CHECK(Near(replayed, expected, 1e-9));
    }

    // Headset replayed at standing height, directly above the real HMD X/Z.
    const Pose replayedHmd = FromFrame(A, snapshot[0]);
    CHECK(Near(HeightAboveFloor(rawToStanding, replayedHmd.position), headsetHeight));
    CHECK(Near(replayedHmd.position.x, -3));
    CHECK(Near(replayedHmd.position.z, 4));

    // Relative geometry (arm span, hand-to-elbow) unchanged.
    CHECK(Near(Length(FromFrame(A, snapshot[1]).position - FromFrame(A, snapshot[2]).position),
               Length(recordedWorld[1].position - recordedWorld[2].position)));
    CHECK(Near(Length(FromFrame(A, snapshot[1]).position - FromFrame(A, snapshot[5]).position),
               Length(recordedWorld[1].position - recordedWorld[5].position)));

    SUBCASE("replay through DriverPose_t")
    {
        const vr::DriverPose_t dp = MakeWorldDriverPose(FromFrame(A, snapshot[3]));
        CHECK(Near(WorldPoseFromDriverPose(dp), Compose(bodyAtReplay, body[3]), 1e-9));
    }

    SUBCASE("replay with the recorded heading reproduces the recording")
    {
        const Pose sameA = FloorFrame(hmd.position, psi, rawToStanding);
        for (size_t i = 0; i < snapshot.size(); ++i)
            CHECK(Near(FromFrame(sameA, snapshot[i]), recordedWorld[i], 1e-9));
    }
}
