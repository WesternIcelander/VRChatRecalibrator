#include <doctest/doctest.h>

#include "chaperone.h"

using namespace vrcr::chaperone;

namespace {

std::array<double, 12> Translation(double x, double y, double z)
{
    return {1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z};
}

// Shape of ExportLiveToBuffer as seen in test mode.
const char* kExport = R"({"jsonid":"chaperone_info","universes":[
  {"collision_bounds":[],"play_area":[2,2],"seated":{"translation":[0,0,0],"yaw":0},
   "standing":{"translation":[0,-0.2,0],"yaw":0},"time":"x","universeID":"2119630849"},
  {"standing":{"translation":[0,1.73,0],"yaw":30},"universeID":"2"}],"version":5})";

} // namespace

TEST_CASE("PlaySpaceVerticalOffset: matching universe")
{
    auto o = PlaySpaceVerticalOffset(kExport, 2119630849ull, Translation(0, -0.2, 0));
    REQUIRE(o);
    CHECK(*o == doctest::Approx(0).epsilon(1e-9));
    // Space drag: standing zero 0.3 m up in raw space -> raw_to_standing y -0.3 more.
    o = PlaySpaceVerticalOffset(kExport, 2119630849ull, Translation(0.5, -0.5, 1));
    REQUIRE(o);
    CHECK(*o == doctest::Approx(-0.3));
    o = PlaySpaceVerticalOffset(kExport, 2, Translation(0, 1.83, 0));
    REQUIRE(o);
    CHECK(*o == doctest::Approx(0.1));
}

TEST_CASE("PlaySpaceVerticalOffset: single universe fallback and failures")
{
    const char* one = R"({"universes":[{"standing":{"translation":[0,0,0],"yaw":0},"universeID":"7"}]})";
    auto o = PlaySpaceVerticalOffset(one, 99, Translation(0, 0.25, 0));
    REQUIRE(o);
    CHECK(*o == doctest::Approx(0.25));
    CHECK(!PlaySpaceVerticalOffset(kExport, 99, Translation(0, 0, 0))); // two universes, none matches
    CHECK(!PlaySpaceVerticalOffset("not json", 7, Translation(0, 0, 0)));
    CHECK(!PlaySpaceVerticalOffset(R"({"universes":[{"universeID":"7"}]})", 7, Translation(0, 0, 0)));
    CHECK(!PlaySpaceVerticalOffset(R"({"universes":[{"standing":{"translation":[0,"a",0]},"universeID":"7"}]})", 7,
                                   Translation(0, 0, 0)));
    CHECK(!PlaySpaceVerticalOffset("", 7, Translation(0, 0, 0)));
}
