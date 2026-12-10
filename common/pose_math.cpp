#include "pose_math.h"

#include <cmath>
#include <cstring>

namespace vrcr {

double DegToRad(double deg) { return deg * (kPi / 180.0); }
double RadToDeg(double rad) { return rad * (180.0 / kPi); }

double WrapAngle(double rad)
{
    if (!std::isfinite(rad))
        return 0;
    double r = std::fmod(rad + kPi, 2 * kPi);
    if (r <= 0)
        r += 2 * kPi;
    return r - kPi;
}

// --- Vec3 ---
Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator-(const Vec3& a) { return {-a.x, -a.y, -a.z}; }
Vec3 operator*(const Vec3& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
Vec3 operator*(double s, const Vec3& a) { return a * s; }
double Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3 Cross(const Vec3& a, const Vec3& b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

double Length(const Vec3& a) { return std::sqrt(Dot(a, a)); }

Vec3 Normalize(const Vec3& a)
{
    const double len = Length(a);
    if (!(len > 1e-12))
        return {};
    return a * (1.0 / len);
}

// --- Quat ---
Quat operator*(const Quat& a, const Quat& b)
{
    return {
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
    };
}

double Dot(const Quat& a, const Quat& b) { return a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z; }

Quat Conjugate(const Quat& q) { return {q.w, -q.x, -q.y, -q.z}; }

Quat Normalize(const Quat& q)
{
    const double len = std::sqrt(Dot(q, q));
    if (!(len > 1e-12) || !std::isfinite(len))
        return {};
    const double s = 1.0 / len;
    return {q.w * s, q.x * s, q.y * s, q.z * s};
}

Vec3 Rotate(const Quat& q, const Vec3& v)
{
    // v' = v + 2w (u x v) + 2 u x (u x v), u = (x, y, z)
    const Vec3 u{q.x, q.y, q.z};
    const Vec3 t = Cross(u, v) * 2.0;
    return v + t * q.w + Cross(u, t);
}

Quat QuatFromAxisAngle(const Vec3& axis, double angleRad)
{
    const Vec3 n = Normalize(axis);
    const double s = std::sin(angleRad / 2);
    return Normalize(Quat{std::cos(angleRad / 2), n.x * s, n.y * s, n.z * s});
}

Quat Yaw(double rad) { return {std::cos(rad / 2), 0, std::sin(rad / 2), 0}; }

double AngleBetween(const Quat& a, const Quat& b)
{
    double d = std::fabs(Dot(Normalize(a), Normalize(b)));
    if (d > 1)
        d = 1;
    return 2 * std::acos(d);
}

Vec3 ForwardOf(const Quat& q) { return Rotate(q, {0, 0, -1}); }
Vec3 UpOf(const Quat& q) { return Rotate(q, {0, 1, 0}); }
Vec3 RightOf(const Quat& q) { return Rotate(q, {1, 0, 0}); }

// --- Pose ---
Pose Compose(const Pose& a, const Pose& b)
{
    return {a.position + Rotate(a.rotation, b.position), Normalize(a.rotation * b.rotation)};
}

Pose Inverse(const Pose& p)
{
    const Quat inv = Conjugate(p.rotation);
    return {Rotate(inv, -p.position), inv};
}

Vec3 TransformPoint(const Pose& p, const Vec3& v) { return p.position + Rotate(p.rotation, v); }

// --- 3x4 matrices ---
Quat QuatFromRotationMatrix(const double r[3][3])
{
    // Shepperd's method: pick the largest of w, x, y, z to divide by.
    const double tr = r[0][0] + r[1][1] + r[2][2];
    Quat q;
    if (tr > r[0][0] && tr > r[1][1] && tr > r[2][2]) {
        const double s = std::sqrt(1.0 + tr) * 2; // 4w
        q.w = 0.25 * s;
        q.x = (r[2][1] - r[1][2]) / s;
        q.y = (r[0][2] - r[2][0]) / s;
        q.z = (r[1][0] - r[0][1]) / s;
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        const double s = std::sqrt(1.0 + r[0][0] - r[1][1] - r[2][2]) * 2; // 4x
        q.w = (r[2][1] - r[1][2]) / s;
        q.x = 0.25 * s;
        q.y = (r[0][1] + r[1][0]) / s;
        q.z = (r[0][2] + r[2][0]) / s;
    } else if (r[1][1] > r[2][2]) {
        const double s = std::sqrt(1.0 + r[1][1] - r[0][0] - r[2][2]) * 2; // 4y
        q.w = (r[0][2] - r[2][0]) / s;
        q.x = (r[0][1] + r[1][0]) / s;
        q.y = 0.25 * s;
        q.z = (r[1][2] + r[2][1]) / s;
    } else {
        const double s = std::sqrt(1.0 + r[2][2] - r[0][0] - r[1][1]) * 2; // 4z
        q.w = (r[1][0] - r[0][1]) / s;
        q.x = (r[0][2] + r[2][0]) / s;
        q.y = (r[1][2] + r[2][1]) / s;
        q.z = 0.25 * s;
    }
    if (q.w < 0)
        q = {-q.w, -q.x, -q.y, -q.z};
    return Normalize(q);
}

Pose PoseFromRowMajor34(std::span<const double, 12> m)
{
    const double r[3][3] = {
        {m[0], m[1], m[2]},
        {m[4], m[5], m[6]},
        {m[8], m[9], m[10]},
    };
    return {{m[3], m[7], m[11]}, QuatFromRotationMatrix(r)};
}

void RowMajor34FromPose(const Pose& p, std::span<double, 12> out)
{
    const Vec3 cx = Rotate(p.rotation, {1, 0, 0});
    const Vec3 cy = Rotate(p.rotation, {0, 1, 0});
    const Vec3 cz = Rotate(p.rotation, {0, 0, 1});
    const double rows[3][4] = {
        {cx.x, cy.x, cz.x, p.position.x},
        {cx.y, cy.y, cz.y, p.position.y},
        {cx.z, cy.z, cz.z, p.position.z},
    };
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            out[static_cast<size_t>(r * 4 + c)] = rows[r][c];
}

// --- Averaging ---
Quat AverageQuats(std::span<const Quat> qs)
{
    if (qs.empty())
        return {};
    const Quat ref = qs[0];
    Quat sum{0, 0, 0, 0};
    for (const Quat& q : qs) {
        const double s = Dot(q, ref) < 0 ? -1.0 : 1.0;
        sum.w += q.w * s;
        sum.x += q.x * s;
        sum.y += q.y * s;
        sum.z += q.z * s;
    }
    return Normalize(sum);
}

Pose AveragePoses(std::span<const Pose> poses)
{
    if (poses.empty())
        return {};
    Vec3 sum;
    Quat ref = poses[0].rotation;
    Quat qsum{0, 0, 0, 0};
    for (const Pose& p : poses) {
        sum = sum + p.position;
        const double s = Dot(p.rotation, ref) < 0 ? -1.0 : 1.0;
        qsum.w += p.rotation.w * s;
        qsum.x += p.rotation.x * s;
        qsum.y += p.rotation.y * s;
        qsum.z += p.rotation.z * s;
    }
    return {sum * (1.0 / static_cast<double>(poses.size())), Normalize(qsum)};
}

// --- Heading ---
const char* HeadingSourceName(HeadingSource s)
{
    switch (s) {
    case HeadingSource::Forward: return "forward";
    case HeadingSource::Up: return "up";
    case HeadingSource::Fixed: return "fixed";
    }
    return "forward";
}

bool ParseHeadingSource(const char* name, HeadingSource& out)
{
    if (!name)
        return false;
    for (HeadingSource s : {HeadingSource::Forward, HeadingSource::Up, HeadingSource::Fixed}) {
        if (std::strcmp(name, HeadingSourceName(s)) == 0) {
            out = s;
            return true;
        }
    }
    return false;
}

double YawOfDirection(const Vec3& d)
{
    if (d.x == 0 && d.z == 0)
        return 0;
    return WrapAngle(std::atan2(-d.x, -d.z));
}

double HeadingFromForward(const Quat& hmdRotation)
{
    return YawOfDirection(ForwardOf(Normalize(hmdRotation)));
}

Heading HeadingAuto(const Quat& hmdRotation)
{
    const Quat q = Normalize(hmdRotation);
    const Vec3 u = UpOf(q);
    const Vec3 f = ForwardOf(q);
    const double uxz = u.x * u.x + u.z * u.z;
    const double fxz = f.x * f.x + f.z * f.z;
    if (uxz > fxz)
        return {YawOfDirection(u), HeadingSource::Up};
    return {YawOfDirection(f), HeadingSource::Forward};
}

double StandingYawToRaw(double standingYaw, const Pose& rawToStanding)
{
    // Standing yaw of a raw direction = raw yaw + yaw of rawToStanding.
    const double alpha = YawOfDirection(ForwardOf(rawToStanding.rotation));
    return WrapAngle(standingYaw - alpha);
}

// --- Raw / standing space ---
Pose RawToStanding(const Pose& rawToStanding, const Pose& rawPose)
{
    return Compose(rawToStanding, rawPose);
}

Pose StandingToRaw(const Pose& rawToStanding, const Pose& standingPose)
{
    return Compose(Inverse(rawToStanding), standingPose);
}

double FloorYRaw(const Pose& rawToStanding, double rawX, double rawZ)
{
    // Solve (T * (x, y, z)).y == 0 for y. Row 1 of T: (r10, r11, r12, t1).
    const Quat& q = rawToStanding.rotation;
    const Vec3 colX = Rotate(q, {1, 0, 0});
    const Vec3 colY = Rotate(q, {0, 1, 0});
    const Vec3 colZ = Rotate(q, {0, 0, 1});
    const double r11 = colY.y;
    if (std::fabs(r11) < 1e-6)
        return TransformPoint(Inverse(rawToStanding), {}).y;
    return -(colX.y * rawX + colZ.y * rawZ + rawToStanding.position.y) / r11;
}

double HeightAboveFloor(const Pose& rawToStanding, const Vec3& rawPoint)
{
    return TransformPoint(rawToStanding, rawPoint).y;
}

// --- Frames ---
Pose FloorFrame(const Vec3& hmdRawPosition, double headingYaw, const Pose& rawToStanding)
{
    const double floorY = FloorYRaw(rawToStanding, hmdRawPosition.x, hmdRawPosition.z);
    return {{hmdRawPosition.x, floorY, hmdRawPosition.z}, Yaw(headingYaw)};
}

Pose ToFrame(const Pose& frame, const Pose& worldPose) { return Compose(Inverse(frame), worldPose); }

Pose FromFrame(const Pose& frame, const Pose& framePose) { return Compose(frame, framePose); }

} // namespace vrcr
