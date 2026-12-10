#include "ipc_protocol.h"

#include <cmath>

#include "snapshot.h"

namespace vrcr {

using nlohmann::json;
using ipc::DeviceSummary;

namespace {

constexpr const char* kStateNames[] = {"idle", "armed", "active", "recording"};

constexpr const char* kCommandNames[] = {"status",    "arm",   "cancel",  "record",
                                         "set_config", "dashboard", "floor", "activate"};

void SetError(std::string* error, std::string text)
{
    if (error)
        *error = std::move(text);
}

// Reads optional keys of an object: a missing key keeps the current value,
// a present key of the wrong type is an error ("<path>.<key>: <problem>").
class Fields {
public:
    Fields(const json& obj, std::string path, std::string& error)
        : obj_(obj), path_(std::move(path)), error_(error)
    {
    }

    bool Ok() const { return error_.empty(); }

    const json* Find(const char* key) const
    {
        auto it = obj_.find(key);
        return it == obj_.end() ? nullptr : &*it;
    }

    void Fail(const char* key, const char* problem)
    {
        if (error_.empty())
            error_ = Name(key) + ": " + problem;
    }

    std::string Name(const char* key) const { return path_.empty() ? key : path_ + "." + key; }

    void Str(const char* key, std::string& out)
    {
        if (const json* v = Find(key)) {
            if (v->is_string())
                out = v->get<std::string>();
            else
                Fail(key, "expected a string");
        }
    }

    void StrList(const char* key, std::vector<std::string>& out)
    {
        if (const json* v = Find(key)) {
            std::vector<std::string> list;
            if (!v->is_array()) {
                Fail(key, "expected an array of strings");
                return;
            }
            for (const json& e : *v) {
                if (!e.is_string()) {
                    Fail(key, "expected an array of strings");
                    return;
                }
                list.push_back(e.get<std::string>());
            }
            out = std::move(list);
        }
    }

    void Bool(const char* key, bool& out)
    {
        if (const json* v = Find(key)) {
            if (v->is_boolean())
                out = v->get<bool>();
            else
                Fail(key, "expected true or false");
        }
    }

    void Number(const char* key, double& out)
    {
        if (const json* v = Find(key)) {
            if (v->is_number() && std::isfinite(v->get<double>()))
                out = v->get<double>();
            else
                Fail(key, "expected a finite number");
        }
    }

    void OptNumber(const char* key, std::optional<double>& out)
    {
        if (const json* v = Find(key)) {
            if (v->is_null())
                out.reset();
            else if (v->is_number() && std::isfinite(v->get<double>()))
                out = v->get<double>();
            else
                Fail(key, "expected a finite number or null");
        }
    }

    void Int(const char* key, int& out)
    {
        if (const json* v = Find(key)) {
            if (v->is_number_integer())
                out = v->get<int>();
            else
                Fail(key, "expected an integer");
        }
    }

    void Id(std::optional<long long>& out)
    {
        if (const json* v = Find("id")) {
            if (v->is_number_integer())
                out = v->get<long long>();
            else if (!v->is_null())
                Fail("id", "expected an integer");
        }
    }

private:
    const json& obj_;
    std::string path_;
    std::string& error_;
};

bool ParseObjectLine(std::string_view line, json& out, std::string* error)
{
    if (line.find_first_not_of(" \t\r\n") == std::string_view::npos) {
        SetError(error, "empty message");
        return false;
    }
    out = json::parse(line.begin(), line.end(), nullptr, /*allow_exceptions=*/false);
    if (out.is_discarded()) {
        SetError(error, "not valid JSON");
        return false;
    }
    if (!out.is_object()) {
        SetError(error, "expected a JSON object");
        return false;
    }
    return true;
}

bool DeviceSummaryFromJson(const json& j, const std::string& path, DeviceSummary& d, std::string& err)
{
    if (!j.is_object()) {
        err = path + ": expected an object";
        return false;
    }
    Fields f(j, path, err);
    f.Str("serial", d.serial);
    if (const json* c = f.Find("device_class")) {
        if (c->is_string())
            d.device_class = ParseDeviceClass(c->get<std::string>());
        else
            f.Fail("device_class", "expected a string");
    }
    f.Str("role", d.role);
    f.Str("model", d.model);
    f.Bool("connected", d.connected);
    f.Bool("in_snapshot", d.in_snapshot);
    return f.Ok();
}

void DeviceListFromJson(Fields& f, const char* key, std::vector<DeviceSummary>& out, std::string& err)
{
    const json* v = f.Find(key);
    if (!v)
        return;
    if (!v->is_array()) {
        f.Fail(key, "expected an array");
        return;
    }
    std::vector<DeviceSummary> list;
    for (std::size_t i = 0; i < v->size(); ++i) {
        DeviceSummary d;
        if (!DeviceSummaryFromJson((*v)[i], f.Name(key) + "[" + std::to_string(i) + "]", d, err))
            return;
        list.push_back(std::move(d));
    }
    out = std::move(list);
}

const json* SubObject(Fields& f, const char* key)
{
    const json* v = f.Find(key);
    if (v && !v->is_object()) {
        f.Fail(key, "expected an object");
        return nullptr;
    }
    return v;
}

json OptionalNumber(const std::optional<double>& v)
{
    return v ? json(*v) : json(nullptr);
}

} // namespace

const char* DriverStateName(DriverState s)
{
    const auto i = static_cast<std::size_t>(s);
    return i < std::size(kStateNames) ? kStateNames[i] : "idle";
}

bool ParseDriverState(std::string_view name, DriverState& out)
{
    for (std::size_t i = 0; i < std::size(kStateNames); ++i) {
        if (name == kStateNames[i]) {
            out = static_cast<DriverState>(i);
            return true;
        }
    }
    return false;
}

namespace ipc {

const char* CommandName(Command c)
{
    const auto i = static_cast<std::size_t>(c);
    return i < std::size(kCommandNames) ? kCommandNames[i] : "status";
}

bool ParseCommand(std::string_view name, Command& out)
{
    for (std::size_t i = 0; i < std::size(kCommandNames); ++i) {
        if (name == kCommandNames[i]) {
            out = static_cast<Command>(i);
            return true;
        }
    }
    return false;
}

bool IsDebugOnly(Command c)
{
    return c == Command::Activate;
}

// --- Requests ---

json RequestToJson(const Request& r)
{
    json j = {{"cmd", CommandName(r.command)}};
    if (r.id)
        j["id"] = *r.id;
    switch (r.command) {
    case Command::SetConfig:
        j["config"] = r.config.is_object() ? r.config : json::object();
        break;
    case Command::Dashboard:
        j["open"] = r.dashboard_open;
        break;
    case Command::Floor:
        j["raw_to_standing"] = r.raw_to_standing;
        if (r.play_space_offset)
            j["play_space_offset"] = *r.play_space_offset;
        break;
    default:
        break;
    }
    return j;
}

bool RequestFromJson(const json& j, Request& out, std::string* error)
{
    if (!j.is_object()) {
        SetError(error, "expected a JSON object");
        return false;
    }
    std::string err;
    Fields f(j, "", err);
    Request r;

    const json* cmd = f.Find("cmd");
    if (!cmd) {
        SetError(error, "missing \"cmd\"");
        return false;
    }
    if (!cmd->is_string()) {
        SetError(error, "cmd: expected a string");
        return false;
    }
    const std::string name = cmd->get<std::string>();
    if (!ParseCommand(name, r.command)) {
        SetError(error, "unknown command \"" + name + "\"");
        return false;
    }
    f.Id(r.id);

    switch (r.command) {
    case Command::SetConfig: {
        const json* c = f.Find("config");
        if (!c)
            f.Fail("config", "missing");
        else if (!c->is_object())
            f.Fail("config", "expected an object");
        else
            r.config = *c;
        break;
    }
    case Command::Dashboard:
        if (!f.Find("open"))
            f.Fail("open", "missing");
        f.Bool("open", r.dashboard_open);
        break;
    case Command::Floor: {
        const json* m = f.Find("raw_to_standing");
        if (!m) {
            f.Fail("raw_to_standing", "missing");
            break;
        }
        if (!m->is_array() || m->size() != 12) {
            f.Fail("raw_to_standing", "expected an array of 12 numbers");
            break;
        }
        for (std::size_t i = 0; i < 12; ++i) {
            const json& v = (*m)[i];
            if (!v.is_number() || !std::isfinite(v.get<double>())) {
                f.Fail("raw_to_standing", "expected an array of 12 finite numbers");
                break;
            }
            r.raw_to_standing[i] = v.get<double>();
        }
        f.OptNumber("play_space_offset", r.play_space_offset);
        break;
    }
    default:
        break;
    }

    if (!f.Ok()) {
        SetError(error, err);
        return false;
    }
    out = std::move(r);
    return true;
}

bool ParseRequest(std::string_view line, Request& out, std::string* error)
{
    json j;
    return ParseObjectLine(line, j, error) && RequestFromJson(j, out, error);
}

// --- Status ---

json DeviceSummaryToJson(const DeviceSummary& d)
{
    return {
        {"serial", d.serial},
        {"device_class", DeviceClassName(d.device_class)},
        {"role", d.role},
        {"model", d.model},
        {"connected", d.connected},
        {"in_snapshot", d.in_snapshot},
    };
}

json StatusToJson(const Status& s)
{
    json snapDevices = json::array();
    for (const DeviceSummary& d : s.snapshot.devices)
        snapDevices.push_back(DeviceSummaryToJson(d));
    json devices = json::array();
    for (const DeviceSummary& d : s.devices)
        devices.push_back(DeviceSummaryToJson(d));

    return {
        {"protocol_version", s.protocol_version},
        {"driver_version", s.driver_version},
        {"state", DriverStateName(s.state)},
        {"remaining_seconds", s.remaining_seconds},
        {"countdown_seconds", s.countdown_seconds},
        {"last_message", s.last_message},
        {"dashboard_open", s.dashboard_open},
        {"floor_known", s.floor_known},
        {"play_space_offset", OptionalNumber(s.play_space_offset)},
        {"floor_warning", s.floor_warning},
        {"snapshot",
         {
             {"exists", s.snapshot.exists},
             {"load_error", s.snapshot.load_error},
             {"recorded_at", s.snapshot.recorded_at},
             {"headset_height", s.snapshot.headset_height},
             {"heading_source", s.snapshot.heading_source},
             {"devices", std::move(snapDevices)},
         }},
        {"config", ConfigToJson(s.config)},
        {"hooks",
         {
             {"pose_hook", s.hooks.pose_hook},
             {"interface_version", s.hooks.interface_version},
             {"error", s.hooks.error},
             {"order", s.hooks.order},
             {"hooked_before", s.hooks.hooked_before},
             {"hooked_after", s.hooks.hooked_after},
             {"warning", s.hooks.warning},
         }},
        {"triggers",
         {
             {"available", s.triggers.available},
             {"reason", s.triggers.reason},
             {"left", OptionalNumber(s.triggers.left)},
             {"right", OptionalNumber(s.triggers.right)},
         }},
        {"devices", std::move(devices)},
        {"debug_commands", s.debug_commands},
        {"overlay_should_quit", s.overlay_should_quit},
    };
}

bool StatusFromJson(const json& j, Status& out, std::string* error)
{
    if (!j.is_object()) {
        SetError(error, "status: expected an object");
        return false;
    }
    std::string err;
    Status s;
    Fields f(j, "status", err);

    f.Int("protocol_version", s.protocol_version);
    f.Str("driver_version", s.driver_version);
    if (const json* st = f.Find("state")) {
        if (!st->is_string() || !ParseDriverState(st->get<std::string>(), s.state))
            f.Fail("state", "expected idle, armed, active or recording");
    }
    f.Number("remaining_seconds", s.remaining_seconds);
    f.Number("countdown_seconds", s.countdown_seconds);
    f.Str("last_message", s.last_message);
    f.Bool("dashboard_open", s.dashboard_open);
    f.Bool("floor_known", s.floor_known);
    f.OptNumber("play_space_offset", s.play_space_offset);
    f.Str("floor_warning", s.floor_warning);

    if (const json* snap = SubObject(f, "snapshot"); snap && f.Ok()) {
        Fields g(*snap, "status.snapshot", err);
        g.Bool("exists", s.snapshot.exists);
        g.Str("load_error", s.snapshot.load_error);
        g.Str("recorded_at", s.snapshot.recorded_at);
        g.Number("headset_height", s.snapshot.headset_height);
        g.Str("heading_source", s.snapshot.heading_source);
        if (g.Ok())
            DeviceListFromJson(g, "devices", s.snapshot.devices, err);
    }
    if (const json* cfg = SubObject(f, "config"); cfg && f.Ok()) {
        std::string cfgErr;
        if (!ApplyConfigJson(*cfg, s.config, &cfgErr))
            f.Fail("config", cfgErr.empty() ? "invalid" : cfgErr.c_str());
    }
    if (const json* h = SubObject(f, "hooks"); h && f.Ok()) {
        Fields g(*h, "status.hooks", err);
        g.Bool("pose_hook", s.hooks.pose_hook);
        g.Str("interface_version", s.hooks.interface_version);
        g.Str("error", s.hooks.error);
        g.Str("order", s.hooks.order);
        g.StrList("hooked_before", s.hooks.hooked_before);
        g.StrList("hooked_after", s.hooks.hooked_after);
        g.Str("warning", s.hooks.warning);
    }
    if (const json* t = SubObject(f, "triggers"); t && f.Ok()) {
        Fields g(*t, "status.triggers", err);
        g.Bool("available", s.triggers.available);
        g.Str("reason", s.triggers.reason);
        g.OptNumber("left", s.triggers.left);
        g.OptNumber("right", s.triggers.right);
    }
    if (f.Ok())
        DeviceListFromJson(f, "devices", s.devices, err);
    f.Bool("debug_commands", s.debug_commands);
    f.Bool("overlay_should_quit", s.overlay_should_quit);

    if (!f.Ok()) {
        SetError(error, err);
        return false;
    }
    out = std::move(s);
    return true;
}

// --- Responses ---

json ResponseToJson(const Response& r)
{
    json j = {{"ok", r.ok}};
    if (r.id)
        j["id"] = *r.id;
    if (!r.ok)
        j["error"] = r.error;
    if (r.status)
        j["status"] = StatusToJson(*r.status);
    return j;
}

bool ResponseFromJson(const json& j, Response& out, std::string* error)
{
    if (!j.is_object()) {
        SetError(error, "expected a JSON object");
        return false;
    }
    std::string err;
    Fields f(j, "", err);
    Response r;

    const json* ok = f.Find("ok");
    if (!ok || !ok->is_boolean()) {
        SetError(error, "ok: expected true or false");
        return false;
    }
    r.ok = ok->get<bool>();
    f.Id(r.id);
    f.Str("error", r.error);
    if (!f.Ok()) {
        SetError(error, err);
        return false;
    }
    if (const json* st = f.Find("status"); st && !st->is_null()) {
        Status s;
        if (!StatusFromJson(*st, s, error))
            return false;
        r.status = std::move(s);
    }
    out = std::move(r);
    return true;
}

bool ParseResponse(std::string_view line, Response& out, std::string* error)
{
    json j;
    return ParseObjectLine(line, j, error) && ResponseFromJson(j, out, error);
}

// --- Framing ---

std::string EncodeLine(const json& j)
{
    std::string s = j.dump(-1, ' ', false, json::error_handler_t::replace);
    s.push_back('\n');
    return s;
}

void LineReader::Append(std::string_view data)
{
    while (!data.empty()) {
        const std::size_t nl = data.find('\n');
        const std::string_view chunk = data.substr(0, nl);
        if (!discarding_) {
            if (partial_.size() + chunk.size() > max_) {
                discarding_ = true;
                partial_.clear();
                partial_.shrink_to_fit();
            } else {
                partial_.append(chunk);
            }
        }
        if (nl == std::string_view::npos)
            return;
        data.remove_prefix(nl + 1);

        Item item;
        if (discarding_) {
            item.too_long = true;
            discarding_ = false;
        } else {
            if (!partial_.empty() && partial_.back() == '\r')
                partial_.pop_back();
            item.line = std::move(partial_);
            partial_.clear();
        }
        ready_.push_back(std::move(item));
    }
}

LineReader::Result LineReader::Next(std::string& line)
{
    if (ready_.empty())
        return Result::None;
    Item item = std::move(ready_.front());
    ready_.pop_front();
    if (item.too_long) {
        line.clear();
        return Result::TooLong;
    }
    line = std::move(item.line);
    return Result::Line;
}

void LineReader::Reset()
{
    partial_.clear();
    discarding_ = false;
    ready_.clear();
}

} // namespace ipc
} // namespace vrcr
