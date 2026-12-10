// IpcServer + IpcClient in-process: a real named pipe with a unique name per
// test, and a "frame" thread that drains the queue like RunFrame does.
#include <doctest/doctest.h>

#include <windows.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ipc_client.h"
#include "ipc_server.h"

using namespace vrcr;
using namespace vrcr::ipc;
using Clock = std::chrono::steady_clock;

namespace {

std::wstring UniquePipeName()
{
    static std::atomic<int> counter{0};
    return L"\\\\.\\pipe\\VRChatRecalibratorUnitTest-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
           std::to_wstring(++counter);
}

// Handler state, touched only by the frame thread (+ reads after join).
struct FakeDriver {
    std::mutex mutex;
    std::vector<Request> seen;
    DriverState state = DriverState::Idle;
    bool throw_next = false;

    Response Handle(const Request& r)
    {
        std::lock_guard<std::mutex> lock(mutex);
        seen.push_back(r);
        if (throw_next) {
            throw_next = false;
            throw std::runtime_error("boom");
        }
        Response resp;
        switch (r.command) {
        case Command::Arm:
            if (state != DriverState::Idle) {
                resp.ok = false;
                resp.error = "not idle";
            } else {
                state = DriverState::Armed;
            }
            break;
        case Command::Cancel:
            state = DriverState::Idle;
            break;
        default:
            break;
        }
        Status s;
        s.state = state;
        s.driver_version = "test";
        resp.status = s;
        return resp;
    }
};

// Calls ProcessPending every millisecond, like RunFrame.
class FrameLoop {
public:
    FrameLoop(IpcServer& server, FakeDriver& driver) : server_(server), driver_(driver)
    {
        thread_ = std::thread([this] {
            while (!stop_) {
                server_.ProcessPending([this](const Request& r) { return driver_.Handle(r); });
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }
    ~FrameLoop() { Stop(); }
    void Stop()
    {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
    }

private:
    IpcServer& server_;
    FakeDriver& driver_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

IpcServer::Options ServerOptions(const std::wstring& name)
{
    IpcServer::Options o;
    o.pipe_name = name;
    o.response_timeout_ms = 2000;
    return o;
}

IpcClient::Options ClientOptions(const std::wstring& name, DWORD connectMs = 2000, DWORD ioMs = 3000)
{
    IpcClient::Options o;
    o.pipe_name = name;
    o.connect_timeout_ms = connectMs;
    o.io_timeout_ms = ioMs;
    return o;
}

Response MustSend(IpcClient& c, const Request& r)
{
    Response resp;
    std::string err;
    REQUIRE_MESSAGE(c.Send(r, resp, &err), err);
    return resp;
}

Request Cmd(Command c, std::optional<long long> id = std::nullopt)
{
    Request r;
    r.command = c;
    r.id = id;
    return r;
}

bool WaitFor(const std::function<bool()>& cond, int ms = 2000)
{
    const auto end = Clock::now() + std::chrono::milliseconds(ms);
    while (Clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return cond();
}

double SecondsSince(Clock::time_point t)
{
    return std::chrono::duration<double>(Clock::now() - t).count();
}

} // namespace

TEST_CASE("ipc server: round trips requests in order and echoes ids")
{
    const std::wstring name = UniquePipeName();
    IpcServer server;
    std::string err;
    REQUIRE_MESSAGE(server.Start(ServerOptions(name), &err), err);
    CHECK(server.Running());
    FakeDriver driver;
    FrameLoop loop(server, driver);

    IpcClient client(ClientOptions(name));
    Response r = MustSend(client, Cmd(Command::Status, 1));
    CHECK(r.ok);
    CHECK(r.id == 1);
    REQUIRE(r.status.has_value());
    CHECK(r.status->state == DriverState::Idle);
    CHECK(r.status->driver_version == "test");
    CHECK(WaitFor([&] { return server.ClientConnected(); }));

    r = MustSend(client, Cmd(Command::Arm, 2));
    CHECK(r.ok);
    CHECK(r.id == 2);
    CHECK(r.status->state == DriverState::Armed);

    r = MustSend(client, Cmd(Command::Arm)); // refused by the handler
    CHECK_FALSE(r.ok);
    CHECK(r.error == "not idle");
    CHECK_FALSE(r.id.has_value());

    Request floor = Cmd(Command::Floor, 3);
    for (int i = 0; i < 12; ++i) floor.raw_to_standing[i] = i * 0.5;
    Request cfg = Cmd(Command::SetConfig, 4);
    cfg.config = {{"timer_seconds", 15}};
    Request dash = Cmd(Command::Dashboard, 5);
    dash.dashboard_open = true;
    CHECK(MustSend(client, floor).ok);
    CHECK(MustSend(client, cfg).ok);
    CHECK(MustSend(client, dash).ok);
    r = MustSend(client, Cmd(Command::Cancel, 6));
    CHECK(r.status->state == DriverState::Idle);

    loop.Stop();
    std::lock_guard<std::mutex> lock(driver.mutex);
    REQUIRE(driver.seen.size() == 7);
    CHECK(driver.seen[3] == floor);
    CHECK(driver.seen[4] == cfg);
    CHECK(driver.seen[5] == dash);
    CHECK(driver.seen[6].command == Command::Cancel);
}

TEST_CASE("ipc server: serves the next client after a disconnect (max_clients = 1)")
{
    const std::wstring name = UniquePipeName();
    IpcServer server;
    auto opts = ServerOptions(name);
    opts.max_clients = 1;
    REQUIRE(server.Start(opts));
    FakeDriver driver;
    FrameLoop loop(server, driver);

    IpcClient a(ClientOptions(name));
    CHECK(MustSend(a, Cmd(Command::Status)).ok);

    // A second client can't get in while `a` is connected.
    IpcClient b(ClientOptions(name, 300));
    std::string err;
    const auto t0 = Clock::now();
    CHECK_FALSE(b.Connect(&err));
    CHECK(err.find("busy") != std::string::npos);
    CHECK(SecondsSince(t0) < 2.0);

    // ... but as soon as `a` leaves.
    a.Disconnect();
    b.SetOptions(ClientOptions(name, 2000));
    CHECK(MustSend(b, Cmd(Command::Status, 7)).id == 7);
    b.Disconnect();

    // Many reconnects in a row.
    for (int i = 0; i < 20; ++i) {
        IpcClient c(ClientOptions(name));
        CHECK(MustSend(c, Cmd(Command::Status, i)).id == i);
    }
    // `a` reconnects transparently.
    CHECK(MustSend(a, Cmd(Command::Status, 99)).id == 99);
}

TEST_CASE("ipc server: two clients connected at the same time, interleaved requests")
{
    const std::wstring name = UniquePipeName();
    IpcServer server;
    auto opts = ServerOptions(name);
    opts.max_clients = 2;
    REQUIRE(server.Start(opts));
    FakeDriver driver;
    FrameLoop loop(server, driver);

    // `overlay` keeps its connection open while `cli` comes and goes.
    IpcClient overlay(ClientOptions(name));
    IpcClient cli(ClientOptions(name));
    CHECK(MustSend(overlay, Cmd(Command::Status, 1)).id == 1);
    CHECK(MustSend(cli, Cmd(Command::Arm, 2)).status->state == DriverState::Armed);
    CHECK(WaitFor([&] { return server.ConnectedClients() == 2; }));
    CHECK(MustSend(overlay, Cmd(Command::Status, 3)).status->state == DriverState::Armed);
    CHECK(MustSend(cli, Cmd(Command::Cancel, 4)).id == 4);
    CHECK(MustSend(overlay, Cmd(Command::Status, 5)).status->state == DriverState::Idle);

    // Both instances in use: a third client is busy until one leaves.
    IpcClient third(ClientOptions(name, 300));
    std::string err;
    CHECK_FALSE(third.Connect(&err));
    CHECK(err.find("busy") != std::string::npos);
    cli.Disconnect();
    third.SetOptions(ClientOptions(name, 2000));
    CHECK(MustSend(third, Cmd(Command::Status, 6)).id == 6);
    CHECK(MustSend(overlay, Cmd(Command::Status, 7)).id == 7);

    // Concurrent senders on two threads, many requests each.
    std::atomic<int> bad{0};
    auto sender = [&](IpcClient& c, long long base) {
        for (long long i = 0; i < 50; ++i) {
            Response r;
            std::string e;
            if (!c.Send(Cmd(Command::Status, base + i), r, &e) || r.id != base + i) ++bad;
        }
    };
    std::thread t1(sender, std::ref(overlay), 1000);
    std::thread t2(sender, std::ref(third), 2000);
    t1.join();
    t2.join();
    CHECK(bad == 0);
}

TEST_CASE("ipc server: drops idle clients; the client resends on a dead kept-open connection")
{
    const std::wstring name = UniquePipeName();
    IpcServer server;
    auto opts = ServerOptions(name);
    opts.idle_timeout_ms = 150;
    REQUIRE(server.Start(opts));
    FakeDriver driver;
    FrameLoop loop(server, driver);

    IpcClient client(ClientOptions(name));
    CHECK(MustSend(client, Cmd(Command::Status, 1)).ok);
    CHECK(WaitFor([&] { return !server.ClientConnected(); }));
    CHECK(client.IsConnected()); // client hasn't noticed yet
    CHECK(MustSend(client, Cmd(Command::Status, 2)).id == 2);
}

TEST_CASE("ipc server: malformed, unknown and over-long lines get an error with status")
{
    const std::wstring name = UniquePipeName();
    IpcServer server;
    REQUIRE(server.Start(ServerOptions(name)));
    FakeDriver driver;
    FrameLoop loop(server, driver);
    IpcClient client(ClientOptions(name));

    const auto expectError = [&](std::string_view line, const char* contains) {
        std::string reply, err;
        REQUIRE_MESSAGE(client.SendLine(line, reply, &err), err);
        Response r;
        REQUIRE_MESSAGE(ParseResponse(reply, r, &err), err);
        CHECK_FALSE(r.ok);
        CHECK_MESSAGE(r.error.find(contains) != std::string::npos, r.error);
        CHECK(r.status.has_value());
        return r;
    };

    expectError("not json", "bad request");
    expectError("[1,2]", "bad request");
    expectError("", "bad request");
    CHECK(expectError(R"({"cmd":"explode","id":5})", "bad request").id == 5);
    CHECK(expectError(R"({"cmd":"floor","raw_to_standing":[1,2],"id":6})", "bad request").id == 6);
    expectError(std::string(kMaxLineBytes + 100, 'x'), "too long");

    // The connection is still usable, and refused lines never reached the
    // handler as their original command.
    CHECK(MustSend(client, Cmd(Command::Arm, 8)).ok);
    std::lock_guard<std::mutex> lock(driver.mutex);
    for (std::size_t i = 0; i + 1 < driver.seen.size(); ++i) {
        CHECK(driver.seen[i].command == Command::Status);
    }
    CHECK(driver.seen.back().command == Command::Arm);
}

TEST_CASE("ipc server: debug-only commands follow kDebugCommandsEnabled")
{
    const std::wstring name = UniquePipeName();
    IpcServer server;
    REQUIRE(server.Start(ServerOptions(name)));
    FakeDriver driver;
    FrameLoop loop(server, driver);
    IpcClient client(ClientOptions(name));

    const Response r = MustSend(client, Cmd(Command::Activate, 3));
    CHECK(r.id == 3);
    std::lock_guard<std::mutex> lock(driver.mutex);
    if (kDebugCommandsEnabled) {
        CHECK(r.ok);
        CHECK(driver.seen.back().command == Command::Activate);
    } else {
        CHECK_FALSE(r.ok);
        CHECK(r.error.find("debug builds") != std::string::npos);
        CHECK(driver.seen.back().command == Command::Status);
    }
}

TEST_CASE("ipc server: handler exceptions become errors")
{
    const std::wstring name = UniquePipeName();
    IpcServer server;
    REQUIRE(server.Start(ServerOptions(name)));
    FakeDriver driver;
    driver.throw_next = true;
    FrameLoop loop(server, driver);
    IpcClient client(ClientOptions(name));

    Response r = MustSend(client, Cmd(Command::Status, 1));
    CHECK_FALSE(r.ok);
    CHECK(r.error.find("boom") != std::string::npos);
    CHECK(r.id == 1);
    CHECK(MustSend(client, Cmd(Command::Status)).ok);
}

TEST_CASE("ipc server: times out when RunFrame doesn't drain, and withdraws the request")
{
    const std::wstring name = UniquePipeName();
    IpcServer server;
    auto opts = ServerOptions(name);
    opts.response_timeout_ms = 200;
    REQUIRE(server.Start(opts));
    IpcClient client(ClientOptions(name));

    const auto t0 = Clock::now();
    Response r = MustSend(client, Cmd(Command::Arm, 4));
    CHECK(SecondsSince(t0) < 1.5);
    CHECK_FALSE(r.ok);
    CHECK(r.id == 4);
    CHECK(r.error.find("timeout") != std::string::npos);

    FakeDriver driver;
    CHECK(server.ProcessPending([&](const Request& q) { return driver.Handle(q); }) == 0);
    CHECK(driver.seen.empty());

    // Later requests work once frames run.
    FrameLoop loop(server, driver);
    CHECK(MustSend(client, Cmd(Command::Status, 5)).id == 5);
}

TEST_CASE("ipc server: stops promptly with a connected client and with a request waiting")
{
    const std::wstring name = UniquePipeName();

    SUBCASE("idle client connected")
    {
        IpcServer server;
        REQUIRE(server.Start(ServerOptions(name)));
        FakeDriver driver;
        FrameLoop loop(server, driver);
        IpcClient client(ClientOptions(name, 300));
        CHECK(MustSend(client, Cmd(Command::Status)).ok);
        REQUIRE(WaitFor([&] { return server.ClientConnected(); }));

        const auto t0 = Clock::now();
        server.Stop();
        CHECK(SecondsSince(t0) < 1.0);
        CHECK_FALSE(server.Running());
        CHECK_FALSE(server.ClientConnected());
        Response r;
        std::string err;
        CHECK_FALSE(client.Send(Cmd(Command::Status), r, &err));
        server.Stop(); // idempotent
    }

    SUBCASE("request waiting for RunFrame")
    {
        IpcServer server;
        auto opts = ServerOptions(name);
        opts.response_timeout_ms = 30000;
        REQUIRE(server.Start(opts));
        std::atomic<bool> sent{false}, failed{false};
        std::thread t([&] {
            IpcClient client(ClientOptions(name, 2000, 10000));
            Response r;
            std::string err;
            sent = true;
            failed = !client.Send(Cmd(Command::Status), r, &err);
        });
        REQUIRE(WaitFor([&] { return sent.load() && server.ClientConnected(); }));
        std::this_thread::sleep_for(std::chrono::milliseconds(100)); // request queued

        const auto t0 = Clock::now();
        server.Stop();
        CHECK(SecondsSince(t0) < 1.0);
        t.join();
        CHECK(failed);
        CHECK(server.ProcessPending([](const Request&) { return Response{}; }) == 0);
    }

    SUBCASE("no client ever connected; restart on the same name")
    {
        IpcServer server;
        REQUIRE(server.Start(ServerOptions(name)));
        const auto t0 = Clock::now();
        server.Stop();
        CHECK(SecondsSince(t0) < 1.0);
        std::string err;
        REQUIRE_MESSAGE(server.Start(ServerOptions(name), &err), err);
        FakeDriver driver;
        FrameLoop loop(server, driver);
        IpcClient client(ClientOptions(name));
        CHECK(MustSend(client, Cmd(Command::Status)).ok);
    }
}

TEST_CASE("ipc server: a second server on the same name is refused")
{
    const std::wstring name = UniquePipeName();
    IpcServer a, b;
    REQUIRE(a.Start(ServerOptions(name)));
    std::string err;
    CHECK_FALSE(b.Start(ServerOptions(name), &err));
    CHECK_FALSE(err.empty());
    CHECK_FALSE(b.Running());
    CHECK_FALSE(a.Start(ServerOptions(UniquePipeName()), &err)); // already running
}

TEST_CASE("ipc client: connect fails within the timeout when there is no server")
{
    IpcClient client(ClientOptions(UniquePipeName(), 300));
    std::string err;
    const auto t0 = Clock::now();
    Response r;
    CHECK_FALSE(client.Send(Cmd(Command::Status), r, &err));
    CHECK(SecondsSince(t0) >= 0.25);
    CHECK(SecondsSince(t0) < 2.0);
    CHECK(err.find("does not exist") != std::string::npos);
}

TEST_CASE("ipc client: connects to a server that starts later")
{
    const std::wstring name = UniquePipeName();
    IpcServer server;
    FakeDriver driver;
    std::thread starter([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        server.Start(ServerOptions(name));
    });
    IpcClient client(ClientOptions(name, 3000));
    std::string err;
    const bool connected = client.Connect(&err);
    starter.join();
    REQUIRE_MESSAGE(connected, err);
    FrameLoop loop(server, driver);
    CHECK(MustSend(client, Cmd(Command::Status)).ok);
}
