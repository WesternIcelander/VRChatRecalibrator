// Trigger detection: component table filled by the input detours
// (trigger_state) and the pure trigger logic (trigger_logic).
#include <doctest/doctest.h>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "trigger_logic.h"
#include "trigger_state.h"

using namespace vrcr;
namespace ts = vrcr::trigger_state;

namespace {

const ts::Component* FindHandle(const std::vector<ts::Component>& cs, uint64_t handle)
{
    for (const auto& c : cs) {
        if (c.handle == handle) {
            return &c;
        }
    }
    return nullptr;
}

TriggerComponentReading Value(double v, uint64_t updates = 1) { return {TriggerKind::Value, v, updates}; }
TriggerComponentReading Click(bool pressed, uint64_t updates = 1)
{
    return {TriggerKind::Click, pressed ? 1.0 : 0.0, updates};
}

} // namespace

TEST_CASE("trigger paths")
{
    CHECK(ts::KindOfPath("/input/trigger/value") == ts::Kind::Value);
    CHECK(ts::KindOfPath("/input/trigger/click") == ts::Kind::Click);
    CHECK(ts::KindOfPath("/INPUT/Trigger/Value") == ts::Kind::Value);
    CHECK(ts::KindOfPath("/input/trigger/touch") == ts::Kind::None);
    CHECK(ts::KindOfPath("/input/trigger/value2") == ts::Kind::None);
    CHECK(ts::KindOfPath("/input/trigger") == ts::Kind::None);
    CHECK(ts::KindOfPath("/input/system/click") == ts::Kind::None);
    CHECK(ts::KindOfPath("") == ts::Kind::None);
    CHECK(ts::KindOfPath(nullptr) == ts::Kind::None);
}

TEST_CASE("trigger_state records trigger components and their latest values")
{
    ts::Reset();
    ts::OnCreate(101, "/input/system/click", 1);
    ts::OnCreate(101, "/input/trigger/click", 2);
    ts::OnCreate(101, "/input/trigger/value", 3);
    ts::OnCreate(102, "/input/trigger/value", 0x7000000000000004ull);
    ts::OnCreate(102, "/input/trigger/value", 0); // invalid handle: ignored
    CHECK(ts::CreatedCount() == 4);

    auto cs = ts::Components();
    REQUIRE(cs.size() == 3);
    CHECK(cs[0].slot == 0);
    CHECK(cs[0].handle == 2);
    CHECK(cs[0].container == 101);
    CHECK(cs[0].kind == ts::Kind::Click);
    CHECK(cs[1].kind == ts::Kind::Value);
    CHECK(cs[2].container == 102);
    for (const auto& c : cs) {
        CHECK(c.updates == 0);
        CHECK(c.value == 0.0f);
    }

    ts::OnUpdateScalar(3, 0.25f);
    ts::OnUpdateScalar(3, 0.75f);
    ts::OnUpdateBoolean(2, true);
    ts::OnUpdateScalar(0x7000000000000004ull, 1.0f);
    ts::OnUpdateBoolean(1, true); // known, not a trigger
    cs = ts::Components();
    CHECK(FindHandle(cs, 3)->value == 0.75f);
    CHECK(FindHandle(cs, 3)->updates == 2);
    CHECK(FindHandle(cs, 2)->value == 1.0f);
    CHECK(FindHandle(cs, 2)->updates == 1);
    CHECK(FindHandle(cs, 0x7000000000000004ull)->value == 1.0f);
    CHECK(ts::UnknownUpdates() == 0);
    CHECK_FALSE(ts::Overflow());

    // Components created before the hooks (never seen created) are counted.
    ts::OnUpdateScalar(99, 0.5f);
    ts::OnUpdateBoolean(98, true);
    CHECK(ts::UnknownUpdates() == 2);
    CHECK(ts::Components().size() == 3);

    ts::Reset();
    CHECK(ts::Components().empty());
    CHECK(ts::UnknownUpdates() == 0);
    CHECK(ts::CreatedCount() == 0);
    ts::OnUpdateScalar(3, 0.5f); // forgotten by Reset
    CHECK(ts::UnknownUpdates() == 1);
}

TEST_CASE("trigger_state: colliding handles, slot limit")
{
    ts::Reset();
    // Handles that differ only above the hash bits still resolve.
    for (uint64_t i = 1; i <= 200; ++i) {
        ts::OnCreate(1, "/input/a/click", i << 40);
    }
    for (uint64_t i = 1; i <= 200; ++i) {
        ts::OnUpdateBoolean(i << 40, true);
    }
    CHECK(ts::UnknownUpdates() == 0);
    CHECK_FALSE(ts::Overflow());

    for (int i = 0; i < ts::kMaxTriggerComponents + 3; ++i) {
        ts::OnCreate(7, "/input/trigger/value", 1000 + static_cast<uint64_t>(i));
    }
    CHECK(ts::Components().size() == static_cast<size_t>(ts::kMaxTriggerComponents));
    CHECK(ts::Overflow());
    ts::OnUpdateScalar(1000 + ts::kMaxTriggerComponents + 1, 0.5f); // created, but no slot: not unknown
    CHECK(ts::UnknownUpdates() == 0);
    ts::Reset();
}

TEST_CASE("trigger_state: concurrent creates and updates")
{
    ts::Reset();
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([t, &go] {
            while (!go) {
            }
            const uint64_t base = 1000000ull * static_cast<uint64_t>(t + 1);
            ts::OnCreate(static_cast<uint64_t>(t), "/input/trigger/value", base);
            for (uint64_t k = 1; k <= 100; ++k) {
                ts::OnCreate(static_cast<uint64_t>(t), "/input/x/click", base + k);
            }
            for (int k = 0; k < 10000; ++k) {
                ts::OnUpdateScalar(base, static_cast<float>(k % 100) / 100.0f);
                ts::OnUpdateBoolean(base + 1 + static_cast<uint64_t>(k % 100), true);
            }
            ts::OnUpdateScalar(base, 0.5f + 0.1f * static_cast<float>(t));
        });
    }
    go = true;
    for (auto& th : threads) {
        th.join();
    }
    const auto cs = ts::Components();
    REQUIRE(cs.size() == 4);
    for (const auto& c : cs) {
        const int t = static_cast<int>(c.container);
        CHECK(c.handle == 1000000ull * static_cast<uint64_t>(t + 1));
        CHECK(c.updates == 10001);
        CHECK(c.value == doctest::Approx(0.5f + 0.1f * static_cast<float>(t)));
    }
    CHECK(ts::UnknownUpdates() == 0);
    CHECK(ts::CreatedCount() == 404);
    ts::Reset();
}

TEST_CASE("CombineHand: value preferred, click as fallback")
{
    CHECK_FALSE(CombineHand({}).has_value());
    CHECK(*CombineHand({Value(0.4)}) == doctest::Approx(0.4));
    CHECK(*CombineHand({Value(0.4), Value(0.9)}) == doctest::Approx(0.9)); // two devices of one hand: highest
    CHECK(*CombineHand({Value(0.3), Click(true)}) == doctest::Approx(0.3)); // value wins when it updates
    CHECK(*CombineHand({Click(true)}) == doctest::Approx(1.0));
    CHECK(*CombineHand({Click(false)}) == doctest::Approx(0.0));
    CHECK(*CombineHand({Click(false), Click(true)}) == doctest::Approx(1.0));
    // A value component that never sent an update while the click did.
    CHECK(*CombineHand({Value(0.0, 0), Click(true, 3)}) == doctest::Approx(1.0));
    // Neither updated yet: the value (0).
    CHECK(*CombineHand({Value(0.0, 0), Click(false, 0)}) == doctest::Approx(0.0));
    CHECK(*CombineHand({Value(1.7)}) == doctest::Approx(1.0)); // clamped
}

TEST_CASE("trigger availability and reasons (8.2)")
{
    TriggerAvailabilityInput in;
    in.hooks_active = false;
    in.hooks_error = "MinHook not initialized";
    auto a = EvaluateAvailability(in);
    CHECK_FALSE(a.available);
    CHECK(a.reason == "input hooks not active: MinHook not initialized");

    in = {};
    in.hooks_active = true;
    in.left_has_component = true;
    in.right_has_component = true;
    a = EvaluateAvailability(in);
    CHECK(a.available);
    CHECK(a.reason.empty());
    in.unknown_updates = 5; // other components from early drivers don't matter
    CHECK(EvaluateAvailability(in).available);

    in = {};
    in.hooks_active = true;
    a = EvaluateAvailability(in);
    CHECK_FALSE(a.available);
    CHECK(a.reason == "left: no controller; right: no controller");

    // Controllers present, components created before the hooks.
    in.left_without = {"testrig-left"};
    in.right_without = {"testrig-right", "HANDR"};
    in.unknown_updates = 12;
    a = EvaluateAvailability(in);
    CHECK_FALSE(a.available);
    CHECK(a.reason ==
          "left: trigger of testrig-left created before vrchatrecal loaded (driver load order); right: trigger of "
          "testrig-right, HANDR created before vrchatrecal loaded (driver load order) (input updates seen from "
          "components created before the hooks)");

    in = {};
    in.hooks_active = true;
    in.left_has_component = true;
    in.right_without = {"r"};
    a = EvaluateAvailability(in);
    CHECK(a.reason == "right: no trigger component seen for r");
}

namespace {

// Fake clock; frames every 11 ms like RunFrame at ~90 Hz.
struct EndHarness {
    TriggerEndDetector d;
    double now = 500;
    double threshold = 0.8;
    double delay = 0.1;
    int confirmations = 0;
    double confirmedAt = -1;
    EndHarness() { d.Reset(); }
    void Run(double seconds, std::optional<double> l, std::optional<double> r)
    {
        const double end = now + seconds;
        for (; now < end; now += 0.011) {
            if (d.Update(now, l, r, threshold, delay)) {
                ++confirmations;
                confirmedAt = now;
            }
        }
    }
};

} // namespace

TEST_CASE("trigger end: release, press both, let go, short delay (8.3)")
{
    EndHarness h;
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::WaitRelease);
    h.Run(1, 0.0, 0.0);
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::WaitPull);
    CHECK(h.d.LeftReleased());
    CHECK(h.d.RightReleased());
    h.Run(1, 0.5, 0.79); // below the threshold
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::WaitPull);
    const double pulledAt = h.now;
    h.Run(2, 0.8, 0.95); // held: nothing happens on triggers down, however long
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::Pressed);
    CHECK(h.d.PulledSince() == doctest::Approx(pulledAt));
    CHECK(h.confirmations == 0);
    h.Run(0.5, 0.5, 0.3); // partly let go: still pressed
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::Pressed);
    const double upAt = h.now;
    h.Run(0.05, 0.1, 0.0); // both up
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::Confirming);
    CHECK(h.d.ReleasedSince() == doctest::Approx(upAt));
    CHECK(h.confirmations == 0);
    h.Run(0.1, 0.0, 0.0);
    CHECK(h.confirmations == 1);
    CHECK(h.confirmedAt - upAt >= 0.1);
    CHECK(h.confirmedAt - upAt < 0.1 + 0.012);
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::Confirmed);
    h.Run(1, 1.0, 1.0); // reported once
    h.Run(1, 0.0, 0.0);
    CHECK(h.confirmations == 1);
}

TEST_CASE("trigger end: a quick press of both ends it on release")
{
    EndHarness h;
    h.Run(0.1, 0.0, 0.0);
    h.Run(0.022, 1.0, 1.0); // two frames
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::Pressed);
    const double upAt = h.now;
    h.Run(0.3, 0.0, 0.0);
    CHECK(h.confirmations == 1);
    CHECK(h.confirmedAt - upAt >= 0.1);
    CHECK(h.confirmedAt - upAt < 0.1 + 0.012);
}

TEST_CASE("trigger end: one released before the other; pulling again during the delay")
{
    EndHarness h;
    h.Run(0.1, 0.0, 0.0);
    h.Run(0.2, 1.0, 1.0);
    h.Run(1, 0.0, 1.0); // left up, right still held: waits for both
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::Pressed);
    CHECK(h.confirmations == 0);
    const double upAt = h.now;
    h.Run(0.05, 0.0, 0.0);
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::Confirming);
    h.Run(0.1, 1.0, 1.0); // pulled again within the delay: still ends
    CHECK(h.confirmations == 1);
    CHECK(h.confirmedAt - upAt < 0.1 + 0.012);
}

TEST_CASE("trigger end: triggers held at activation must be released first")
{
    EndHarness h;
    h.Run(5, 1.0, 1.0); // held through activation: nothing
    CHECK(h.confirmations == 0);
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::WaitRelease);
    h.Run(0.1, 0.1, 1.0); // left released, right still held
    CHECK(h.d.LeftReleased());
    CHECK_FALSE(h.d.RightReleased());
    h.Run(2, 1.0, 1.0);
    h.Run(1, 0.0, 0.0); // letting go of the activation hold isn't a confirm
    CHECK(h.confirmations == 0);
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::WaitPull);
    h.Run(0.1, 1.0, 1.0);
    h.Run(0.2, 0.0, 0.0);
    CHECK(h.confirmations == 1);

    // 0.2 itself is not "released".
    h.d.Reset();
    h.confirmations = 0;
    h.Run(1, 0.2, 0.2);
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::WaitRelease);
    h.Run(1, 1.0, 1.0);
    h.Run(1, 0.2, 0.2);
    CHECK(h.confirmations == 0);
}

TEST_CASE("trigger end: one trigger alone doesn't end it")
{
    EndHarness h;
    h.Run(0.1, 0.0, 0.0);
    h.Run(3, 1.0, 0.0);
    h.Run(0.5, 0.0, 0.0);
    h.Run(3, 0.0, 1.0);
    h.Run(0.5, 0.0, 0.0);
    CHECK(h.confirmations == 0);
    CHECK(h.d.GetPhase() == TriggerEndDetector::Phase::WaitPull);
}

TEST_CASE("trigger end: unavailable hands, click levels, zero delay")
{
    EndHarness h;
    h.Run(1, std::nullopt, 0.0);
    CHECK_FALSE(h.d.LeftReleased());
    h.Run(1, std::nullopt, 1.0);
    CHECK(h.confirmations == 0);
    // Click-only hands (CombineHand gives 0 / 1), zero delay: ends on the release frame.
    h.Run(0.1, 0.0, 0.0);
    h.delay = 0;
    h.Run(0.011, 1.0, 1.0);
    CHECK(h.confirmations == 0);
    const double upAt = h.now;
    h.Run(0.011, 0.0, 0.0);
    CHECK(h.confirmations == 1);
    CHECK(h.confirmedAt == doctest::Approx(upAt));

    // A hand that becomes unavailable while pressed counts as let go.
    EndHarness g;
    g.Run(0.1, 0.0, 0.0);
    g.Run(0.2, 1.0, 1.0);
    g.Run(0.05, 0.0, std::nullopt);
    CHECK(g.d.GetPhase() == TriggerEndDetector::Phase::Confirming);
    g.Run(0.1, 0.0, std::nullopt);
    CHECK(g.confirmations == 1);

    // Threshold 1.0 needs a full pull.
    EndHarness f;
    f.threshold = 1.0;
    f.Run(0.1, 0.0, 0.0);
    f.Run(1, 0.99, 1.0);
    f.Run(0.5, 0.0, 0.0);
    CHECK(f.confirmations == 0);
    f.Run(1, 1.0, 1.0);
    f.Run(0.5, 0.0, 0.0);
    CHECK(f.confirmations == 1);
    CHECK(std::string(TriggerPhaseName(TriggerEndDetector::Phase::Pressed)) == "pressed");
    CHECK(std::string(TriggerPhaseName(TriggerEndDetector::Phase::Confirming)) == "confirming");
}
