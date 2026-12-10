#pragma once

// Connection to the driver (pipe client) on a background thread, so the
// render/event loop never blocks on IPC.
//
// Keeps one persistent connection (the driver serves up to 4 clients) and
// polls `status` at ~4 Hz; queued requests (Post) are sent first, in order,
// so "floor then arm" arrives as posted. While the driver is unreachable it
// retries about once per second. Every response's status becomes the latest
// status; a refused request becomes a notice ("arm refused: ...").

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "ipc_protocol.h"

namespace vrcr::overlay {

class DriverLink {
public:
    using Clock = std::chrono::steady_clock;

    struct State {
        bool connected = false;
        std::string error;                 // last connection error (when !connected)
        std::optional<ipc::Status> status; // latest status (may be stale when !connected)
        std::uint64_t generation = 0;      // +1 on every successful (re)connect
        std::string notice;                // last refusal / send failure
        Clock::time_point notice_at{};
    };

    DriverLink() = default;
    ~DriverLink() { Stop(); }
    DriverLink(const DriverLink&) = delete;
    DriverLink& operator=(const DriverLink&) = delete;

    // pipeName: empty = the driver's pipe (ipc::kPipeName).
    void Start(std::chrono::milliseconds pollInterval = std::chrono::milliseconds(250), std::wstring pipeName = {});
    void Stop();
    void Post(const ipc::Request& request);
    State Get() const;

private:
    void Run();

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<ipc::Request> queue_;
    State state_;
    bool stop_ = false;
    std::chrono::milliseconds pollInterval_{250};
    std::wstring pipeName_;
    std::thread thread_;
};

} // namespace vrcr::overlay
