#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

/**
 * Which areas lie next to one, told from their bounding boxes (degrees): those whose boxes touch or overlap it, the
 * nearest middle first. A box is wider than the area in it, so now and then one is offered that does not quite touch.
 */
struct GeoBox {
    double west, south, east, north;
};

inline std::vector<size_t> boxNeighbors(const std::vector<GeoBox> &boxes, size_t of, size_t most)
{
    std::vector<size_t> out;
    if (of >= boxes.size())
        return out;
    const GeoBox &a = boxes[of];
    constexpr double c_near = 0.1;
    // an area on both sides of the date line has a box around the world: it says nothing
    const auto usable = [](const GeoBox &b) { return b.east > b.west && b.north > b.south && b.east - b.west < 180; };
    if (!usable(a))
        return out;
    const double shrink = std::cos((a.south + a.north) / 2 * 3.14159265358979 / 180);
    std::vector<std::pair<double, size_t>> found;
    for (size_t i = 0; i < boxes.size(); i++) {
        const GeoBox &b = boxes[i];
        if (i == of || !usable(b) || b.west > a.east + c_near || b.east < a.west - c_near || b.south > a.north + c_near ||
            b.north < a.south - c_near)
            continue;
        const double x = ((b.west + b.east) - (a.west + a.east)) / 2 * shrink, y = ((b.south + b.north) - (a.south + a.north)) / 2;
        found.push_back({x * x + y * y, i});
    }
    std::sort(found.begin(), found.end());
    for (size_t i = 0; i < found.size() && i < most; i++)
        out.push_back(found[i].second);
    return out;
}

// the areas whose boxes a position lies in, the one with the nearest middle, by the size of its box, first
inline std::vector<size_t> boxesAround(const std::vector<GeoBox> &boxes, double latitude, double longitude)
{
    std::vector<std::pair<double, size_t>> found;
    for (size_t i = 0; i < boxes.size(); i++) {
        const GeoBox &b = boxes[i];
        if (!(b.east > b.west && b.north > b.south) || longitude < b.west || longitude > b.east || latitude < b.south || latitude > b.north)
            continue;
        const double x = (longitude - (b.west + b.east) / 2) / (b.east - b.west), y = (latitude - (b.south + b.north) / 2) / (b.north - b.south);
        found.push_back({x * x + y * y, i});
    }
    std::sort(found.begin(), found.end());
    std::vector<size_t> out;
    for (const auto &[far, i] : found)
        out.push_back(i);
    return out;
}
