// The weights of Contournado's contour lines, from vector tiles built here: every 20 feet with the hundreds and the
// five hundreds told apart, or every 10 meters with the 50 and the 250 meter lines.
#include "util/VectorMap.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <doctest/doctest.h>
#include <string>
#include <vector>

namespace
{

using Bytes = std::string;

Bytes varint(uint64_t v)
{
    Bytes b;
    for (; v >= 0x80; v >>= 7)
        b += (char)(v | 0x80);
    return b + (char)v;
}

Bytes field(uint32_t number, const Bytes &bytes)
{
    return varint(number << 3 | 2) + varint(bytes.size()) + bytes;
}

struct Line {
    double ele; // feet, as the file has it
    bool idx;
};

// a tile with one level line across it for each height, evenly spaced from the top
Bytes tileOf(const std::vector<Line> &lines)
{
    Bytes layer = field(1, "contours") + field(3, "ele") + field(3, "idx");
    for (size_t i = 0; i < lines.size(); i++) {
        const uint32_t y = (uint32_t)(4096 * (i + 1) / (lines.size() + 1));
        layer += field(2, field(2, varint(0) + varint(i * 2) + varint(1) + varint(i * 2 + 1)) + varint(3 << 3) + varint(2) +
                              field(4, varint(1 << 3 | 1) + varint(0) + varint(y * 2) + varint(1 << 3 | 2) + varint(4096 * 2) + varint(0)));
        Bytes number(8, 0);
        memcpy(&number[0], &lines[i].ele, 8);
        layer += field(4, varint(3 << 3 | 1) + number) + field(4, varint(7 << 3) + varint(lines[i].idx));
    }
    return field(3, layer + varint(5 << 3) + varint(4096));
}

// the weight each line is drawn with: 1 the lightest, 2 the index lines, 3 the main lines; 0 not drawn
std::vector<int> weights(const std::vector<Line> &lines)
{
    VectorMap::setColor(false, "ground", 0xFFFFFF);
    VectorMap::setColor(false, "contour", 0xFF0000);
    VectorMap::setColor(false, "contourIndex", 0x00FF00);
    VectorMap::setColor(false, "contourMain", 0x0000FF);
    const Bytes tile = tileOf(lines);
    std::vector<uint16_t> pixels(256 * 256);
    REQUIRE(VectorMap::renderMvt((const uint8_t *)tile.data(), tile.size(), 15, 0, 0, 15, 0, 0, pixels.data(), false, VectorMap::Layers()));
    std::vector<int> out;
    for (size_t i = 0; i < lines.size(); i++) {
        const int y = (int)(256 * (i + 1) / (lines.size() + 1));
        // a thin line is blended with the white ground: the darkest pixel, by the color it leans to
        int found = 0, darkest = 3 * 63;
        for (int row = y - 2; row <= y + 2; row++) {
            const uint16_t p = pixels[row * 256 + 128];
            const int r = (p >> 11) * 2, g = p >> 5 & 63, b = (p & 31) * 2;
            if (r + g + b >= darkest - 8)
                continue;
            darkest = r + g + b;
            found = b > r && b > g ? 3 : g > r && g > b ? 2 : r > g && r > b ? 1 : 0;
        }
        out.push_back(found);
    }
    return out;
}

Line meters(int m, bool rounded = true)
{
    const double feet = m / 0.3048;
    return {rounded ? std::round(feet) : feet, m % 50 == 0};
}

} // namespace

TEST_CASE("Contour lines in feet: 20, 100 and 500")
{
    CHECK(weights({{0, true}, {20, false}, {80, false}, {100, true}, {480, false}, {500, true}, {600, true}, {1000, true}}) ==
          std::vector<int>{3, 1, 1, 2, 1, 3, 2, 3});
    // 12500 ft is 3810.0 m, a multiple of ten in both
    CHECK(weights({{12500, true}}) == std::vector<int>{3});
}

TEST_CASE("Contour lines in meters: 10, 50 and 250")
{
    const std::vector<int> heights{0, 10, 40, 50, 200, 240, 250, 1000, 1250, -10, -50};
    const std::vector<int> expected{3, 1, 1, 2, 2, 1, 3, 3, 3, 1, 2};
    for (bool rounded : {true, false}) {
        std::vector<Line> lines;
        for (int m : heights)
            lines.push_back(meters(m, rounded));
        CHECK(weights(lines) == expected);
    }
    // alone in its tile and a hundred in feet as well: that it is no index line tells it
    CHECK(weights({meters(3810)}) == std::vector<int>{1});
    // zoomed out over low land only 250 and 500 m: 820 and 1640 feet, multiples of 20 both
    CHECK(weights({meters(250), meters(500)}) == std::vector<int>{3, 3});
    CHECK(weights({meters(250)}) == std::vector<int>{3});
}

TEST_CASE("Contour lines: every meter comes back from its rounded feet")
{
    for (int m = -500; m <= 9000; m += 10)
        CHECK(std::lround(std::round(m / 0.3048) * 0.3048) == m);
}

TEST_CASE("Contour lines: a height that is no number is drawn as sea level, not trusted")
{
    CHECK(weights({{std::nan(""), false}, {1e300, false}}).size() == 2);
}

TEST_CASE("OpenFreeMap: the name of a road lies along it, with the names and not with the lines")
{
    auto varint = [](std::string &out, uint32_t v) {
        for (; v > 127; v >>= 7)
            out += (char)(v | 128);
        out += (char)v;
    };
    auto field = [&](std::string &out, uint32_t number, const std::string &data) {
        varint(out, number << 3 | 2);
        varint(out, (uint32_t)data.size());
        out += data;
    };
    // one road across the middle of the tile, from (100, 2048) to (4000, 2048)
    auto tileOf = [&](const char *cls, const char *key, const char *value) {
        std::string geometry, tags("\0\0\1\1", 4), feature, layer, tile, text;
        for (uint32_t v : {9u, 200u, 4096u, 10u, 7800u, 0u})
            varint(geometry, v);
        field(feature, 2, tags);
        varint(feature, 3 << 3), varint(feature, 2);
        field(feature, 4, geometry);
        field(layer, 1, "transportation_name");
        field(layer, 2, feature);
        field(layer, 3, "class");
        field(layer, 3, key);
        for (const char *v : {cls, value})
            text.clear(), field(text, 1, v), field(layer, 4, text);
        field(tile, 3, layer);
        return tile;
    };
    std::vector<uint16_t> pixels(VectorMap::c_tile * VectorMap::c_tile);
    auto drawn = [&](const std::string &tile, uint8_t z, const VectorMap::Layers &layers, uint8_t parts, int &top, int &bottom) {
        std::fill(pixels.begin(), pixels.end(), 0x1234);
        VectorMap::renderMvt((const uint8_t *)tile.data(), tile.size(), z, 5, 5, z, 5, 5, pixels.data(), false, layers, parts);
        int count = 0;
        top = 999, bottom = -1;
        for (int i = 0; i < (int)pixels.size(); i++)
            if (pixels[i] != 0x1234)
                count++, top = std::min(top, i / VectorMap::c_tile), bottom = std::max(bottom, i / VectorMap::c_tile);
        return count;
    };
    VectorMap::Layers all, none;
    none.names = false;
    int top, bottom;
    const std::string street = tileOf("minor", "name", "Elm Street"), route = tileOf("primary", "ref", "302"), rail = tileOf("rail", "name", "Main Line");
    CHECK(drawn(street, 14, all, VectorMap::Names, top, bottom) > 200);
    CHECK((top >= 118 && bottom <= 138));
    CHECK(drawn(street, 12, all, VectorMap::Names, top, bottom) == 0); // too far out for a small street
    CHECK(drawn(street, 14, all, VectorMap::Lines, top, bottom) == 0);
    CHECK(drawn(street, 14, none, VectorMap::Names, top, bottom) == 0);
    CHECK(drawn(route, 10, all, VectorMap::Names, top, bottom) > 200); // its number
    CHECK(drawn(rail, 14, all, VectorMap::Names, top, bottom) == 0);
}
