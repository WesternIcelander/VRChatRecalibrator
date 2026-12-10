#include "pose_state.h"

#include <windows.h>

#include <intrin.h>

#include <array>
#include <atomic>
#include <cstring>

namespace vrcr::pose_state {
namespace {

// One slot per device index. Sequence lock: `seq` is odd while a writer
// copies the pose. Writers claim the slot with a CAS (so two threads
// submitting for the same index can't interleave), readers retry until they
// see the same even value before and after copying. seq == 0: never written.
#pragma warning(push)
#pragma warning(disable : 4324) // padded due to alignas: intended (one cache line per slot)
struct alignas(64) Slot {
    std::atomic<uint32_t> seq{0};
    std::atomic<uint64_t> updates{0};
    std::atomic<bool> needsRefresh{false};
    std::atomic<bool> connected{false}; // deviceIsConnected of the latest pose
    std::atomic<bool> valid{false};     // poseIsValid of the latest pose
    std::atomic<vr::IVRServerDriverHost*> host{nullptr}; // submitting host object
    int64_t timeNs = 0;                 // written under seq
    vr::DriverPose_t pose{};            // written under seq
};
#pragma warning(pop)

std::array<Slot, kMaxDevices> g_slots;
std::atomic<uint64_t> g_seenMask{0};

int64_t QpcFrequency() noexcept
{
    static const int64_t freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return static_cast<int64_t>(f.QuadPart);
    }();
    return freq;
}

} // namespace

int64_t SteadyNowNs() noexcept
{
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    const int64_t freq = QpcFrequency();
    const int64_t sec = c.QuadPart / freq;
    const int64_t rem = c.QuadPart % freq;
    return sec * 1000000000LL + rem * 1000000000LL / freq;
}

void Reset() noexcept
{
    for (auto& s : g_slots) {
        s.seq.store(0);
        s.updates.store(0);
        s.needsRefresh.store(false);
        s.connected.store(false);
        s.valid.store(false);
        s.host.store(nullptr);
        s.timeNs = 0;
        s.pose = {};
    }
    g_seenMask.store(0);
}

void Store(uint32_t index, const vr::DriverPose_t& pose, uint32_t poseStructSize,
           vr::IVRServerDriverHost* host) noexcept
{
    if (index >= kMaxDevices) {
        return;
    }
    Slot& s = g_slots[index];
    if (host && s.host.load(std::memory_order_relaxed) != host) {
        s.host.store(host, std::memory_order_relaxed);
    }

    // Claim the slot (even -> odd). Spin briefly if another thread writes the
    // same index; drop this sample rather than block the caller.
    uint32_t seq = s.seq.load(std::memory_order_relaxed);
    for (int spins = 0;; ++spins) {
        if ((seq & 1u) == 0 &&
            s.seq.compare_exchange_weak(seq, seq + 1, std::memory_order_acquire, std::memory_order_relaxed)) {
            break;
        }
        if (spins > 1000) {
            return;
        }
        _mm_pause();
        seq = s.seq.load(std::memory_order_relaxed);
    }
    std::atomic_thread_fence(std::memory_order_release);

    const size_t n = poseStructSize < sizeof(vr::DriverPose_t) ? poseStructSize : sizeof(vr::DriverPose_t);
    std::memcpy(&s.pose, &pose, n);
    if (n < sizeof(vr::DriverPose_t)) {
        std::memset(reinterpret_cast<char*>(&s.pose) + n, 0, sizeof(vr::DriverPose_t) - n);
    }
    s.timeNs = SteadyNowNs();
    const bool connected = s.pose.deviceIsConnected;
    const bool valid = s.pose.poseIsValid;

    s.seq.store(seq + 2, std::memory_order_release);

    const bool wasConnected = s.connected.exchange(connected, std::memory_order_relaxed);
    s.valid.store(valid, std::memory_order_relaxed);
    const uint64_t prev = s.updates.fetch_add(1, std::memory_order_release);
    if (prev == 0 || (connected && !wasConnected)) {
        // First pose from this index, or it was re-activated.
        s.needsRefresh.store(true, std::memory_order_release);
        if (prev == 0) {
            g_seenMask.fetch_or(1ull << index, std::memory_order_relaxed);
        }
    }
}

bool Latest(uint32_t index, Sample& out) noexcept
{
    if (index >= kMaxDevices) {
        return false;
    }
    const Slot& s = g_slots[index];
    for (int attempt = 0; attempt < 10000; ++attempt) {
        const uint32_t before = s.seq.load(std::memory_order_acquire);
        if (before == 0) {
            return false;
        }
        if (before & 1u) {
            _mm_pause();
            continue;
        }
        std::memcpy(&out.pose, &s.pose, sizeof(vr::DriverPose_t));
        out.timeNs = s.timeNs;
        out.updates = s.updates.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (s.seq.load(std::memory_order_relaxed) == before) {
            if (out.updates == 0) {
                out.updates = 1; // the writer hasn't incremented the counter yet
            }
            return true;
        }
    }
    return false;
}

vr::IVRServerDriverHost* HostOf(uint32_t index) noexcept
{
    return index < kMaxDevices ? g_slots[index].host.load(std::memory_order_relaxed) : nullptr;
}

uint64_t UpdateCount(uint32_t index) noexcept
{
    return index < kMaxDevices ? g_slots[index].updates.load(std::memory_order_relaxed) : 0;
}

bool IsConnected(uint32_t index) noexcept
{
    return index < kMaxDevices && g_slots[index].connected.load(std::memory_order_relaxed);
}

bool IsValid(uint32_t index) noexcept
{
    return index < kMaxDevices && g_slots[index].valid.load(std::memory_order_relaxed);
}

uint64_t SeenMask() noexcept
{
    return g_seenMask.load(std::memory_order_relaxed);
}

void RequestRefresh(uint32_t index) noexcept
{
    if (index < kMaxDevices) {
        g_slots[index].needsRefresh.store(true, std::memory_order_release);
    }
}

bool TakeRefreshFlag(uint32_t index) noexcept
{
    return index < kMaxDevices && g_slots[index].needsRefresh.exchange(false, std::memory_order_acq_rel);
}

} // namespace vrcr::pose_state
