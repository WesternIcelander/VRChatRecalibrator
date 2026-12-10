#include "driver_link.h"

#include "ipc_client.h"
#include "log.h"

namespace vrcr::overlay {

void DriverLink::Start(std::chrono::milliseconds pollInterval, std::wstring pipeName)
{
    Stop();
    pollInterval_ = pollInterval;
    pipeName_ = std::move(pipeName);
    stop_ = false;
    thread_ = std::thread([this] { Run(); });
}

void DriverLink::Stop()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable())
        thread_.join();
}

void DriverLink::Post(const ipc::Request& request)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push_back(request);
    }
    cv_.notify_all();
}

DriverLink::State DriverLink::Get() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

void DriverLink::Run()
{
    ipc::IpcClient::Options opts;
    opts.connect_timeout_ms = 500;
    opts.io_timeout_ms = 2000;
    if (!pipeName_.empty())
        opts.pipe_name = pipeName_;
    ipc::IpcClient client(opts);

    const auto retryInterval = std::chrono::milliseconds(1000);
    Clock::time_point nextPoll = Clock::now();
    std::string lastLoggedError;

    std::unique_lock<std::mutex> lock(mutex_);
    while (!stop_) {
        cv_.wait_until(lock, nextPoll, [&] { return stop_ || !queue_.empty() || Clock::now() >= nextPoll; });
        if (stop_)
            break;

        ipc::Request req;
        const bool queued = !queue_.empty();
        if (queued) {
            req = queue_.front();
            queue_.pop_front();
        } else {
            req.command = ipc::Command::Status;
        }
        lock.unlock();

        ipc::Response resp;
        std::string err;
        const bool sent = client.Send(req, resp, &err);
        const char* cmd = ipc::CommandName(req.command);

        lock.lock();
        const Clock::time_point now = Clock::now();
        if (!sent) {
            if (state_.connected || err != lastLoggedError) {
                Log(std::string(state_.connected ? "driver connection lost: " : "driver not reachable: ") + err);
                lastLoggedError = err;
            }
            state_.connected = false;
            state_.error = err;
            if (queued) {
                state_.notice = std::string("Couldn't send ") + cmd + " to the driver: " + err;
                state_.notice_at = now;
                Log(state_.notice);
            }
            nextPoll = now + retryInterval;
            continue;
        }
        if (!state_.connected) {
            ++state_.generation;
            Log("driver connected" + (resp.status ? " (driver " + resp.status->driver_version + ")" : std::string()));
            lastLoggedError.clear();
        }
        state_.connected = true;
        state_.error.clear();
        if (resp.status)
            state_.status = std::move(*resp.status);
        if (queued) {
            if (resp.ok) {
                if (req.command != ipc::Command::Floor && req.command != ipc::Command::Dashboard)
                    Log(std::string("sent ") + cmd + ": ok");
            } else {
                state_.notice = std::string(cmd) + " refused: " + resp.error;
                state_.notice_at = now;
                Log(state_.notice);
            }
        } else {
            nextPoll = now + pollInterval_;
        }
    }
}

} // namespace vrcr::overlay
