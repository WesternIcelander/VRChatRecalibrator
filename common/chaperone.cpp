#include "chaperone.h"

#include <cmath>
#include <string>

#include <nlohmann/json.hpp>

namespace vrcr::chaperone {

std::optional<double> PlaySpaceVerticalOffset(std::string_view exportJson, uint64_t universeId,
                                              const std::array<double, 12>& rawToStanding)
{
    const nlohmann::json j = nlohmann::json::parse(exportJson, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        return std::nullopt;
    const auto u = j.find("universes");
    if (u == j.end() || !u->is_array())
        return std::nullopt;

    const nlohmann::json* chosen = nullptr;
    const std::string id = std::to_string(universeId);
    for (const auto& e : *u) {
        if (!e.is_object())
            continue;
        const auto uid = e.find("universeID");
        if (uid != e.end() && ((uid->is_string() && uid->get<std::string>() == id) ||
                               (uid->is_number_unsigned() && uid->get<uint64_t>() == universeId))) {
            chosen = &e;
            break;
        }
    }
    if (!chosen && u->size() == 1 && (*u)[0].is_object())
        chosen = &(*u)[0];
    if (!chosen)
        return std::nullopt;

    const auto st = chosen->find("standing");
    if (st == chosen->end() || !st->is_object())
        return std::nullopt;
    const auto t = st->find("translation");
    if (t == st->end() || !t->is_array() || t->size() != 3 || !(*t)[1].is_number())
        return std::nullopt;
    const double savedY = (*t)[1].get<double>();
    const double liveY = rawToStanding[7]; // m[1][3]
    if (!std::isfinite(savedY) || !std::isfinite(liveY))
        return std::nullopt;
    return liveY - savedY;
}

} // namespace vrcr::chaperone
