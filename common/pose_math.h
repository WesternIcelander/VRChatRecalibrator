#pragma once

// Small rigid-transform math for poses, self-contained (no OpenVR dependency).
// The DriverPose_t adapter lives in pose_math_driver.h (driver side only).
//
// Conventions (same as OpenVR):
// - Right-handed coordinates, meters. +X right, +Y up, -Z forward (a device
//   with identity rotation looks along -Z with its top along +Y).
// - Quaternions are (w, x, y, z), unit length, rotating vectors actively:
//   v' = q * v * conj(q).
// - A Pose is a rigid transform "parentFromChild": applying it to a point in
//   child coordinates gives the point in parent coordinates:
//   p_parent = pose.position + Rotate(pose.rotation, p_child).
//   Compose(a, b) = a * b (b applied first), so worldFromC = worldFromB * bFromC.
// - 3x4 matrices (HmdMatrix34_t) are row-major: m[row][col], column 3 is the
//   translation, p' = M[:, 0..2] * p + M[:, 3].
// - Raw space: the tracking space driver poses end up in (after
//   worldFromDriver). Standing space: what apps see for the standing universe;
//   rawToStanding (IVRSystem::GetRawZeroPoseToStandingAbsoluteTrackingPose)
//   maps raw to standing coordinates. The floor is y = 0 in standing space.
// - Heading (yaw) ψ, radians: rotation about +Y. Yaw(ψ) turns -Z (forward)
//   into (-sin ψ, 0, -cos ψ); ψ = 0 means facing -Z, positive ψ turns left
//   (counter-clockwise seen from above).

#include <span>

namespace vrcr {

inline constexpr double kPi = 3.14159265358979323846;

double DegToRad(double deg);
double RadToDeg(double rad);
// Wraps an angle to (-π, π].
double WrapAngle(double rad);

struct Vec3 {
    double x = 0, y = 0, z = 0;
};

struct Quat {
    double w = 1, x = 0, y = 0, z = 0;
};

struct Pose {
    Vec3 position;
    Quat rotation;
};

// --- Vec3 ---
Vec3 operator+(const Vec3& a, const Vec3& b);
Vec3 operator-(const Vec3& a, const Vec3& b);
Vec3 operator-(const Vec3& a);
Vec3 operator*(const Vec3& a, double s);
Vec3 operator*(double s, const Vec3& a);
double Dot(const Vec3& a, const Vec3& b);
Vec3 Cross(const Vec3& a, const Vec3& b);
double Length(const Vec3& a);
// Returns a zero vector for a (near) zero input.
Vec3 Normalize(const Vec3& a);

// --- Quat ---
Quat operator*(const Quat& a, const Quat& b); // Hamilton product
double Dot(const Quat& a, const Quat& b);
Quat Conjugate(const Quat& q); // inverse for unit quaternions
// Returns identity for a (near) zero or non-finite input, so garbage from a
// driver never propagates as NaN.
Quat Normalize(const Quat& q);
Vec3 Rotate(const Quat& q, const Vec3& v);
Quat QuatFromAxisAngle(const Vec3& axis, double angleRad);
Quat Yaw(double rad); // rotation about +Y
// Angle between two rotations in radians [0, π] (sign of q ignored).
double AngleBetween(const Quat& a, const Quat& b);

// Device axes in the parent frame.
Vec3 ForwardOf(const Quat& q); // Rotate(q, (0, 0, -1))
Vec3 UpOf(const Quat& q);      // Rotate(q, (0, 1, 0))
Vec3 RightOf(const Quat& q);   // Rotate(q, (1, 0, 0))

// --- Pose ---
Pose Compose(const Pose& a, const Pose& b); // a * b
Pose Inverse(const Pose& p);
Vec3 TransformPoint(const Pose& p, const Vec3& v);

// --- 3x4 matrices (row-major 12 values, see conventions) ---
Pose PoseFromRowMajor34(std::span<const double, 12> m);
void RowMajor34FromPose(const Pose& p, std::span<double, 12> out);
Quat QuatFromRotationMatrix(const double r[3][3]);

// Works with vr::HmdMatrix34_t from either openvr.h or openvr_driver.h
// (anything with a float/double m[3][4]).
template <class M34>
Pose PoseFromMatrix34(const M34& mat)
{
    double a[12];
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            a[r * 4 + c] = static_cast<double>(mat.m[r][c]);
    return PoseFromRowMajor34(std::span<const double, 12>(a));
}

// --- Averaging ---
// Sign-aligned quaternion average: every sample is flipped into the
// hemisphere of the first one, summed and normalized. Good for samples that
// are close together (jitter over a short window). Empty input: identity.
Quat AverageQuats(std::span<const Quat> qs);
// Mean position + AverageQuats. Empty input: identity pose.
Pose AveragePoses(std::span<const Pose> poses);

// --- Heading ---
enum class HeadingSource {
    Forward, // horizontal projection of the forward vector (head upright)
    Up,      // horizontal projection of the up vector (lying down)
    Fixed,   // fixed angle from the config
};
const char* HeadingSourceName(HeadingSource s); // "forward" / "up" / "fixed"
// Parses the names above; returns false for anything else.
bool ParseHeadingSource(const char* name, HeadingSource& out);

struct Heading {
    double yaw = 0; // radians, wrapped to (-π, π]
    HeadingSource source = HeadingSource::Forward;
};

// Heading of a horizontal direction (y ignored): ψ = atan2(-d.x, -d.z).
double YawOfDirection(const Vec3& d);
// Heading from the forward vector only (recording: always standing).
double HeadingFromForward(const Quat& hmdRotation);
// The up/forward rule: with u = UpOf(q), f = ForwardOf(q), use the horizontal
// projection of u if |u_xz| > |f_xz| (head tilted back/sideways more than
// ~45°, i.e. lying), else that of f. Ties go to forward. One of the two is
// always at least 1/√2 long, so the result is never degenerate.
Heading HeadingAuto(const Quat& hmdRotation);
// Heading in raw space of a direction whose heading in standing space is
// standingYaw (e.g. a fixed heading from the config meant relative to the
// play area). Uses the yaw part of rawToStanding.
double StandingYawToRaw(double standingYaw, const Pose& rawToStanding);

// --- Raw / standing space and floor ---
Pose RawToStanding(const Pose& rawToStanding, const Pose& rawPose);
Pose StandingToRaw(const Pose& rawToStanding, const Pose& standingPose);
// Raw-space Y of the floor (standing y = 0) at raw X/Z. Falls back to the
// standing origin's raw Y if the transform is degenerate (no Y component).
double FloorYRaw(const Pose& rawToStanding, double rawX, double rawZ);
// Height of a raw-space point above the floor (its standing-space Y).
double HeightAboveFloor(const Pose& rawToStanding, const Vec3& rawPoint);

// --- Snapshot frame S and anchor frame A ---
// Frame on the floor under the headset, rotated by the given heading:
// origin = (hmd.x, floor y at hmd x/z, hmd.z), rotation = Yaw(heading).
// Both S (recording) and A (replay) are built with this.
Pose FloorFrame(const Vec3& hmdRawPosition, double headingYaw, const Pose& rawToStanding);
// Device pose relative to S: Inverse(S) * worldPose.
Pose ToFrame(const Pose& frame, const Pose& worldPose);
// Replayed world pose: A * framePose.
Pose FromFrame(const Pose& frame, const Pose& framePose);

} // namespace vrcr
