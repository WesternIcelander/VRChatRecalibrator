#include "replay.h"

#include <array>
#include <atomic>
#include <memory>
#include <mutex>

#include "pose_math_driver.h"
#include "pose_state.h"

namespace vrcr::replay {

// --- Pure helpers -----------------------------------------------------------

Heading ActivationHeading(const Config& config, const Quat& hmdWorldRotation, const Pose& rawToStanding)
{
    if (config.heading_mode == HeadingMode::Fixed) {
        return {StandingYawToRaw(DegToRad(config.fixed_heading_deg), rawToStanding), HeadingSource::Fixed};
    }
    const vrcr::Heading h = HeadingAuto(hmdWorldRotation);
    return {h.yaw, h.source};
}

Pose ReplayedWorldPose(const Vec3& hmdWorldPosition, double heading, const Pose& rawToStanding,
                       const Pose& framePose)
{
    return FromFrame(FloorFrame(hmdWorldPosition, heading, rawToStanding), framePose);
}

// --- Published table ---------------------------------------------------------

namespace {

constexpr uint32_t kMax = pose_state::kMaxDevices;

struct Table {
    uint32_t hmdIndex = vr::k_unTrackedDeviceIndexInvalid;
    double heading = 0;
    Pose rawToStanding;
    std::array<bool, kMax> has{};
    std::array<Pose, kMax> framePose{};
};

std::atomic<const Table*> g_table{nullptr};

std::mutex g_tablesMutex; // guards g_tables (RunFrame thread + ReleaseRetired)
std::vector<std::unique_ptr<Table>> g_tables;

// Held anchor: headset world position while it was last tracked. Single
// writer (RunFrame thread), lock-free readers (detours). Sequence lock over
// relaxed atomics, so readers never see a mix of two positions.
struct HeldAnchor {
    std::atomic<uint32_t> seq{0};
    std::atomic<double> x{0}, y{0}, z{0};

    void Write(const Vec3& v) noexcept
    {
        const uint32_t s = seq.load(std::memory_order_relaxed);
        seq.store(s + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        x.store(v.x, std::memory_order_relaxed);
        y.store(v.y, std::memory_order_relaxed);
        z.store(v.z, std::memory_order_relaxed);
        seq.store(s + 2, std::memory_order_release);
    }

    Vec3 Read() const noexcept
    {
        Vec3 v;
        for (int attempt = 0; attempt < 1000; ++attempt) {
            const uint32_t s1 = seq.load(std::memory_order_acquire);
            if (s1 & 1u) {
                continue;
            }
            v = {x.load(std::memory_order_relaxed), y.load(std::memory_order_relaxed),
                 z.load(std::memory_order_relaxed)};
            std::atomic_thread_fence(std::memory_order_acquire);
            if (seq.load(std::memory_order_relaxed) == s1) {
                break;
            }
        }
        return v;
    }
};
HeldAnchor g_held;

bool Tracked(const vr::DriverPose_t& p) noexcept { return p.poseIsValid && p.deviceIsConnected; }

// Anchor position for a substitution of `index` (`real` = its submitted pose).
Vec3 AnchorPosition(const Table& t, uint32_t index, const vr::DriverPose_t* real) noexcept
{
    if (index == t.hmdIndex && real) {
        if (Tracked(*real)) {
            return WorldPoseFromDriverPose(*real).position;
        }
        return g_held.Read();
    }
    pose_state::Sample s;
    if (pose_state::Latest(t.hmdIndex, s) && Tracked(s.pose)) {
        return WorldPoseFromDriverPose(s.pose).position;
    }
    return g_held.Read();
}

bool Replay(const Table& t, uint32_t index, const vr::DriverPose_t* real, vr::DriverPose_t& out) noexcept
{
    const Vec3 anchor = AnchorPosition(t, index, real);
    out = MakeWorldDriverPose(ReplayedWorldPose(anchor, t.heading, t.rawToStanding, t.framePose[index]));
    return true;
}

} // namespace

void Publish(const Plan& plan, bool keepHeldAnchor)
{
    auto table = std::make_unique<Table>();
    table->hmdIndex = plan.hmd_index;
    table->heading = plan.heading;
    table->rawToStanding = plan.raw_to_standing;
    for (const DeviceEntry& d : plan.devices) {
        if (d.index < kMax) {
            table->has[d.index] = true;
            table->framePose[d.index] = d.frame_pose;
        }
    }
    if (!keepHeldAnchor) {
        g_held.Write(plan.initial_anchor);
    }
    std::lock_guard lock(g_tablesMutex);
    g_table.store(table.get(), std::memory_order_release);
    g_tables.push_back(std::move(table));
}

void Unpublish()
{
    g_table.store(nullptr, std::memory_order_release);
}

bool IsActive() noexcept
{
    return g_table.load(std::memory_order_acquire) != nullptr;
}

std::vector<uint32_t> ReplayedIndices()
{
    std::vector<uint32_t> out;
    if (const Table* t = g_table.load(std::memory_order_acquire)) {
        for (uint32_t i = 0; i < kMax; ++i) {
            if (t->has[i]) {
                out.push_back(i);
            }
        }
    }
    return out;
}

void UpdateHeldAnchor() noexcept
{
    const Table* t = g_table.load(std::memory_order_acquire);
    if (!t) {
        return;
    }
    pose_state::Sample s;
    if (pose_state::Latest(t->hmdIndex, s) && Tracked(s.pose)) {
        g_held.Write(WorldPoseFromDriverPose(s.pose).position);
    }
}

bool Substitute(uint32_t index, const vr::DriverPose_t& real, vr::DriverPose_t& out) noexcept
{
    const Table* t = g_table.load(std::memory_order_acquire);
    if (!t || index >= kMax || !t->has[index] || !real.deviceIsConnected) {
        return false;
    }
    return Replay(*t, index, &real, out);
}

bool CurrentReplayedPose(uint32_t index, vr::DriverPose_t& out) noexcept
{
    const Table* t = g_table.load(std::memory_order_acquire);
    if (!t || index >= kMax || !t->has[index]) {
        return false;
    }
    pose_state::Sample s;
    if (!pose_state::Latest(index, s) || !s.pose.deviceIsConnected) {
        return false;
    }
    return Replay(*t, index, &s.pose, out);
}

void ReleaseRetired()
{
    g_table.store(nullptr, std::memory_order_release);
    std::lock_guard lock(g_tablesMutex);
    g_tables.clear();
}

} // namespace vrcr::replay
