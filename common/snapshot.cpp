#include "snapshot.h"

#include <chrono>
#include <cmath>
#include <ctime>
#include <iterator>
#include <set>

namespace fs = std::filesystem;
using nlohmann::json;

namespace vrcr {

namespace {

constexpr const char* kDeviceClassNames[] = {
    "invalid", "hmd", "controller", "tracker", "tracking_reference", "display_redirect",
};
constexpr int kDeviceClassCount = static_cast<int>(std::size(kDeviceClassNames));

void SetText(std::string* dst, const std::string& text)
{
    if (dst)
        *dst = text;
}

template <size_t N>
bool ReadFiniteArray(const json& j, const char* key, double (&out)[N])
{
    const auto it = j.find(key);
    if (it == j.end() || !it->is_array() || it->size() != N)
        return false;
    for (size_t i = 0; i < N; ++i) {
        const json& v = (*it)[i];
        if (!v.is_number())
            return false;
        out[i] = v.get<double>();
        if (!std::isfinite(out[i]))
            return false;
    }
    return true;
}

bool OptionalString(const json& j, const char* key, std::string& out)
{
    const auto it = j.find(key);
    if (it == j.end() || it->is_null())
        return true;
    if (!it->is_string())
        return false;
    out = it->get<std::string>();
    return true;
}

} // namespace

const char* DeviceClassName(int deviceClass)
{
    if (deviceClass < 0 || deviceClass >= kDeviceClassCount)
        return kDeviceClassNames[0];
    return kDeviceClassNames[deviceClass];
}

int ParseDeviceClass(const std::string& name)
{
    for (int i = 0; i < kDeviceClassCount; ++i)
        if (name == kDeviceClassNames[i])
            return i;
    return 0;
}

const SnapshotDevice* Snapshot::Find(const std::string& serial) const
{
    for (const SnapshotDevice& d : devices)
        if (d.serial == serial)
            return &d;
    return nullptr;
}

std::string CurrentTimeIso8601Utc()
{
    const std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm{};
    gmtime_s(&tm, &t);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

json SnapshotToJson(const Snapshot& s)
{
    json devices = json::array();
    for (const SnapshotDevice& d : s.devices) {
        const Vec3& p = d.pose.position;
        const Quat q = Normalize(d.pose.rotation);
        devices.push_back(json{
            {"serial", d.serial},
            {"device_class", DeviceClassName(d.device_class)},
            {"role", d.role},
            {"model", d.model},
            {"position", {p.x, p.y, p.z}},
            {"rotation", {q.w, q.x, q.y, q.z}},
        });
    }
    return json{
        {"version", s.version},
        {"recorded_at", s.recorded_at},
        {"headset_height", s.headset_height},
        {"heading_source", HeadingSourceName(s.heading_source)},
        {"devices", std::move(devices)},
    };
}

bool SnapshotFromJson(const json& j, Snapshot& out, std::string* error)
{
    try {
        if (!j.is_object()) {
            SetText(error, "snapshot is not a JSON object");
            return false;
        }
        Snapshot s;

        const auto ver = j.find("version");
        if (ver == j.end() || !ver->is_number_integer() || ver->get<long long>() != kSnapshotVersion) {
            SetText(error, "missing or unsupported snapshot version");
            return false;
        }
        s.version = kSnapshotVersion;

        if (!OptionalString(j, "recorded_at", s.recorded_at)) {
            SetText(error, "recorded_at is not a string");
            return false;
        }

        const auto height = j.find("headset_height");
        if (height == j.end() || !height->is_number() || !std::isfinite(height->get<double>())) {
            SetText(error, "missing or invalid headset_height");
            return false;
        }
        s.headset_height = height->get<double>();

        std::string source;
        if (!OptionalString(j, "heading_source", source) ||
            (!source.empty() && !ParseHeadingSource(source.c_str(), s.heading_source))) {
            SetText(error, "invalid heading_source");
            return false;
        }

        const auto devs = j.find("devices");
        if (devs == j.end() || !devs->is_array()) {
            SetText(error, "missing devices array");
            return false;
        }
        std::set<std::string> serials;
        for (size_t i = 0; i < devs->size(); ++i) {
            const json& dj = (*devs)[i];
            const std::string where = "device " + std::to_string(i) + ": ";
            if (!dj.is_object()) {
                SetText(error, where + "not an object");
                return false;
            }
            SnapshotDevice d;
            const auto serial = dj.find("serial");
            if (serial == dj.end() || !serial->is_string() || serial->get_ref<const std::string&>().empty()) {
                SetText(error, where + "missing serial");
                return false;
            }
            d.serial = serial->get<std::string>();
            if (!serials.insert(d.serial).second) {
                SetText(error, where + "duplicate serial " + d.serial);
                return false;
            }

            const auto cls = dj.find("device_class");
            if (cls != dj.end() && !cls->is_null()) {
                if (cls->is_string())
                    d.device_class = ParseDeviceClass(cls->get<std::string>());
                else if (cls->is_number_integer())
                    d.device_class = ParseDeviceClass(DeviceClassName(cls->get<int>()));
                else {
                    SetText(error, where + "invalid device_class");
                    return false;
                }
            }
            if (!OptionalString(dj, "role", d.role) || !OptionalString(dj, "model", d.model)) {
                SetText(error, where + "role/model is not a string");
                return false;
            }

            double p[3];
            double r[4];
            if (!ReadFiniteArray(dj, "position", p)) {
                SetText(error, where + "invalid position");
                return false;
            }
            if (!ReadFiniteArray(dj, "rotation", r)) {
                SetText(error, where + "invalid rotation");
                return false;
            }
            const Quat q{r[0], r[1], r[2], r[3]};
            if (!(std::sqrt(Dot(q, q)) > 1e-6)) {
                SetText(error, where + "zero rotation");
                return false;
            }
            d.pose = {{p[0], p[1], p[2]}, Normalize(q)};
            s.devices.push_back(std::move(d));
        }

        out = std::move(s);
        SetText(error, "");
        return true;
    } catch (const std::exception& e) {
        SetText(error, std::string("snapshot parse error: ") + e.what());
        return false;
    }
}

LoadStatus LoadSnapshot(const fs::path& path, Snapshot& out, std::string* error)
{
    out = Snapshot{};
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        SetText(error, "");
        return LoadStatus::Missing;
    }
    std::string text;
    if (!ReadTextFile(path, text)) {
        SetText(error, "cannot read " + PathText(path));
        return LoadStatus::Corrupt;
    }
    const json j = json::parse(text, nullptr, false);
    if (j.is_discarded()) {
        SetText(error, "not valid JSON: " + PathText(path));
        return LoadStatus::Corrupt;
    }
    Snapshot s;
    if (!SnapshotFromJson(j, s, error))
        return LoadStatus::Corrupt;
    out = std::move(s);
    return LoadStatus::Ok;
}

bool SaveSnapshot(const fs::path& path, const Snapshot& s, std::string* error, std::string* warning)
{
    std::string text;
    try {
        text = SnapshotToJson(s).dump(2, ' ', false, json::error_handler_t::replace) + "\n";
    } catch (const std::exception& e) {
        SetText(error, std::string("cannot serialize snapshot: ") + e.what());
        return false;
    }
    const fs::path prev = PreviousFilePath(path);
    return WriteTextFileAtomic(path, text, error, &prev, warning);
}

} // namespace vrcr
