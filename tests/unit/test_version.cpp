#include <doctest/doctest.h>

#include <cstring>

#include "version.h"

TEST_CASE("version string is set")
{
    CHECK(std::strlen(vrcr::Version()) > 0);
}
