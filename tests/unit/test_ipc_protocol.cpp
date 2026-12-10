#include <doctest/doctest.h>

#include <string>

#include "ipc_protocol.h"

using namespace vrcr;
using namespace vrcr::ipc;
using nlohmann::json;

namespace {

Request RoundTrip(const Request& r)
{
    const std::string line = EncodeRequest(r);
    REQUIRE(!line.empty());
    CHECK(line.back() == '\n');
    CHECK(line.find('\n') == line.size() - 1);
    Request back;
    std::string err;
    REQUIRE_MESSAGE(ParseRequest(std::string_view(line).substr(0, line.size() - 1), back, &err), err);
    return back;
}

std::string ParseError(std::string_view line)
{
    Request r;
    std::string err;
    CHECK_FALSE(ParseRequest(line, r, &err));
    CHECK_FALSE(err.empty());
    return err;
}

Status SampleStatus()
{
    Status s;
    s.driver_version = "0.1.0";
    s.state = DriverState::Active;
    s.remaining_seconds = 12.5;
    s.countdown_seconds = 0;
    s.last_message = "ARMED -> ACTIVE (dashboard closed)";
    s.dashboard_open = false;
    s.floor_known = true;
    s.play_space_offset = 0.25;
    s.floor_warning = "play space is offset";
    s.snapshot.exists = true;
    s.snapshot.recorded_at = "2026-12-10T21:04:05Z";
    s.snapshot.headset_height = 1.72;
    s.snapshot.heading_source = "forward";
    s.snapshot.devices = {
        {"LHR-HMD", 1, "hmd", "Index", true, true},
        {"LHR-LEFT", 2, "left_hand", "Knuckles Left", true, true},
        {"SLIME-ELBOW-L", 3, "left_elbow", "SlimeVR", false, true},
    };
    s.config.auto_end = AutoEnd::Timer;
    s.config.timer_seconds = 20;
    s.config.heading_mode = HeadingMode::Fixed;
    s.config.fixed_heading_deg = 90;
    s.hooks.pose_hook = true;
    s.hooks.interface_version = "IVRServerDriverHost_006";
    s.hooks.order = "innermost";
    s.hooks.hooked_after = {"driver_01spacecalibrator.dll"};
    s.hooks.warning = "w";
    s.triggers.available = false;
    s.triggers.reason = "trigger components created before the hooks";
    s.triggers.left = 0.25;
    s.devices = {
        {"LHR-HMD", 1, "hmd", "Index", true, true},
        {"LHR-LEFT", 2, "left_hand", "Knuckles Left", true, true},
        {"LHR-BASE", 4, "", "Valve SR Imp", true, false},
    };
    s.debug_commands = true;
    s.overlay_should_quit = true;
    return s;
}

} // namespace

TEST_CASE("pipe name and state names")
{
    CHECK(std::string(kPipeNameUtf8) == R"(\\.\pipe\VRChatRecalibrator)");
    CHECK(std::wstring(kPipeName) == LR"(\\.\pipe\VRChatRecalibrator)");
    for (DriverState s : {DriverState::Idle, DriverState::Armed, DriverState::Active, DriverState::Recording}) {
        DriverState back = DriverState::Idle;
        CHECK(ParseDriverState(DriverStateName(s), back));
        CHECK(back == s);
    }
    DriverState x;
    CHECK_FALSE(ParseDriverState("IDLE", x));
    CHECK(std::string(DriverStateName(DriverState::Recording)) == "recording");
    CHECK(IsDebugOnly(Command::Activate));
    CHECK_FALSE(IsDebugOnly(Command::Arm));
#ifdef VRCR_DEBUG_COMMANDS
    CHECK(kDebugCommandsEnabled);
#else
    CHECK_FALSE(kDebugCommandsEnabled);
#endif
}

TEST_CASE("every request round-trips")
{
    for (Command c : {Command::Status, Command::Arm, Command::Cancel, Command::Record, Command::Activate}) {
        Request r;
        r.command = c;
        CHECK(RoundTrip(r) == r);
        r.id = 42;
        CHECK(RoundTrip(r) == r);
    }

    Request cfg;
    cfg.command = Command::SetConfig;
    cfg.config = {{"auto_end", "timer"}, {"timer_seconds", 15}};
    CHECK(RoundTrip(cfg) == cfg);

    for (bool open : {true, false}) {
        Request d;
        d.command = Command::Dashboard;
        d.dashboard_open = open;
        CHECK(RoundTrip(d) == d);
    }

    Request floor;
    floor.command = Command::Floor;
    floor.raw_to_standing = {1, 0, 0, 0.5, 0, 1, 0, -1.25, 0, 0, 1, 3e-7, };
    CHECK(RoundTrip(floor) == floor);
    floor.play_space_offset = -0.3;
    CHECK(RoundTrip(floor) == floor);
    CHECK(ParseError(R"({"cmd":"floor","raw_to_standing":[1,0,0,0,0,1,0,0,0,0,1,0],"play_space_offset":"x"})") ==
          "play_space_offset: expected a finite number or null");
}

TEST_CASE("request wire format matches the documented shape")
{
    Request d;
    d.command = Command::Dashboard;
    d.dashboard_open = true;
    CHECK(RequestToJson(d) == json{{"cmd", "dashboard"}, {"open", true}});

    Request r;
    CHECK(ParseRequest(R"({"cmd":"record","extra":[1,2]})", r));
    CHECK(r.command == Command::Record);
    CHECK_FALSE(r.id.has_value());

    CHECK(ParseRequest("{\"cmd\":\"cancel\",\"id\":7}\r", r)); // stray \r is whitespace
    CHECK(r.command == Command::Cancel);
    CHECK(r.id == 7);

    CHECK(ParseRequest(R"({"cmd":"status","id":null})", r));
    CHECK_FALSE(r.id.has_value());
}

TEST_CASE("malformed requests give a clean error")
{
    CHECK(ParseError("") == "empty message");
    CHECK(ParseError("   ") == "empty message");
    CHECK(ParseError("{\"cmd\":") == "not valid JSON");
    CHECK(ParseError("hello") == "not valid JSON");
    CHECK(ParseError("[1,2,3]") == "expected a JSON object");
    CHECK(ParseError("\"status\"") == "expected a JSON object");
    CHECK(ParseError("{}") == "missing \"cmd\"");
    CHECK(ParseError(R"({"cmd":5})") == "cmd: expected a string");
    CHECK(ParseError(R"({"cmd":"explode"})") == "unknown command \"explode\"");
    CHECK(ParseError(R"({"cmd":"STATUS"})") == "unknown command \"STATUS\"");
    CHECK(ParseError(R"({"cmd":"status","id":"x"})") == "id: expected an integer");
    CHECK(ParseError(R"({"cmd":"status","id":1.5})") == "id: expected an integer");

    CHECK(ParseError(R"({"cmd":"set_config"})") == "config: missing");
    CHECK(ParseError(R"({"cmd":"set_config","config":[1]})") == "config: expected an object");
    CHECK(ParseError(R"({"cmd":"dashboard"})") == "open: missing");
    CHECK(ParseError(R"({"cmd":"dashboard","open":1})") == "open: expected true or false");
    CHECK(ParseError(R"({"cmd":"floor"})") == "raw_to_standing: missing");
    CHECK(ParseError(R"({"cmd":"floor","raw_to_standing":[1,2,3]})") ==
          "raw_to_standing: expected an array of 12 numbers");
    CHECK(ParseError(R"({"cmd":"floor","raw_to_standing":{"a":1}})") ==
          "raw_to_standing: expected an array of 12 numbers");
    CHECK(ParseError(R"({"cmd":"floor","raw_to_standing":[1,0,0,0,0,1,0,0,0,0,1,"0"]})") ==
          "raw_to_standing: expected an array of 12 finite numbers");
    CHECK(ParseError(R"({"cmd":"floor","raw_to_standing":[1,0,0,0,0,1,0,0,0,0,1,1e999]})").size() > 0);

    // Binary garbage / invalid UTF-8 doesn't throw.
    const std::string garbage("\x01\xff\xfe{\"cmd\"\x00", 9);
    CHECK_FALSE(ParseError(garbage).empty());
    CHECK(ParseError("{\"cmd\":\"\xff\"}").size() > 0);

    // A failed parse leaves the output untouched.
    Request keep;
    keep.command = Command::Record;
    CHECK_FALSE(ParseRequest(R"({"cmd":"dashboard"})", keep));
    CHECK(keep.command == Command::Record);
}

TEST_CASE("status and response round-trip")
{
    Response r;
    r.ok = true;
    r.id = 3;
    r.status = SampleStatus();

    const std::string line = EncodeResponse(r);
    CHECK(line.find('\n') == line.size() - 1);
    Response back;
    std::string err;
    REQUIRE_MESSAGE(ParseResponse(line.substr(0, line.size() - 1), back, &err), err);
    CHECK(back == r);
    CHECK(back.status->snapshot.devices[2].serial == "SLIME-ELBOW-L");
    CHECK_FALSE(back.status->triggers.right.has_value());

    const json j = ResponseToJson(r);
    CHECK_FALSE(j.contains("error"));
    CHECK(j["status"]["state"] == "active");
    CHECK(j["status"]["snapshot"]["devices"][1]["device_class"] == "controller");
    CHECK(j["status"]["devices"][2]["in_snapshot"] == false);
    CHECK(j["status"]["triggers"]["right"].is_null());
    CHECK(j["status"]["config"]["auto_end"] == "timer");
    CHECK(j["status"]["overlay_should_quit"] == true);

    Response fail;
    fail.ok = false;
    fail.error = "no snapshot recorded";
    fail.status = Status{};
    REQUIRE(ParseResponse(EncodeResponse(fail), back, &err));
    CHECK(back == fail);

    Response bare;
    bare.ok = false;
    bare.error = "bad request: not valid JSON";
    REQUIRE(ParseResponse(EncodeResponse(bare), back, &err));
    CHECK(back == bare);
    CHECK_FALSE(back.status.has_value());
}

TEST_CASE("status from an older/newer driver: missing keys default, unknown ignored")
{
    Response r;
    std::string err;
    REQUIRE(ParseResponse(R"({"ok":true,"status":{"state":"armed","future_key":{"x":1}}})", r, &err));
    REQUIRE(r.status);
    CHECK(r.status->state == DriverState::Armed);
    CHECK(r.status->config == Config{});
    CHECK(r.status->devices.empty());
    CHECK_FALSE(r.status->snapshot.exists);
}

TEST_CASE("malformed responses give a clean error")
{
    auto fails = [](std::string_view line) {
        Response r;
        std::string err;
        CHECK_FALSE(ParseResponse(line, r, &err));
        CHECK_FALSE(err.empty());
        return err;
    };
    CHECK(fails("") == "empty message");
    CHECK(fails("nope") == "not valid JSON");
    CHECK(fails("{}") == "ok: expected true or false");
    CHECK(fails(R"({"ok":"yes"})") == "ok: expected true or false");
    CHECK(fails(R"({"ok":false,"error":3})") == "error: expected a string");
    CHECK(fails(R"({"ok":true,"status":5})") == "status: expected an object");
    CHECK(fails(R"({"ok":true,"status":{"state":"sleeping"}})") ==
          "status.state: expected idle, armed, active or recording");
    CHECK(fails(R"({"ok":true,"status":{"remaining_seconds":"1"}})") ==
          "status.remaining_seconds: expected a finite number");
    CHECK(fails(R"({"ok":true,"status":{"snapshot":[]}})") == "status.snapshot: expected an object");
    CHECK(fails(R"({"ok":true,"status":{"snapshot":{"devices":[{"serial":1}]}}})") ==
          "status.snapshot.devices[0].serial: expected a string");
    CHECK(fails(R"({"ok":true,"status":{"devices":[1]}})") == "status.devices[0]: expected an object");
    CHECK(fails(R"({"ok":true,"status":{"devices":{}}})") == "status.devices: expected an array");
    CHECK(fails(R"({"ok":true,"status":{"triggers":{"left":"high"}}})") ==
          "status.triggers.left: expected a finite number or null");
    CHECK(fails(R"({"ok":true,"status":{"config":{"timer_seconds":-1}}})").rfind("status.config:", 0) == 0);
}

TEST_CASE("encoding never throws on invalid UTF-8 and stays one line")
{
    Status s;
    s.devices.push_back({std::string("bad\xff serial\nwith newline"), 3, "", "", true, false});
    Response r;
    r.status = s;
    std::string line;
    CHECK_NOTHROW(line = EncodeResponse(r));
    CHECK(line.find('\n') == line.size() - 1);
    Response back;
    CHECK(ParseResponse(line, back));
    REQUIRE(back.status);
    CHECK(back.status->devices[0].serial.find("with newline") != std::string::npos);
}

TEST_CASE("LineReader splits, joins partial chunks and drops long lines")
{
    LineReader reader(16);
    std::string line;
    CHECK(reader.Next(line) == LineReader::Result::None);

    reader.Append("{\"a\":");
    CHECK(reader.Next(line) == LineReader::Result::None);
    CHECK(reader.PendingBytes() == 5);
    reader.Append("1}\r\n{\"b\":2}\n{\"c\"");
    REQUIRE(reader.Next(line) == LineReader::Result::Line);
    CHECK(line == "{\"a\":1}");
    REQUIRE(reader.Next(line) == LineReader::Result::Line);
    CHECK(line == "{\"b\":2}");
    CHECK(reader.Next(line) == LineReader::Result::None);
    reader.Append(":3}\n\n");
    REQUIRE(reader.Next(line) == LineReader::Result::Line);
    CHECK(line == "{\"c\":3}");
    REQUIRE(reader.Next(line) == LineReader::Result::Line);
    CHECK(line.empty());

    // 20 bytes > 16: dropped, reported once, stream continues.
    reader.Append("0123456789");
    reader.Append("0123456789");
    CHECK(reader.PendingBytes() == 0);
    reader.Append("more garbage");
    reader.Append("\nok\n");
    CHECK(reader.Next(line) == LineReader::Result::TooLong);
    REQUIRE(reader.Next(line) == LineReader::Result::Line);
    CHECK(line == "ok");
    CHECK(reader.Next(line) == LineReader::Result::None);

    // Exactly at the limit is fine.
    reader.Append(std::string(16, 'x') + "\n");
    REQUIRE(reader.Next(line) == LineReader::Result::Line);
    CHECK(line.size() == 16);

    reader.Append("partial");
    reader.Reset();
    CHECK(reader.PendingBytes() == 0);
    reader.Append("x\n");
    REQUIRE(reader.Next(line) == LineReader::Result::Line);
    CHECK(line == "x");
}
