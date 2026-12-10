#include <doctest/doctest.h>

#include <cmath>
#include <fstream>

#include "snapshot.h"
#include "temp_dir.h"

using namespace vrcr;
using nlohmann::json;

namespace {

void WriteRaw(const std::filesystem::path& p, const std::string& text)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
}

Snapshot SampleSnapshot()
{
    Snapshot s;
    s.recorded_at = "2026-12-10T21:04:05Z";
    s.headset_height = 1.7125;
    s.heading_source = HeadingSource::Forward;
    s.devices = {
        {"HMD-001", 1, "hmd", "Index", {{0, 1.7125, 0}, Normalize(Quat{0.99, -0.05, 0.01, 0})}},
        {"LHR-LEFT", 2, "left_hand", "Knuckles Left", {{-0.8, 1.45, 0.05}, Normalize(Quat{0.5, 0.5, -0.5, 0.5})}},
        {"LHR-RIGHT", 2, "right_hand", "Knuckles Right", {{0.8, 1.45, 0.05}, Normalize(Quat{0.5, 0.5, 0.5, -0.5})}},
        {"SLIME-HIP", 3, "waist", "SlimeVR Tracker", {{0, 1.0, 0.08}, Quat{}}},
        {"SLIME-ELBOW-L", 3, "", "", {{-0.45, 1.45, 0.07}, Normalize(Quat{0.7, 0, 0, 0.7})}},
    };
    return s;
}

bool SamePose(const Pose& a, const Pose& b)
{
    const double eps = 1e-12;
    return std::fabs(a.position.x - b.position.x) < eps && std::fabs(a.position.y - b.position.y) < eps &&
           std::fabs(a.position.z - b.position.z) < eps && std::fabs(Dot(a.rotation, b.rotation) - 1) < eps;
}

void CheckEqual(const Snapshot& a, const Snapshot& b)
{
    CHECK(a.version == b.version);
    CHECK(a.recorded_at == b.recorded_at);
    CHECK(a.headset_height == b.headset_height);
    CHECK(a.heading_source == b.heading_source);
    REQUIRE(a.devices.size() == b.devices.size());
    for (size_t i = 0; i < a.devices.size(); ++i) {
        CAPTURE(i);
        CHECK(a.devices[i].serial == b.devices[i].serial);
        CHECK(a.devices[i].device_class == b.devices[i].device_class);
        CHECK(a.devices[i].role == b.devices[i].role);
        CHECK(a.devices[i].model == b.devices[i].model);
        CHECK(SamePose(a.devices[i].pose, b.devices[i].pose));
    }
}

} // namespace

TEST_CASE("snapshot JSON layout")
{
    const json j = SnapshotToJson(SampleSnapshot());
    CHECK(j["version"] == 1);
    CHECK(j["recorded_at"] == "2026-12-10T21:04:05Z");
    CHECK(j["heading_source"] == "forward");
    REQUIRE(j["devices"].size() == 5);
    const json& left = j["devices"][1];
    CHECK(left["serial"] == "LHR-LEFT");
    CHECK(left["device_class"] == "controller");
    CHECK(left["role"] == "left_hand");
    CHECK(left["model"] == "Knuckles Left");
    CHECK(left["position"].size() == 3);
    CHECK(left["rotation"].size() == 4);
    CHECK(left["rotation"][0].get<double>() == doctest::Approx(0.5)); // w first
    CHECK(j["devices"][3]["device_class"] == "tracker");
}

TEST_CASE("snapshot save / load round trip and .prev backup")
{
    test::TempDir dir;
    const auto path = dir / "snapshot.json";
    const auto prev = dir / "snapshot.prev.json";
    CHECK(PreviousFilePath(path) == prev);

    const Snapshot first = SampleSnapshot();
    std::string err, warn;
    REQUIRE(SaveSnapshot(path, first, &err, &warn));
    CHECK(warn.empty());
    CHECK_FALSE(std::filesystem::exists(prev));

    Snapshot loaded;
    CHECK(LoadSnapshot(path, loaded, &err) == LoadStatus::Ok);
    CHECK(err.empty());
    CheckEqual(loaded, first);
    REQUIRE(loaded.Find("LHR-RIGHT") != nullptr);
    CHECK(loaded.Find("LHR-RIGHT")->role == "right_hand");
    CHECK(loaded.Find("NOT-THERE") == nullptr);

    Snapshot second = SampleSnapshot();
    second.recorded_at = "2026-12-11T08:00:00Z";
    second.headset_height = 1.69;
    second.devices.pop_back(); // no elbow tracker this time
    REQUIRE(SaveSnapshot(path, second, &err, &warn));

    CHECK(LoadSnapshot(path, loaded) == LoadStatus::Ok);
    CheckEqual(loaded, second);
    CHECK(LoadSnapshot(prev, loaded) == LoadStatus::Ok);
    CheckEqual(loaded, first);
    CHECK_FALSE(std::filesystem::exists(path.string() + ".tmp"));
}

TEST_CASE("snapshot load: missing or corrupt files")
{
    test::TempDir dir;
    Snapshot s = SampleSnapshot();
    std::string err;

    CHECK(LoadSnapshot(dir / "snapshot.json", s, &err) == LoadStatus::Missing);
    CHECK(s.devices.empty());

    const char* bad[] = {
        "",
        "{garbage",
        "[]",
        R"({"headset_height": 1.7, "devices": []})",                         // no version
        R"({"version": 2, "headset_height": 1.7, "devices": []})",           // newer version
        R"({"version": 1, "devices": []})",                                  // no height
        R"({"version": 1, "headset_height": "tall", "devices": []})",
        R"({"version": 1, "headset_height": 1.7})",                          // no devices
        R"({"version": 1, "headset_height": 1.7, "heading_source": "left", "devices": []})",
        R"({"version": 1, "headset_height": 1.7, "devices": [{"position": [0,0,0], "rotation": [1,0,0,0]}]})",
        R"({"version": 1, "headset_height": 1.7, "devices": [{"serial": "", "position": [0,0,0], "rotation": [1,0,0,0]}]})",
        R"({"version": 1, "headset_height": 1.7, "devices": [{"serial": "A", "position": [0,0], "rotation": [1,0,0,0]}]})",
        R"({"version": 1, "headset_height": 1.7, "devices": [{"serial": "A", "position": [0,0,"x"], "rotation": [1,0,0,0]}]})",
        R"({"version": 1, "headset_height": 1.7, "devices": [{"serial": "A", "position": [0,0,0], "rotation": [0,0,0,0]}]})",
        R"({"version": 1, "headset_height": 1.7, "devices": [{"serial": "A", "position": [0,0,0]}]})",
        R"({"version": 1, "headset_height": 1.7, "devices": [
            {"serial": "A", "position": [0,0,0], "rotation": [1,0,0,0]},
            {"serial": "A", "position": [1,0,0], "rotation": [1,0,0,0]}]})",  // duplicate serial
        R"({"version": 1, "headset_height": 1.7, "devices": [{"serial": 5, "position": [0,0,0], "rotation": [1,0,0,0]}]})",
    };
    for (const char* text : bad) {
        CAPTURE(text);
        const auto p = dir / "snapshot.json";
        WriteRaw(p, text);
        s = SampleSnapshot();
        CHECK(LoadSnapshot(p, s, &err) == LoadStatus::Corrupt);
        CHECK_FALSE(err.empty());
        CHECK(s.devices.empty());
    }
}

TEST_CASE("snapshot load: optional fields and normalization")
{
    test::TempDir dir;
    const auto p = dir / "snapshot.json";
    WriteRaw(p, R"({"version": 1, "headset_height": 1.6, "devices": [
        {"serial": "A", "position": [1, 2, 3], "rotation": [2, 0, 0, 0]},
        {"serial": "B", "device_class": 3, "position": [0, 0, 0], "rotation": [0, 0, 0, -3]},
        {"serial": "C", "device_class": "something_new", "role": null, "position": [0, 0, 0], "rotation": [1, 0, 0, 0]}
    ]})");

    Snapshot s;
    std::string err;
    REQUIRE(LoadSnapshot(p, s, &err) == LoadStatus::Ok);
    CHECK(s.recorded_at.empty());
    CHECK(s.heading_source == HeadingSource::Forward);
    CHECK(s.headset_height == doctest::Approx(1.6));
    REQUIRE(s.devices.size() == 3);
    CHECK(s.devices[0].device_class == 0);
    CHECK(s.devices[0].role.empty());
    CHECK(s.devices[0].pose.rotation.w == doctest::Approx(1));
    CHECK(s.devices[0].pose.position.z == doctest::Approx(3));
    CHECK(s.devices[1].device_class == 3);
    CHECK(s.devices[1].pose.rotation.z == doctest::Approx(-1));
    CHECK(s.devices[2].device_class == 0);
}

TEST_CASE("device class names and timestamp")
{
    CHECK(std::string(DeviceClassName(1)) == "hmd");
    CHECK(std::string(DeviceClassName(2)) == "controller");
    CHECK(std::string(DeviceClassName(3)) == "tracker");
    CHECK(std::string(DeviceClassName(99)) == "invalid");
    CHECK(ParseDeviceClass("tracking_reference") == 4);
    CHECK(ParseDeviceClass("nope") == 0);

    const std::string t = CurrentTimeIso8601Utc();
    REQUIRE(t.size() == 20);
    CHECK(t[4] == '-');
    CHECK(t[10] == 'T');
    CHECK(t[19] == 'Z');
}
