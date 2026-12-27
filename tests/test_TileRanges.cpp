// The numbering of an area's tiles: every tile once, a circle within its box, and within what one download may hold.
#include "graphics/map/TileRanges.h"
#include <doctest/doctest.h>
#include <set>
#include <tuple>

namespace
{
constexpr double c_miles25 = 25 * 1.609344 / TileRanges::c_kmPerDegree;

TileRanges circle(double latitude, double longitude)
{
    const double wide = c_miles25 / std::cos(latitude * 3.14159265358979 / 180);
    return TileRanges(longitude - wide, latitude - c_miles25, longitude + wide, latitude + c_miles25, true);
}
} // namespace

TEST_CASE("Tiles of a box and of a circle, each once")
{
    const double wide = c_miles25 / std::cos(44.26 * 3.14159265358979 / 180);
    const TileRanges box(-72.575 - wide, 44.26 - c_miles25, -72.575 + wide, 44.26 + c_miles25);
    for (const TileRanges &r : {box, circle(44.26, -72.575)}) {
        std::set<std::tuple<int, uint32_t, uint32_t>> seen;
        uint8_t z = 0, last = 0;
        uint32_t x = 0, y = 0;
        for (uint32_t i = 0; i < r.count(); i++) {
            r.tile(i, z, x, y);
            CHECK(z >= last);
            last = z;
            seen.insert({z, x, y});
        }
        CHECK(seen.size() == r.count());
        CHECK(seen.count({14, 4889, 5935}) == 1); // the middle
    }
    CHECK(circle(44.26, -72.575).count() < box.count());
}

TEST_CASE("25 miles around: one download of OpenFreeMap's at most, up to Scotland's latitude")
{
    for (double latitude : {0.0, 25.0, 44.26, 47.0})
        CHECK(circle(latitude, -72.575).count() <= 2900);
    CHECK(circle(44.26, -72.575).count() > 2000);
    CHECK(circle(-33.9, 151.2).count() > 1000);
    CHECK(circle(65.0, 25.0).count() > 2900); // farther north the tiles are smaller: two parts
}
