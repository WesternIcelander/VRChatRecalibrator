#include "trigger_state.h"

#include <atomic>
#include <bit>
#include <cstring>

namespace vrcr::trigger_state {
namespace {

constexpr int16_t kNotTrigger = -1;
constexpr int16_t kPending = -2; // key claimed, value not written yet

#pragma warning(disable : 4324) // padded due to alignas: intended (one cache line per slot)
struct alignas(64) Slot {
    std::atomic<bool> ready{false};
    uint64_t container = 0;
    uint64_t handle = 0;
    Kind kind = Kind::None;
    std::atomic<uint32_t> valueBits{0};
    std::atomic<uint64_t> updates{0};
};

std::atomic<uint64_t> g_keys[kHandleTableSize];
std::atomic<int16_t> g_vals[kHandleTableSize];
Slot g_slots[kMaxTriggerComponents];
std::atomic<int> g_slotCount{0};
std::atomic<uint64_t> g_unknownUpdates{0};
std::atomic<uint64_t> g_created{0};
std::atomic<bool> g_overflow{false};

uint32_t HashOf(uint64_t handle) noexcept
{
    return static_cast<uint32_t>((handle * 0x9E3779B97F4A7C15ull) >> 52) & (kHandleTableSize - 1);
}

char Lower(char c) noexcept
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool EqualsNoCase(const char* a, const char* b) noexcept
{
    for (; *a && *b; ++a, ++b) {
        if (Lower(*a) != Lower(*b)) {
            return false;
        }
    }
    return *a == *b;
}

// Slot id for `handle`: >= 0 trigger slot, kNotTrigger, kPending, or
// kNotFound if the handle was never created since Reset.
constexpr int kNotFound = -3;

int Lookup(uint64_t handle) noexcept
{
    uint32_t i = HashOf(handle);
    for (uint32_t n = 0; n < kHandleTableSize; ++n, i = (i + 1) & (kHandleTableSize - 1)) {
        const uint64_t k = g_keys[i].load(std::memory_order_acquire);
        if (k == handle) {
            return g_vals[i].load(std::memory_order_acquire);
        }
        if (k == 0) {
            return kNotFound;
        }
    }
    return kNotFound;
}

void StoreValue(uint64_t handle, float value) noexcept
{
    if (handle == 0) {
        return;
    }
    const int v = Lookup(handle);
    if (v >= 0) {
        Slot& s = g_slots[v];
        s.valueBits.store(std::bit_cast<uint32_t>(value), std::memory_order_relaxed);
        s.updates.fetch_add(1, std::memory_order_release);
    } else if (v == kNotFound) {
        g_unknownUpdates.fetch_add(1, std::memory_order_relaxed);
    }
}

} // namespace

Kind KindOfPath(const char* path) noexcept
{
    if (!path) {
        return Kind::None;
    }
    if (EqualsNoCase(path, "/input/trigger/value")) {
        return Kind::Value;
    }
    if (EqualsNoCase(path, "/input/trigger/click")) {
        return Kind::Click;
    }
    return Kind::None;
}

void Reset() noexcept
{
    for (uint32_t i = 0; i < kHandleTableSize; ++i) {
        g_keys[i].store(0, std::memory_order_relaxed);
        g_vals[i].store(kPending, std::memory_order_relaxed);
    }
    for (Slot& s : g_slots) {
        s.ready.store(false, std::memory_order_relaxed);
        s.container = 0;
        s.handle = 0;
        s.kind = Kind::None;
        s.valueBits.store(0, std::memory_order_relaxed);
        s.updates.store(0, std::memory_order_relaxed);
    }
    g_slotCount.store(0, std::memory_order_relaxed);
    g_unknownUpdates.store(0, std::memory_order_relaxed);
    g_created.store(0, std::memory_order_relaxed);
    g_overflow.store(false, std::memory_order_release);
}

void OnCreate(uint64_t container, const char* path, uint64_t handle) noexcept
{
    if (handle == 0) { // k_ulInvalidInputComponentHandle
        return;
    }
    g_created.fetch_add(1, std::memory_order_relaxed);

    // Claim the handle's table entry (or find it if a handle is reused).
    uint32_t i = HashOf(handle);
    bool claimed = false;
    for (uint32_t n = 0; n < kHandleTableSize; ++n, i = (i + 1) & (kHandleTableSize - 1)) {
        uint64_t expected = 0;
        if (g_keys[i].compare_exchange_strong(expected, handle, std::memory_order_acq_rel)) {
            claimed = true;
            break;
        }
        if (expected == handle) {
            claimed = true;
            break;
        }
    }
    if (!claimed) {
        g_overflow.store(true, std::memory_order_relaxed);
    }

    int16_t value = kNotTrigger;
    const Kind kind = KindOfPath(path);
    if (kind != Kind::None) {
        const int slot = g_slotCount.fetch_add(1, std::memory_order_acq_rel);
        if (slot < kMaxTriggerComponents) {
            Slot& s = g_slots[slot];
            s.container = container;
            s.handle = handle;
            s.kind = kind;
            s.valueBits.store(0, std::memory_order_relaxed);
            s.updates.store(0, std::memory_order_relaxed);
            s.ready.store(true, std::memory_order_release);
            value = static_cast<int16_t>(slot);
        } else {
            g_slotCount.store(kMaxTriggerComponents, std::memory_order_relaxed);
            g_overflow.store(true, std::memory_order_relaxed);
        }
    }
    if (claimed) {
        g_vals[i].store(value, std::memory_order_release);
    }
}

void OnUpdateScalar(uint64_t handle, float value) noexcept
{
    StoreValue(handle, value);
}

void OnUpdateBoolean(uint64_t handle, bool value) noexcept
{
    StoreValue(handle, value ? 1.0f : 0.0f);
}

std::vector<Component> Components()
{
    std::vector<Component> out;
    int n = g_slotCount.load(std::memory_order_acquire);
    if (n > kMaxTriggerComponents) {
        n = kMaxTriggerComponents;
    }
    for (int i = 0; i < n; ++i) {
        const Slot& s = g_slots[i];
        if (!s.ready.load(std::memory_order_acquire)) {
            continue;
        }
        Component c;
        c.slot = i;
        c.container = s.container;
        c.handle = s.handle;
        c.kind = s.kind;
        c.updates = s.updates.load(std::memory_order_acquire);
        c.value = std::bit_cast<float>(s.valueBits.load(std::memory_order_relaxed));
        out.push_back(c);
    }
    return out;
}

uint64_t UnknownUpdates() noexcept
{
    return g_unknownUpdates.load(std::memory_order_relaxed);
}

uint64_t CreatedCount() noexcept
{
    return g_created.load(std::memory_order_relaxed);
}

bool Overflow() noexcept
{
    return g_overflow.load(std::memory_order_relaxed);
}

} // namespace vrcr::trigger_state
