// The areas beside one, and those around a position, with the boxes of real states.
#include "util/BoxNeighbors.h"
#include <doctest/doctest.h>

namespace
{
enum { Vermont, NewHampshire, Massachusetts, NewYork, Maine, Ohio, Alaska };
const std::vector<GeoBox> c_states{{-73.44, 42.73, -71.47, 45.02}, {-72.56, 42.70, -70.61, 45.31}, {-73.51, 41.24, -69.93, 42.89}, {-79.76, 40.50, -71.86, 45.01},
                                   {-71.08, 43.06, -66.95, 47.46}, {-84.82, 38.40, -80.52, 41.98}, {-179.15, 51.21, 179.78, 71.39}};
} // namespace

TEST_CASE("Areas beside an area")
{
    const std::vector<size_t> beside = boxNeighbors(c_states, Vermont, 10);
    CHECK(beside.size() == 3);
    CHECK(beside.front() == NewHampshire);
    CHECK(std::find(beside.begin(), beside.end(), (size_t)Ohio) == beside.end());
    CHECK(boxNeighbors(c_states, Vermont, 1).size() == 1);
    // a box around the world is beside everything, and says nothing
    CHECK(boxNeighbors(c_states, Alaska, 10).empty());
    CHECK(boxNeighbors(c_states, 99, 10).empty());
}

TEST_CASE("Areas around a position")
{
    const std::vector<size_t> montpelier = boxesAround(c_states, 44.26, -72.575);
    REQUIRE_FALSE(montpelier.empty());
    CHECK(montpelier.front() == Vermont);
    CHECK(boxesAround(c_states, 44.8, -69.0) == std::vector<size_t>{Maine});
    CHECK(boxesAround(c_states, 0, 0).empty());
}
