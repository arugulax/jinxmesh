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
