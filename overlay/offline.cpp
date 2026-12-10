// Offline mode: renders the dashboard page with a fake status into a PNG,
// without SteamVR or the driver. For reviewing UI states and for testing the
// ImGui rendering and input path (--test-click) on a machine without VR.

#include <windows.h>

#include <imgui.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <thread>

#include "config.h"
#include "driver_link.h"
#include "input.h"
#include "log.h"
#include "options.h"
#include "renderer_d3d11.h"
#include "ui.h"

namespace vrcr::overlay {

using nlohmann::json;

namespace {

std::time_t ParseNow(const json& j)
{
    if (j.is_number())
        return static_cast<std::time_t>(j.get<double>());
    if (j.is_string()) {
        std::tm tm{};
        if (std::sscanf(j.get<std::string>().c_str(), "%d-%d-%dT%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                        &tm.tm_hour, &tm.tm_min, &tm.tm_sec) == 6) {
            tm.tm_year -= 1900;
            tm.tm_mon -= 1;
            return _mkgmtime(&tm);
        }
    }
    return std::time(nullptr);
}

// Reads a fake-status file. {"base": "other.json", ...} starts from that file
// (relative to this one) and applies the rest as a JSON merge patch (RFC 7386).
bool ReadFakeJson(const std::filesystem::path& path, json& out, std::string& error, int depth)
{
    std::string text;
    if (depth > 8 || !ReadTextFile(path, text)) {
        error = "can't read " + PathText(path);
        return false;
    }
    json j = json::parse(text, nullptr, false);
    if (!j.is_object()) {
        error = PathText(path) + ": not a JSON object";
        return false;
    }
    if (j.contains("base") && j["base"].is_string()) {
        json base;
        if (!ReadFakeJson(path.parent_path() / Utf8Path(j["base"].get<std::string>()), base, error, depth + 1))
            return false;
        j.erase("base");
        base.merge_patch(j);
        j = std::move(base);
    }
    out = std::move(j);
    return true;
}

bool LoadFake(const std::string& path, UiInput& in, std::string& error)
{
    in.driver_connected = true;
    in.now = std::time(nullptr);
    if (path.empty()) {
        in.status = ipc::Status{};
        return true;
    }
    json j;
    if (!ReadFakeJson(Utf8Path(path), j, error, 0))
        return false;
    const json* statusJson = &j;
    const bool wrapped = j.contains("status") || j.contains("connected") || j.contains("link_error") ||
                         j.contains("notice") || j.contains("now") || j.contains("tracker_roles");
    if (wrapped) {
        static const json kNull;
        statusJson = j.contains("status") ? &j["status"] : &kNull;
        in.driver_connected = j.value("connected", true);
        in.link_error = j.value("link_error", std::string());
        in.notice = j.value("notice", std::string());
        if (j.contains("now"))
            in.now = ParseNow(j["now"]);
        if (j.contains("tracker_roles") && j["tracker_roles"].is_object()) {
            for (const auto& [serial, role] : j["tracker_roles"].items()) {
                if (role.is_string())
                    in.tracker_roles[serial] = role.get<std::string>();
            }
        }
    }
    if (statusJson->is_null()) {
        in.status.reset();
        return true;
    }
    ipc::Status s;
    std::string err;
    if (!ipc::StatusFromJson(*statusJson, s, &err)) {
        error = path + ": " + err;
        return false;
    }
    in.status = s;
    return true;
}

bool WriteFile(const std::string& path, const std::string& text)
{
    std::ofstream f(Utf8Path(path), std::ios::binary);
    f << text;
    return static_cast<bool>(f);
}

} // namespace

int RunOffline(const Options& opts)
{
    Renderer renderer;
    std::string err;
    if (!renderer.Init(-1, kTextureWidth, kTextureHeight, &err)) {
        Log("renderer: " + err);
        return 3;
    }
    Log("renderer: " + renderer.AdapterName());

    if (opts.test_image) {
        renderer.RenderTestPattern();
        if (!renderer.SavePng(Utf8Path(opts.render_png), &err)) {
            Log("png: " + err);
            return 3;
        }
        Log("wrote test image " + opts.render_png);
        return 0;
    }

    UiInput in;
    DriverLink link;
    const bool live = !opts.live_pipe.empty();
    if (live) {
        const int n = MultiByteToWideChar(CP_UTF8, 0, opts.live_pipe.c_str(), -1, nullptr, 0);
        std::wstring pipe(static_cast<std::size_t>(n > 0 ? n - 1 : 0), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, opts.live_pipe.c_str(), -1, pipe.data(), n);
        link.Start(std::chrono::milliseconds(250), pipe);
        in.now = std::time(nullptr);
    } else if (!LoadFake(opts.fake_status, in, err)) {
        Log("fake status: " + err);
        return 1;
    }
    // Live: the latest link state, as the VR loop shows it.
    auto refresh = [&] {
        if (!live)
            return;
        const DriverLink::State s = link.Get();
        in.driver_connected = s.connected;
        in.link_error = s.error;
        in.status = s.status;
        in.notice = s.notice;
    };
    auto waitLive = [&](int ms) {
        if (live)
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    };

    Ui ui;
    std::string warning;
    if (!ui.Setup(&warning))
        Log("fonts: " + warning);

    TestClicker clicker;
    for (const auto& c : opts.test_clicks)
        clicker.Add(c);

    const float clear[4] = {0, 0, 0, 1};
    std::string actionLines;
    auto frame = [&] {
        refresh();
        renderer.BeginFrame(1.0f / 30.0f);
        std::vector<UiAction> actions;
        ui.Draw(in, actions);
        renderer.EndFrame(clear);
        for (const auto& a : actions) {
            const std::string line = ipc::RequestToJson(ToRequest(a)).dump();
            Log("action: " + line);
            actionLines += line + "\n";
            if (live)
                link.Post(ToRequest(a));
        }
    };

    // Live: give the link time to connect and get a status.
    for (int i = 0; i < 30 && live && !link.Get().status; ++i)
        waitLive(100);
    // Warm-up frames: fonts are baked and the layout settles.
    for (int i = 0; i < 3; ++i)
        frame();
    int guard = 0;
    while (clicker.Busy() && ++guard < 10000) {
        clicker.Pump([&](const std::string& spec, float& x, float& y) {
            return ParseClickPoint(spec, x, y) || ui.FindWidget(spec, x, y);
        },
                     static_cast<float>(kTextureHeight), [](const std::string& l) { Log(l); });
        frame();
        waitLive(30);
    }
    waitLive(1000); // live: responses and a fresh status
    // Pointer away (no hover highlight in the picture), then the final frames.
    const vr::VREvent_t leave = [] {
        vr::VREvent_t e{};
        e.eventType = vr::VREvent_MouseLeave;
        return e;
    }();
    FeedOverlayEvent(leave, static_cast<float>(kTextureHeight));
    frame();
    frame();

    link.Stop();
    if (!renderer.SavePng(Utf8Path(opts.render_png), &err)) {
        Log("png: " + err);
        return 3;
    }
    Log("wrote " + opts.render_png);
    if (!opts.actions_out.empty() && !WriteFile(opts.actions_out, actionLines)) {
        Log("can't write " + opts.actions_out);
        return 3;
    }
    if (!opts.layout_json.empty() && !WriteFile(opts.layout_json, ui.LayoutJson().dump(2) + "\n")) {
        Log("can't write " + opts.layout_json);
        return 3;
    }
    return 0;
}

} // namespace vrcr::overlay
