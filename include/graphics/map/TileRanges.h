#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

/**
 * The tiles of an area, numbered: zoom by zoom, row by row. The area is a box of degrees, or the circle that fits into
 * it from top to bottom, for "so many miles around here".
 */
class TileRanges
{
  public:
    static constexpr uint8_t c_maxZoom = 14;
    // below zoom 6 a tile covers half a continent: big, the same for every region, and of no use on this screen
    static constexpr uint8_t c_minZoom = 6;
    static constexpr double c_kmPerDegree = 111.32;

    TileRanges(double west, double south, double east, double north, bool round = false)
    {
        const double pi = 3.14159265358979323846;
        const double latitude = (south + north) / 2, longitude = (west + east) / 2, radius = (north - south) / 2 * c_kmPerDegree;
        const double kmPerLongitude = std::max(1.0, c_kmPerDegree * std::cos(latitude * pi / 180));
        for (uint8_t z = c_minZoom; z <= c_maxZoom; z++) {
            const double n = (double)(1u << z);
            const auto column = [n](double lon) { return (uint32_t)std::max(0.0, std::min(n - 1, std::floor((lon + 180.0) / 360.0 * n))); };
            const auto row = [n, pi](double lat) {
                const double r = std::max(-85.05, std::min(85.05, lat)) * pi / 180.0;
                return (uint32_t)std::max(0.0, std::min(n - 1, std::floor((1.0 - std::asinh(std::tan(r)) / pi) / 2.0 * n)));
            };
            const auto edge = [n, pi](uint32_t y) { return std::atan(std::sinh(pi * (1 - 2 * y / n))) * 180 / pi; }; // its upper one
            // bounds the wrong way round are one column or one row, not a count that wraps around
            const uint32_t top = row(north), bottom = std::max(top, row(south));
            for (uint32_t y = top; y <= bottom; y++) {
                double from = west, to = east;
                if (round) {
                    // as wide as the circle is at the latitude of the row that is nearest to its middle
                    const double off = std::max(0.0, std::max(edge(y + 1) - latitude, latitude - edge(y))) * c_kmPerDegree;
                    const double half = off >= radius ? 0 : std::sqrt(radius * radius - off * off) / kmPerLongitude;
                    from = std::max(-180.0, longitude - half), to = std::min(180.0, longitude + half);
                }
                const uint32_t first = column(from), last = std::max(first, column(to));
                if (!round && !rows.empty() && rows.back().z == z)
                    rows.back().height++; // all alike
                else
                    rows.push_back({total, first, y, last - first + 1, 1, z});
                total += last - first + 1;
            }
        }
    }

    uint32_t count(void) const { return total; }

    void tile(uint32_t index, uint8_t &z, uint32_t &x, uint32_t &y) const
    {
        const auto after = std::upper_bound(rows.begin(), rows.end(), index, [](uint32_t i, const Rows &r) { return i < r.before; });
        const Rows &r = after == rows.begin() ? rows.front() : *(after - 1);
        const uint32_t i = index - r.before;
        z = r.z;
        x = r.x + i % r.width;
        y = r.y + i / r.width;
    }

  private:
    struct Rows {
        uint32_t before, x, y, width, height; // height rows of width tiles; before: the tiles ahead of them
        uint8_t z;
    };
    std::vector<Rows> rows;
    uint32_t total = 0;
};
