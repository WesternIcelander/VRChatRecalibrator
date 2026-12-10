#include <doctest/doctest.h>

#include <cstdlib>
#include <fstream>

#include "config.h"
#include "temp_dir.h"

using namespace vrcr;
using nlohmann::json;

namespace {

void WriteRaw(const std::filesystem::path& p, const std::string& text)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
}

Config NonDefaultConfig()
{
    Config c;
    c.auto_end = AutoEnd::Timer;
    c.timer_seconds = 20;
    c.hard_timeout_seconds = 45;
    c.arm_timeout_seconds = 300;
    c.heading_mode = HeadingMode::Fixed;
    c.fixed_heading_deg = -90;
    c.trigger_threshold = 0.65;
    c.trigger_confirm_delay_ms = 500;
    c.record_countdown_seconds = 5;
    c.record_window_ms = 750;
    return c;
}

} // namespace

TEST_CASE("config defaults match the plan")
{
    const Config c;
    CHECK(c.auto_end == AutoEnd::Triggers);
    CHECK(c.timer_seconds == 10);
    CHECK(c.hard_timeout_seconds == 30);
    CHECK(c.arm_timeout_seconds == 120);
    CHECK(c.heading_mode == HeadingMode::Auto);
    CHECK(c.fixed_heading_deg == 0);
    CHECK(c.trigger_threshold == doctest::Approx(0.5));
    CHECK(c.trigger_confirm_delay_ms == 100);
    CHECK(c.record_countdown_seconds == 3);
    CHECK(c.record_window_ms == 500);

    const json j = ConfigToJson(c);
    CHECK(j["auto_end"] == "triggers");
    CHECK(j["heading_mode"] == "auto");
    CHECK(j.size() == 10);
}

TEST_CASE("config save / load round trip")
{
    test::TempDir dir;
    const auto path = dir / "sub" / "config.json"; // parent folder is created
    const Config c = NonDefaultConfig();

    std::string err;
    REQUIRE(SaveConfig(path, c, &err));
    CHECK(err.empty());
    CHECK_FALSE(std::filesystem::exists(path.string() + ".tmp"));

    Config loaded;
    CHECK(LoadConfig(path, loaded, &err) == LoadStatus::Ok);
    CHECK(err.empty());
    CHECK(loaded == c);

    // Overwrite works too.
    Config c2 = c;
    c2.timer_seconds = 12.5;
    REQUIRE(SaveConfig(path, c2));
    CHECK(LoadConfig(path, loaded) == LoadStatus::Ok);
    CHECK(loaded == c2);
}

TEST_CASE("config defaults on missing or corrupt files")
{
    test::TempDir dir;
    Config c = NonDefaultConfig();
    std::string err;

    CHECK(LoadConfig(dir / "nope.json", c, &err) == LoadStatus::Missing);
    CHECK(c == Config{});

    for (const char* text : {"", "{not json", "[1, 2, 3]", "\"text\"", "{\"auto_end\": \"timer\""}) {
        CAPTURE(text);
        const auto p = dir / "config.json";
        WriteRaw(p, text);
        c = NonDefaultConfig();
        CHECK(LoadConfig(p, c, &err) == LoadStatus::Corrupt);
        CHECK_FALSE(err.empty());
        CHECK(c == Config{});
    }
}

TEST_CASE("config invalid values fall back per key")
{
    test::TempDir dir;
    const auto p = dir / "config.json";
    WriteRaw(p, R"({
        "auto_end": "timer",
        "timer_seconds": -5,
        "hard_timeout_seconds": "30",
        "arm_timeout_seconds": 60,
        "heading_mode": "sideways",
        "fixed_heading_deg": 270,
        "trigger_threshold": 1.5,
        "trigger_confirm_delay_ms": 12.5,
        "record_countdown_seconds": 0,
        "record_window_ms": 10,
        "unknown_key": true
    })");

    Config c;
    std::string err;
    CHECK(LoadConfig(p, c, &err) == LoadStatus::Ok);
    CHECK(err.find("timer_seconds") != std::string::npos);
    CHECK(err.find("hard_timeout_seconds") != std::string::npos);
    CHECK(err.find("heading_mode") != std::string::npos);
    CHECK(err.find("trigger_threshold") != std::string::npos);
    CHECK(err.find("trigger_confirm_delay_ms") != std::string::npos);
    CHECK(err.find("record_window_ms") != std::string::npos);
    CHECK(err.find("unknown_key") == std::string::npos);

    const Config d;
    CHECK(c.auto_end == AutoEnd::Timer);          // valid
    CHECK(c.timer_seconds == d.timer_seconds);    // out of range
    CHECK(c.hard_timeout_seconds == d.hard_timeout_seconds); // wrong type
    CHECK(c.arm_timeout_seconds == 60);           // valid
    CHECK(c.heading_mode == d.heading_mode);      // unknown name
    CHECK(c.fixed_heading_deg == doctest::Approx(-90)); // wrapped
    CHECK(c.trigger_threshold == d.trigger_threshold);
    CHECK(c.trigger_confirm_delay_ms == d.trigger_confirm_delay_ms); // not an integer
    CHECK(c.record_countdown_seconds == 0);       // 0 allowed
    CHECK(c.record_window_ms == d.record_window_ms);
}

TEST_CASE("partial config update (set_config)")
{
    Config c = NonDefaultConfig();
    std::string err;
    CHECK(ApplyConfigJson(json{{"timer_seconds", 15}, {"heading_mode", "auto"}}, c, &err));
    CHECK(err.empty());
    CHECK(c.timer_seconds == 15);
    CHECK(c.heading_mode == HeadingMode::Auto);
    CHECK(c.auto_end == AutoEnd::Timer); // untouched

    Config before = c;
    CHECK_FALSE(ApplyConfigJson(json{{"timer_seconds", 0}}, c, &err));
    CHECK(c == before);
    CHECK_FALSE(ApplyConfigJson(json::array(), c, &err));
    CHECK(c == before);

    // JSON round trip of the whole config.
    Config fromJson;
    CHECK(ApplyConfigJson(ConfigToJson(c), fromJson));
    CHECK(fromJson == c);
}

TEST_CASE("storage paths")
{
    CHECK(PreviousFilePath("C:/x/snapshot.json") == std::filesystem::path("C:/x/snapshot.prev.json"));

    const wchar_t* appData = _wgetenv(L"APPDATA");
    if (appData && *appData) {
        CHECK(AppDataDir() == std::filesystem::path(appData) / "VRChatRecalibrator");
        CHECK(DefaultSnapshotPath().filename() == "snapshot.json");
        CHECK(DefaultConfigPath().filename() == "config.json");
        CHECK(DefaultSnapshotPath().parent_path() == AppDataDir());
    }
}

TEST_CASE("atomic write with backup")
{
    test::TempDir dir;
    const auto p = dir / "file.json";
    const auto bak = dir / "file.prev.json";
    std::string text;

    REQUIRE(WriteTextFileAtomic(p, "one", nullptr, &bak));
    CHECK_FALSE(std::filesystem::exists(bak)); // nothing to back up yet
    REQUIRE(ReadTextFile(p, text));
    CHECK(text == "one");

    REQUIRE(WriteTextFileAtomic(p, "two", nullptr, &bak));
    REQUIRE(ReadTextFile(p, text));
    CHECK(text == "two");
    REQUIRE(ReadTextFile(bak, text));
    CHECK(text == "one");

    REQUIRE(WriteTextFileAtomic(p, "three", nullptr, &bak));
    REQUIRE(ReadTextFile(bak, text));
    CHECK(text == "two");

    // Writing into a path whose parent is a file fails cleanly, old content kept.
    std::string err;
    CHECK_FALSE(WriteTextFileAtomic(p / "child.json", "x", &err));
    CHECK_FALSE(err.empty());
    REQUIRE(ReadTextFile(p, text));
    CHECK(text == "three");
}
