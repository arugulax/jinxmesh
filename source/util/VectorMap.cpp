#include "util/VectorMap.h"
#include "util/VectorMapFont.h"
#include "util/ILog.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>

namespace
{
constexpr int c_size = VectorMap::c_tile;
constexpr int c_extent = 4096;       // units across a cell
constexpr uint8_t c_overZoom = 2;    // zooms past the last one of the finest level that are still drawn
constexpr uint32_t c_maxCell = 3 << 19; // bytes; a cell larger than this is not one of ours
// What a file may make of its bytes: a point of two bytes becomes many more in memory, so what is read is cut off
// far above anything a map of ours holds, before a broken or hostile file takes all the memory there is.
constexpr size_t c_maxCollected = 8192 * 4; // numbers collect() adds for one cell: four a stretch of a line
constexpr size_t c_maxParts = 16384;        // parts (rings, lines) of one feature of a vector tile
constexpr size_t c_maxRingPoints = 100000;  // and the points of all of them
constexpr int c_nameReach = 110;     // pixels a name may reach from its place
// What one screen tile may cost, all its passes and maps together (see Canvas::afford and VectorMap::Tile): 20
// times the busiest real tile measured (about 775000: Venice with its buildings and names at zoom 17, plus
// contour lines), so that a hostile one is given up on in seconds, not minutes. The time per unit on the M9
// is not measured yet: the "work" of the tile log line gives it.
constexpr uint64_t c_workBudget = 16000000;
// what a vector tile may make of its bytes, far above any real one: features of all its layers, and the keys,
// values and features of one layer
constexpr size_t c_maxFeatures = 65536;
constexpr uint32_t c_maxValueBytes = 4096; // a tag value longer than this is not read: no real one comes near
constexpr size_t c_maxLayerItems = 65536;
constexpr size_t c_labelLetters = 63; // what the buffer of a label holds
std::atomic<uint32_t> tileWork{0};
// One budget for all the drawing of one screen tile (its passes, and every map that has a part of it), while a
// VectorMap::Tile is open; outside of one each drawing has a budget of its own. The UI task draws the tiles.
uint64_t oneTileWork = 0;
bool oneTileOpen = false;
bool oneTileWarned = false;

uint16_t rgb(uint32_t color)
{
    return (uint16_t)(((color >> 19) & 0x1F) << 11 | ((color >> 10) & 0x3F) << 5 | ((color >> 3) & 0x1F));
}

struct Look {
    uint16_t color = 0;
    uint8_t width = 0; // 0: not drawn at this zoom
    uint8_t on = 0;    // dashes: pixels drawn, then pixels left out; 0: a solid line
    uint8_t off = 0;
};

struct Palette {
    uint32_t ground, contour, contourIndex, contourMain, water, waterLine, motorway, primary, secondary, minor, service, track, path,
        rail, boundary, text, halo;
};

// The colors: a tan ground with grey contour lines, so that roads, water and trails stand out on a small
// screen. A file next to the map can change any of them (VectorMap::setColor), to try a look without a build.
Palette c_light = {0xE9DEC3, 0xC2BAA8, 0x9F9888, 0x7B756A, 0xA9CFF0, 0x2F78BF, 0xC0392B, 0xD35400, 0x1E1E1E,
                   0x444444, 0x6E6E6E, 0x8D6E3F, 0x2E7D32, 0x111111, 0x8E44AD, 0x111111, 0xE9DEC3};
// the same tan map under the dark theme: the paper look reads best on this screen. A dark one can be had
// through the colors file of the map ("dark.ground=0B0F14" and so on).
Palette c_dark = c_light;

const char *const c_colorNames[] = {"ground", "contour", "contourIndex", "contourMain", "water",   "waterLine", "motorway", "primary", "secondary",
                                    "minor",  "service", "track",        "path",        "rail",    "boundary",  "text",     "halo"};

Look lookOf(uint8_t kind, uint8_t z, const Palette &p, const VectorMap::Layers &layers)
{
    Look look;
    switch (kind) {
    case VectorMap::Contour20:
        if (layers.contours && z >= 15)
            look = {rgb(p.contour), 1};
        break;
    case VectorMap::Contour100:
        if (layers.contours && z >= 13)
            look = {rgb(z >= 15 ? p.contourIndex : p.contour), 1};
        break;
    case VectorMap::Contour500:
        if (layers.contours && z >= 11)
            look = {rgb(z >= 13 ? p.contourMain : p.contourIndex), (uint8_t)(z >= 15 ? 2 : 1)};
        break;
    case VectorMap::Stream:
        if (layers.water && z >= 13)
            look = {rgb(p.waterLine), 1};
        break;
    case VectorMap::River:
        if (layers.water)
            look = {rgb(p.waterLine), (uint8_t)(z >= 12 ? 2 : 1)};
        break;
    case VectorMap::Water:
        if (layers.water)
            look = {rgb(p.water), 1};
        break;
    case VectorMap::Building:
        if (layers.structures && z >= 15)
            look = {rgb(0xA8997C), 1}; // the outline; the inside a shade of the ground
        break;
    case VectorMap::Coast:
        if (layers.water)
            look = {rgb(p.waterLine), (uint8_t)(z >= 9 ? 2 : 1)};
        break;
    case VectorMap::StateLine:
        if (layers.boundaries)
            look = {rgb(p.boundary), (uint8_t)(z >= 9 ? 2 : 1), 8, 3};
        break;
    case VectorMap::NationLine:
        if (layers.boundaries)
            look = {rgb(p.boundary), (uint8_t)(z >= 9 ? 3 : 2), 10, 3};
        break;
    case VectorMap::Motorway:
        if (layers.roads)
            look = {rgb(p.motorway), (uint8_t)(z >= 11 ? 3 : 2)};
        break;
    case VectorMap::Primary:
        if (layers.roads)
            look = {rgb(p.primary), (uint8_t)(z >= 13 ? 3 : z >= 10 ? 2 : 1)};
        break;
    case VectorMap::Secondary:
        if (layers.roads)
            look = {rgb(p.secondary), (uint8_t)(z >= 13 ? 2 : 1)};
        break;
    case VectorMap::Minor:
        if (layers.roads && z >= 12)
            look = {rgb(p.minor), (uint8_t)(z >= 16 ? 2 : 1)};
        break;
    case VectorMap::Service:
        if (layers.roads && z >= 15)
            look = {rgb(p.service), 1};
        break;
    case VectorMap::Track:
        if (layers.trails && z >= 13)
            look = {rgb(p.track), 1, 5, 2};
        break;
    case VectorMap::Path:
        if (layers.trails && z >= 13)
            look = {rgb(p.path), (uint8_t)(z >= 15 ? 2 : 1), 3, 2};
        break;
    case VectorMap::Rail:
        if (layers.roads && z >= 10)
            look = {rgb(p.rail), 1, 6, 3};
        break;
    case VectorMap::Boundary:
        if (layers.boundaries && z >= 10)
            look = {rgb(p.boundary), 1, 6, 2, };
        break;
    default:
        break;
    }
    return look;
}

class Reader
{
  public:
    Reader(const uint8_t *data, size_t size) : at(data), end(data + size) {}
    bool more(void) const { return ok && at < end; }
    bool good(void) const { return ok; }
    uint8_t byte(void)
    {
        if (at >= end) {
            ok = false;
            return 0;
        }
        return *at++;
    }
    uint32_t varint(void)
    {
        uint32_t value = 0;
        for (int shift = 0; shift < 35; shift += 7) {
            const uint8_t b = byte();
            value |= (uint32_t)(b & 0x7F) << shift;
            if (!(b & 0x80))
                return value;
        }
        ok = false;
        return 0;
    }
    uint64_t varint64(void)
    {
        uint64_t value = 0;
        for (int shift = 0; shift < 70; shift += 7) {
            const uint8_t b = byte();
            value |= (uint64_t)(b & 0x7F) << shift;
            if (!(b & 0x80))
                return value;
        }
        ok = false;
        return 0;
    }
    // skips a protobuf field of that wire type
    void skipField(uint32_t wire)
    {
        if (wire == 0)
            varint64();
        else if (wire == 1)
            bytes(8);
        else if (wire == 2)
            bytes(varint());
        else if (wire == 5)
            bytes(4);
        else
            ok = false;
    }
    int32_t zigzag(void)
    {
        const uint32_t v = varint();
        return (int32_t)(v >> 1) ^ -(int32_t)(v & 1);
    }
    const uint8_t *bytes(size_t count)
    {
        if ((size_t)(end - at) < count) {
            ok = false;
            return nullptr;
        }
        const uint8_t *p = at;
        at += count;
        return p;
    }

  private:
    const uint8_t *at, *end;
    bool ok = true;
};

struct Point {
    int x, y; // sixteenths of a pixel
};

// One ring (or line) of a feature: a stretch of the points of all of them.
struct Ring {
    const Point *first;
    size_t count;
    size_t size() const { return count; }
    const Point &operator[](size_t i) const { return first[i]; }
    const Point *begin() const { return first; }
    const Point *end() const { return first + count; }
};

// The rings of a feature: all points in one array and where each ring starts in it. A vector per ring
// would make thousands of small blocks (a hostile tile of one-point rings), and blocks of 64 bytes or
// less are taken from the internal RAM, which is nearly full.
struct Rings {
    std::vector<Point> points;
    std::vector<uint32_t> starts;
    size_t size() const { return starts.size(); }
    bool empty() const { return starts.empty(); }
    void clear()
    {
        points.clear();
        starts.clear();
    }
    Ring operator[](size_t i) const
    {
        const size_t from = starts[i], to = i + 1 < starts.size() ? starts[i + 1] : points.size();
        return Ring{points.data() + from, to - from};
    }
};

// the binary digits of n: what sorting n things costs per thing, near enough
uint32_t bitsOf(size_t n)
{
    uint32_t bits = 0;
    for (; n; n >>= 1)
        bits++;
    return bits;
}

// an edge of an area, with the rows of the tile whose middles it crosses
struct Edge {
    Point a, b;
    int16_t first, last;
};

class Canvas
{
  public:
    explicit Canvas(uint16_t *pixels) : px(pixels)
    {
        if (oneTileOpen) {
            counted = &oneTileWork;
            warned = &oneTileWarned;
        }
    }
    ~Canvas()
    {
        const uint32_t done = *counted > UINT32_MAX ? UINT32_MAX : (uint32_t)*counted;
        uint32_t most = tileWork.load(std::memory_order_relaxed);
        while (done > most && !tileWork.compare_exchange_weak(most, done, std::memory_order_relaxed)) {
        }
    }

    /**
     * The work of one tile: edge tests and sorting of the areas, steps of the lines, pixels of the names. A
     * hostile file can make each of those cost the whole tile many times over; once the budget is spent the
     * rest of the tile is left out (and that logged once) rather than the screen held up for minutes.
     */
    bool afford(uint64_t units)
    {
        *counted += units;
        if (*counted <= c_workBudget)
            return true;
        if (!*warned) {
            *warned = true;
            ILOG_WARN("map tile: more to draw than a map has, the rest left out");
        }
        return false;
    }
    bool spent(void) const { return *counted > c_workBudget; }

    void fill(uint16_t color) { std::fill(px, px + c_size * c_size, color); }

    void dot(int x, int y, uint16_t color)
    {
        if ((unsigned)x < (unsigned)c_size && (unsigned)y < (unsigned)c_size)
            px[y * c_size + x] = color;
    }

    // that color over what is there, at a strength of 0 to 32
    void blend(int x, int y, uint16_t color, int strength)
    {
        if ((unsigned)x >= (unsigned)c_size || (unsigned)y >= (unsigned)c_size || strength <= 0)
            return;
        uint16_t &at = px[y * c_size + x];
        if (strength >= 32) {
            at = color;
            return;
        }
        // red and blue in the low word, green in the high one: room for the product of each
        const uint32_t over = (color | (uint32_t)color << 16) & 0x07E0F81F, under = (at | (uint32_t)at << 16) & 0x07E0F81F;
        const uint32_t mixed = ((over * (uint32_t)strength + under * (uint32_t)(32 - strength)) >> 5) & 0x07E0F81F;
        at = (uint16_t)(mixed | mixed >> 16);
    }

    /**
     * A line of that width with soft edges, in dashes when on is set. phase carries the place in the dash
     * pattern from one piece of a line to the next. Points far outside are fine: the line is cut to the tile
     * first.
     *
     * It walks the longer axis of the line a pixel at a time and colors, across it, each pixel by how much
     * of it the line covers.
     */
    void line(Point a, Point b, const Look &look, float &phase)
    {
        if (!afford(1))
            return;
        const int lo = -4 * 16, hi = (c_size + 4) * 16;
        // cut to the tile (Cohen-Sutherland); what lies outside costs no steps
        auto code = [&](const Point &p) { return (p.x < lo) | (p.x > hi) << 1 | (p.y < lo) << 2 | (p.y > hi) << 3; };
        int ca = code(a), cb = code(b);
        for (int guard = 0; guard < 8 && (ca | cb); guard++) {
            if (ca & cb)
                return;
            const int out = ca ? ca : cb;
            const int64_t dx = (int64_t)b.x - a.x, dy = (int64_t)b.y - a.y;
            Point p;
            if (out & 8)
                p = {(int)(a.x + dx * (hi - a.y) / dy), hi};
            else if (out & 4)
                p = {(int)(a.x + dx * (lo - a.y) / dy), lo};
            else if (out & 2)
                p = {hi, (int)(a.y + dy * (hi - a.x) / dx)};
            else
                p = {lo, (int)(a.y + dy * (lo - a.x) / dx)};
            if (out == ca) {
                a = p;
                ca = code(a);
            } else {
                b = p;
                cb = code(b);
            }
        }
        if (ca | cb)
            return;
        // the middle of pixel n is at n
        float x0 = a.x / 16.0f - 0.5f, y0 = a.y / 16.0f - 0.5f, x1 = b.x / 16.0f - 0.5f, y1 = b.y / 16.0f - 0.5f;
        const bool steep = fabsf(y1 - y0) > fabsf(x1 - x0);
        if (steep) {
            std::swap(x0, y0);
            std::swap(x1, y1);
        }
        const bool backwards = x0 > x1;
        if (backwards) {
            std::swap(x0, x1);
            std::swap(y0, y1);
        }
        const float run = x1 - x0;
        const float slope = run > 0.001f ? (y1 - y0) / run : 0;
        // length per step along the longer axis: the root of 1 + slope^2, near enough (slope is at most 1)
        const float stretch = 1.0f + 0.4142f * slope * slope;
        const float half = look.width * 0.5f + 0.5f, reach = half * stretch, shrink = 1.0f / stretch;
        const int first = (int)floorf(x0 + 0.5f), last = (int)floorf(x1 + 0.5f);
        if (last >= first && !afford((uint64_t)(last - first + 1) * (uint64_t)(2 * reach + 1)))
            return;
        const uint32_t period = look.on + look.off;
        for (int u = first; u <= last; u++) {
            if (period) {
                const float along = phase + (backwards ? x1 - u : u - x0) * stretch;
                if ((uint32_t)(along > 0 ? along : 0) % period >= look.on)
                    continue;
            }
            const float middle = y0 + (u - x0) * slope;
            const int from = (int)ceilf(middle - reach), to = (int)floorf(middle + reach);
            for (int v = from; v <= to; v++) {
                const float cover = half - fabsf(v - middle) * shrink;
                const int strength = cover >= 1.0f ? 32 : (int)(cover * 32.0f);
                if (steep)
                    blend(v, u, look.color, strength);
                else
                    blend(u, v, look.color, strength);
            }
        }
        phase += run * stretch;
    }

    // an area, filled by the even-odd rule
    void area(const std::vector<Point> &ring, uint16_t color)
    {
        Rings rings;
        rings.points = ring;
        rings.starts.push_back(0);
        areas(rings, color);
    }

    // an area of several rings, filled by the even-odd rule: rings inside rings are holes (islands in a lake)
    void areas(const Rings &rings, uint16_t color)
    {
        int top = INT32_MAX, bottom = INT32_MIN;
        const size_t points = rings.points.size();
        for (const Point &p : rings.points) {
            top = std::min(top, p.y);
            bottom = std::max(bottom, p.y);
        }
        if (!afford(points + 1) || top > bottom)
            return;
        top = std::max(top >> 4, 0);
        bottom = std::min(bottom >> 4, c_size - 1);
        if (top > bottom)
            return;
        // The edges that cross the middle of a row of the tile, by the first such row: a row then only looks at
        // the edges that cross it, not at all of them (a lake of thousands of points at a close zoom).
        edges.clear();
        active.clear();
        std::vector<int> crossings;
#if defined(__cpp_exceptions)
        // up to a few MB for an area of many points: without the memory for them the area is left out
        try {
#endif
            for (size_t r = 0; r < rings.size(); r++) {
                const Ring ring = rings[r];
                if (ring.size() < 3)
                    continue;
                for (size_t i = 0; i < ring.size(); i++) {
                    const Point &a = ring[i], &b = ring[(i + 1) % ring.size()];
                    if (a.y == b.y)
                        continue;
                    // the rows whose middle (16 y + 8) lies from the lower end up to short of the upper one
                    const int64_t lo = std::min(a.y, b.y), hi = std::max(a.y, b.y);
                    const int64_t first = std::max<int64_t>((lo - 8 + 15) >> 4, top), last = std::min<int64_t>((hi - 9) >> 4, bottom);
                    if (first <= last)
                        edges.push_back({a, b, (int16_t)first, (int16_t)last});
                }
            }
            active.reserve(edges.size());
            crossings.reserve(edges.size());
            order.resize(edges.size());
            starts.assign((size_t)(bottom - top + 1), 0);
#if defined(__cpp_exceptions)
        } catch (const std::bad_alloc &) {
            return;
        }
#endif
        if (edges.empty() || !afford((uint64_t)edges.size() * 2))
            return;
        // the edges in the order of their first row: counted into the rows (there are few), then laid out
        for (const Edge &e : edges)
            starts[e.first - top]++;
        uint32_t at = 0;
        for (uint32_t &start : starts) {
            const uint32_t count = start;
            start = at;
            at += count;
        }
        for (size_t i = 0; i < edges.size(); i++)
            order[starts[edges[i].first - top]++] = (uint32_t)i;
        size_t next = 0;
        for (int y = top; y <= bottom; y++) {
            while (next < order.size() && edges[order[next]].first <= y)
                active.push_back(order[next++]);
            if (!afford(active.size() + 1))
                return;
            crossings.clear();
            const int middle = y * 16 + 8;
            size_t kept = 0;
            for (size_t i = 0; i < active.size(); i++) {
                const Edge &e = edges[active[i]];
                if (e.last < y)
                    continue;
                active[kept++] = active[i];
                const Point &a = e.a, &b = e.b;
                // the pixel whose middle is the first right of the crossing
                const float cross =
                    (a.x + (float)((int64_t)middle - a.y) * (float)((int64_t)b.x - a.x) / (float)((int64_t)b.y - a.y)) / 16.0f;
                crossings.push_back((int)ceilf(std::max(-8.0f, std::min(cross, c_size + 8.0f)) - 0.5f));
            }
            active.resize(kept);
            if (!afford((uint64_t)crossings.size() * bitsOf(crossings.size())))
                return;
            std::sort(crossings.begin(), crossings.end());
            for (size_t i = 0; i + 1 < crossings.size(); i += 2) {
                const int from = std::max(crossings[i], 0), to = std::min(crossings[i + 1], c_size);
                for (int x = from; x < to; x++)
                    px[y * c_size + x] = color;
            }
        }
    }

    template <size_t Rows> static int textWidth(const uint16_t font[95][Rows], const char *text, size_t length)
    {
        int width = 0;
        for (size_t i = 0; i < length; i++) {
            const uint8_t c = (uint8_t)text[i];
            width += font[(c >= 32 && c < 127 ? c : '?') - 32][0];
        }
        return width;
    }

    /**
     * Text turned about its middle, which is at that place (sixteenths of a pixel); the angle in 256ths of
     * a turn, clockwise on the screen. The text is first set upright in a small buffer, its rim next to it,
     * and each pixel of the map under it then takes its share of the letters that fall on it.
     */
    template <size_t Rows>
    void turned(const uint16_t font[95][Rows], Point middle, int8_t angle, const char *text, size_t length, uint16_t color, uint16_t halo)
    {
        constexpr int pad = 2;
        const int wide = textWidth(font, text, length) + 2 * pad, high = (int)Rows - 1 + 2 * pad;
        if (wide > 320 || !afford((uint64_t)wide * high * 4))
            return;
        std::vector<uint8_t> ink((size_t)wide * high, 0), rim((size_t)wide * high, 0);
        int cx = pad;
        for (size_t i = 0; i < length; i++) {
            const uint8_t c = (uint8_t)text[i];
            const uint16_t *glyph = font[(c >= 32 && c < 127 ? c : '?') - 32];
            for (size_t row = 1; row < Rows; row++) {
                for (int col = 0; col < 16; col++) {
                    if (!(glyph[row] & (0x8000 >> col)) || cx + col >= wide - pad)
                        continue;
                    const int gx = cx + col, gy = pad + (int)row - 1;
                    ink[(size_t)gy * wide + gx] = 1;
                    for (int dy = -1; dy <= 1; dy++)
                        for (int dx = -1; dx <= 1; dx++)
                            rim[(size_t)(gy + dy) * wide + gx + dx] = 1;
                }
            }
            cx += glyph[0];
        }
        const float turn = angle * (3.14159265f / 128.0f), co = cosf(turn), si = sinf(turn);
        const float mx = middle.x / 16.0f, my = middle.y / 16.0f;
        const float reachX = (fabsf(co) * wide + fabsf(si) * high) * 0.5f + 1, reachY = (fabsf(si) * wide + fabsf(co) * high) * 0.5f + 1;
        const int left = std::max(0, (int)floorf(mx - reachX)), right = std::min(c_size - 1, (int)ceilf(mx + reachX));
        const int top = std::max(0, (int)floorf(my - reachY)), bottom = std::min(c_size - 1, (int)ceilf(my + reachY));
        if (right >= left && bottom >= top && !afford((uint64_t)(right - left + 1) * (bottom - top + 1) * 4))
            return;
        // how much of a buffer lies at a place between its cells (0 to 1)
        auto share = [&](const std::vector<uint8_t> &from, float u, float v) {
            const int iu = (int)floorf(u), iv = (int)floorf(v);
            if (iu < 0 || iv < 0 || iu >= wide - 1 || iv >= high - 1)
                return 0.0f;
            const float fu = u - iu, fv = v - iv;
            const uint8_t *at = &from[(size_t)iv * wide + iu];
            return (at[0] * (1 - fu) + at[1] * fu) * (1 - fv) + (at[wide] * (1 - fu) + at[wide + 1] * fu) * fv;
        };
        for (int y = top; y <= bottom; y++) {
            for (int x = left; x <= right; x++) {
                const float dx = x + 0.5f - mx, dy = y + 0.5f - my;
                // the place in the buffer, counted between the middles of its cells
                const float u = dx * co + dy * si + wide * 0.5f - 0.5f, v = -dx * si + dy * co + high * 0.5f - 0.5f;
                const float around = share(rim, u, v);
                if (around <= 0)
                    continue;
                blend(x, y, halo, (int)(std::min(1.0f, around * 1.5f) * 32.0f));
                // a little firmer than its share: thin strokes would grey out otherwise
                blend(x, y, color, (int)(std::min(1.0f, share(ink, u, v) * 1.4f) * 32.0f));
            }
        }
    }

    // text with its left top corner there; halo: a rim in that color so that it reads on top of lines
    template <size_t Rows> void text(const uint16_t font[95][Rows], int x, int y, const char *text, size_t length, uint16_t color, uint16_t halo)
    {
        if (!afford((uint64_t)length * Rows * 8 + 1))
            return;
        for (int pass = 0; pass < 2; pass++) {
            int cx = x;
            for (size_t i = 0; i < length; i++) {
                const uint8_t c = (uint8_t)text[i];
                const uint16_t *glyph = font[(c >= 32 && c < 127 ? c : '?') - 32];
                for (size_t row = 1; row < Rows; row++) {
                    const uint16_t bits = glyph[row];
                    if (!bits)
                        continue;
                    for (int col = 0; col < 16; col++) {
                        if (!(bits & (0x8000 >> col)))
                            continue;
                        const int gx = cx + col, gy = y + (int)row - 1;
                        if (pass == 0) {
                            for (int dy = -1; dy <= 1; dy++)
                                for (int dx = -1; dx <= 1; dx++)
                                    dot(gx + dx, gy + dy, halo);
                        } else {
                            dot(gx, gy, color);
                        }
                    }
                }
                cx += glyph[0];
            }
        }
    }

  private:
    uint16_t *px;
    uint64_t work = 0;
    bool overspent = false;
    uint64_t *counted = &work; // the tile's, or this drawing's own
    bool *warned = &overspent;
    std::vector<Edge> edges; // of the area being filled, kept for the next one
    std::vector<uint32_t> active; // those that cross the row being filled
    std::vector<uint32_t> order;  // all of them by their first row
    std::vector<uint32_t> starts; // where the edges of each row begin in it, while it is laid out
};

uint32_t get32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

// past a feature that is not drawn
void skip(Reader &in, uint8_t kind)
{
    if (kind >= 64) {
        in.zigzag();
        in.zigzag();
        in.bytes(3);
        in.varint();
        in.bytes(in.byte());
        return;
    }
    if (kind >= VectorMap::Contour20 && kind <= VectorMap::Contour500)
        in.varint();
    const uint32_t count = in.varint();
    for (uint32_t i = 0; i < count && in.good(); i++) {
        in.varint();
        in.varint();
    }
}
} // namespace

VectorMap::Tile::Tile()
{
    oneTileWork = 0;
    oneTileWarned = false;
    oneTileOpen = true;
}

VectorMap::Tile::~Tile()
{
    oneTileOpen = false;
}

uint32_t VectorMap::mostWork(void)
{
    return tileWork.exchange(0, std::memory_order_relaxed);
}

uint16_t VectorMap::groundColor(bool dark)
{
    return rgb((dark ? c_dark : c_light).ground);
}

bool VectorMap::setColor(bool dark, const char *name, uint32_t color)
{
    uint32_t *values = &(dark ? c_dark : c_light).ground;
    for (size_t i = 0; i < sizeof(c_colorNames) / sizeof(c_colorNames[0]); i++) {
        if (strcmp(name, c_colorNames[i]) == 0) {
            values[i] = color & 0xFFFFFF;
            return true;
        }
    }
    return false;
}

bool VectorMap::open(Read read)
{
    close();
    reader = std::move(read);
    uint8_t head[28];
    if (!reader || !reader(0, head, sizeof(head)) || memcmp(head, "JMVM", 4) != 0 || get16(head + 4) != 4)
        return false;
    const uint16_t count = get16(head + 6);
    if (count == 0 || count > 8)
        return false;
    south = (int32_t)get32(head + 8);
    west = (int32_t)get32(head + 12);
    north = (int32_t)get32(head + 16);
    east = (int32_t)get32(head + 20);
    lowZoom = head[24];
    pieceOf = get16(head + 26);
    highZoom = std::min<uint8_t>(head[25] + c_overZoom, 19);
    for (uint16_t i = 0; i < count; i++) {
        uint8_t raw[20];
        if (!reader(28 + 20 * i, raw, sizeof(raw)))
            return false;
        Level level;
        level.cellZoom = raw[0];
        level.firstZoom = raw[1];
        level.lastZoom = raw[2];
        level.x0 = get32(raw + 4);
        level.y0 = get32(raw + 8);
        level.columns = get16(raw + 12);
        level.rows = get16(raw + 14);
        level.directory = get32(raw + 16);
        if (level.cellZoom > 16 || level.firstZoom < level.cellZoom || level.lastZoom < level.firstZoom || !level.columns || !level.rows)
            return false;
        levels.push_back(level);
    }
    opened = true;
    return true;
}

void VectorMap::close(void)
{
    opened = false;
    levels.clear();
    for (Cell &c : cells) {
        c.level = 0xFF;
        std::vector<uint8_t>().swap(c.data);
    }
    for (Cell &c : names) {
        c.level = 0xFF;
        std::vector<uint8_t>().swap(c.data);
    }
    for (Entry &e : entries)
        e.level = 0xFF;
}

void VectorMap::center(double &latitude, double &longitude) const
{
    latitude = (south * 0.5 + north * 0.5) * 1e-7;
    longitude = (west * 0.5 + east * 0.5) * 1e-7;
}

/**
 * What the directory says about a cell: where it is and how long. The last few are kept: maps that share a
 * border ask each other for every tile there.
 */
bool VectorMap::entryOf(uint8_t level, uint32_t x, uint32_t y, uint8_t *entry)
{
    const Level &l = levels[level];
    if (x < l.x0 || y < l.y0 || x >= l.x0 + l.columns || y >= l.y0 + l.rows)
        return false;
    for (const Entry &e : entries) {
        if (e.level == level && e.x == x && e.y == y) {
            memcpy(entry, e.raw, 12);
            return true;
        }
    }
    const uint32_t index = (y - l.y0) * l.columns + (x - l.x0);
    if (!reader(l.directory + 12 * index, entry, 12))
        return false;
    Entry &e = entries[nextEntry++ % c_entries];
    e.level = level;
    e.x = x;
    e.y = y;
    memcpy(e.raw, entry, 12);
    return true;
}

int VectorMap::levelOf(uint8_t z) const
{
    // the level that serves this zoom; past the last zoom of the finest one, that one
    int which = -1;
    for (size_t i = 0; i < levels.size(); i++) {
        if (z >= levels[i].firstZoom && z <= levels[i].lastZoom)
            which = (int)i;
    }
    if (which < 0) {
        for (size_t i = 0; i < levels.size(); i++) {
            if (z > levels[i].lastZoom && (which < 0 || levels[i].cellZoom > levels[which].cellZoom))
                which = (int)i;
        }
    }
    return which;
}

bool VectorMap::whole(uint8_t z) const
{
    const int which = opened ? levelOf(z) : -1;
    return which >= 0 && levels[which].cellZoom >= c_wholeCells;
}

uint32_t VectorMap::weight(uint8_t z, uint32_t x, uint32_t y, int dx, int dy)
{
    const int which = opened ? levelOf(z) : -1;
    if (which < 0 || z < levels[which].cellZoom)
        return 0;
    const int shift = z - levels[which].cellZoom;
    // a map draws nothing into a tile whose own cell lies outside of its rows and columns (see render()),
    // names of the cells next to it neither: it must not be the one to draw those
    const Level &level = levels[which];
    const uint32_t cx = x >> shift, cy = y >> shift;
    if (cx < level.x0 || cy < level.y0 || cx >= level.x0 + level.columns || cy >= level.y0 + level.rows)
        return 0;
    uint8_t entry[12];
    if (!entryOf((uint8_t)which, cx + dx, cy + dy, entry))
        return 0;
    return get32(entry + 4) + get32(entry + 8);
}

uint32_t VectorMap::collect(uint8_t kind, double mx, double my, int dx, int dy, std::vector<double> &out)
{
    if (!opened || kind >= 64)
        return 0;
    size_t which = 0;
    for (size_t i = 1; i < levels.size(); i++) {
        if (levels[i].cellZoom > levels[which].cellZoom)
            which = i;
    }
    const double across = (double)(1u << levels[which].cellZoom);
    if (mx < 0 || my < 0 || mx >= 1 || my >= 1)
        return 0;
    const uint32_t cx = (uint32_t)(mx * across) + dx, cy = (uint32_t)(my * across) + dy;
    uint8_t entry[12];
    if (!entryOf((uint8_t)which, cx, cy, entry))
        return 0;
    const uint32_t weight = get32(entry + 4) + get32(entry + 8);
    const std::vector<uint8_t> *data = weight ? cell((uint8_t)which, cx, cy, false) : nullptr;
    if (!data)
        return weight;
    Reader in(data->data(), data->size());
    const size_t most = out.size() + c_maxCollected;
    while (in.more() && out.size() < most) {
        const uint8_t found = in.byte();
        if (found != kind) {
            skip(in, found);
            continue;
        }
        const uint32_t count = in.varint();
        if (count > 100000)
            break;
        int32_t ux = 0, uy = 0;
        double beforeX = 0, beforeY = 0;
        for (uint32_t i = 0; i < count && in.good() && out.size() < most; i++) {
            ux = (int32_t)((uint32_t)ux + (uint32_t)in.zigzag()); // wrapping: a hostile file can step past the range
            uy = (int32_t)((uint32_t)uy + (uint32_t)in.zigzag());
            const double x = (cx + ux / (double)c_extent) / across, y = (cy + uy / (double)c_extent) / across;
            if (i) {
                out.push_back(beforeX);
                out.push_back(beforeY);
                out.push_back(x);
                out.push_back(y);
            }
            beforeX = x;
            beforeY = y;
        }
    }
    return weight;
}

/**
 * The features of a cell, from the few that are kept or from the file. Null when the file has none there.
 */
const std::vector<uint8_t> *VectorMap::cell(uint8_t level, uint32_t x, uint32_t y, bool wantNames)
{
    const Level &l = levels[level];
    if (x < l.x0 || y < l.y0 || x >= l.x0 + l.columns || y >= l.y0 + l.rows)
        return nullptr;
    Cell *kept = wantNames ? names : cells;
    const size_t count = wantNames ? c_names : c_cells;
    tick++;
    Cell *oldest = &kept[0];
    for (size_t i = 0; i < count; i++) {
        Cell &c = kept[i];
        if (c.level == level && c.x == x && c.y == y) {
            c.used = tick;
            return c.data.empty() ? nullptr : &c.data;
        }
        if (c.used < oldest->used)
            oldest = &c;
    }
    uint8_t entry[12];
    if (!entryOf(level, x, y, entry))
        return nullptr;
    const uint32_t lines = get32(entry + 4);
    const uint32_t offset = get32(entry) + (wantNames ? lines : 0), length = wantNames ? get32(entry + 8) : lines;
    oldest->level = level;
    oldest->x = x;
    oldest->y = y;
    oldest->used = tick;
    oldest->data.clear();
    if (length == 0 || length > c_maxCell)
        return nullptr;
    // the length is the file's: when the memory is not there for it, the cell is left out, rather than an abort
#if defined(__cpp_exceptions)
    try {
        oldest->data.resize(length);
    } catch (const std::bad_alloc &) {
        return nullptr;
    }
#else
    oldest->data.resize(length);
#endif
    if (!reader(offset, oldest->data.data(), length)) {
        oldest->data.clear();
        return nullptr;
    }
    return &oldest->data;
}

bool VectorMap::render(uint8_t z, uint32_t x, uint32_t y, uint16_t *pixels, bool dark, const Layers &layers, uint8_t parts,
                       const Mine *mine)
{
    if (!opened || !pixels || z < lowZoom || z > highZoom)
        return false;
    const int which = levelOf(z);
    if (which < 0)
        return false;
    const Level &level = levels[which];
    const int shift = z - level.cellZoom; // the tile is this many halvings of its cell
    if (shift < 0 || shift > 8)
        return false;
    const uint32_t cx = x >> shift, cy = y >> shift;
    if (cx < level.x0 || cy < level.y0 || cx >= level.x0 + level.columns || cy >= level.y0 + level.rows)
        return false;

    const Palette &palette = dark ? c_dark : c_light;
    Canvas canvas(pixels);
    if (parts & Ground)
        canvas.fill(rgb(palette.ground));

    // where the tile begins in its cell, in units; a unit is 2^shift / 16 pixels
    const int32_t originX = (int32_t)((x - (cx << shift)) * (uint32_t)(c_extent >> shift));
    const int32_t originY = (int32_t)((y - (cy << shift)) * (uint32_t)(c_extent >> shift));
    const int64_t scale = (int64_t)1 << shift;
    // units from the tile's corner times 2^shift: sixteenths of a pixel
    auto toFine = [&](int32_t ux, int32_t uy) {
        return Point{(int)(((int64_t)ux - originX) * scale), (int)(((int64_t)uy - originY) * scale)};
    };
    auto floor16 = [](int v) { return v >= 0 ? v / 16 : -((15 - v) / 16); };

    const std::vector<uint8_t> *data = (parts & Lines) && (!mine || (*mine)(0, 0)) ? cell((uint8_t)which, cx, cy, false) : nullptr;
    std::vector<Point> points;
    if (data) {
        // the builder has put the features of a cell in the order they are drawn in, the last on top
        Look looks[64];
        for (uint8_t kind = 0; kind < 64; kind++)
            looks[kind] = lookOf(kind, z, palette, layers);
        Reader in(data->data(), data->size());
        while (in.more() && !canvas.spent()) {
            const uint8_t kind = in.byte();
            if (kind >= 64 || !looks[kind].width) {
                skip(in, kind);
                continue;
            }
            const Look &look = looks[kind];
            if (kind >= Contour20 && kind <= Contour500)
                in.varint();
            const uint32_t count = in.varint();
            if (count > 100000)
                break;
            int32_t ux = 0, uy = 0;
            if (kind == Water) {
                points.clear();
                for (uint32_t i = 0; i < count && in.good(); i++) {
                    ux = (int32_t)((uint32_t)ux + (uint32_t)in.zigzag()); // wrapping: a hostile file can step past the range
                    uy = (int32_t)((uint32_t)uy + (uint32_t)in.zigzag());
                    points.push_back(toFine(ux, uy));
                }
                if (in.good()) {
                    canvas.area(points, look.color);
                    // and a soft rim
                    float phase = 0;
                    for (size_t i = 0; i < points.size(); i++)
                        canvas.line(points[i], points[(i + 1) % points.size()], look, phase);
                }
                continue;
            }
            float phase = 0;
            Point before{0, 0};
            for (uint32_t i = 0; i < count && in.good(); i++) {
                ux = (int32_t)((uint32_t)ux + (uint32_t)in.zigzag()); // wrapping: a hostile file can step past the range
                uy = (int32_t)((uint32_t)uy + (uint32_t)in.zigzag());
                const Point now = toFine(ux, uy);
                if (i)
                    canvas.line(before, now, look, phase);
                before = now;
            }
        }
    }

    if (layers.names && (parts & Names)) {
        // names: those of the cell, and those of the cells next to it that reach into this tile
        const int32_t reach = (int32_t)((c_nameReach * 16) / scale) + 1; // in units
        const int32_t span = c_extent >> shift;
        for (int dy = -1; dy <= 1; dy++) {
            for (int dx = -1; dx <= 1; dx++) {
                if (dx < 0 && originX > reach)
                    continue;
                if (dx > 0 && originX + span < c_extent - reach)
                    continue;
                if (dy < 0 && originY > reach)
                    continue;
                if (dy > 0 && originY + span < c_extent - reach)
                    continue;
                if (mine && !(*mine)(dx, dy))
                    continue;
                const std::vector<uint8_t> *from = cell((uint8_t)which, cx + dx, cy + dy, true);
                if (!from)
                    continue;
                Reader in(from->data(), from->size());
                while (in.more() && !canvas.spent()) {
                    const uint8_t kind = in.byte();
                    if (kind < 64) {
                        skip(in, kind);
                        continue;
                    }
                    const int32_t ux = in.zigzag() + dx * c_extent, uy = in.zigzag() + dy * c_extent;
                    const uint8_t fromZoom = in.byte(), toZoom = in.byte();
                    const int8_t angle = (int8_t)in.byte();
                    const uint32_t number = in.varint();
                    const uint8_t length = in.byte();
                    const char *text = (const char *)in.bytes(length);
                    if (!in.good() || !text)
                        break;
                    // the builder has settled at which zooms a name has room, and how it lies there
                    if (z < fromZoom || z > toZoom || (kind == ContourName && !layers.contours))
                        continue;
                    const Point fine = toFine(ux, uy);
                    const Point at{floor16(fine.x), floor16(fine.y)};
                    if (at.x < -c_nameReach || at.y < -c_nameReach || at.x > c_size + c_nameReach || at.y > c_size + c_nameReach)
                        continue;
                    const uint16_t ink = rgb(kind == WaterName ? palette.waterLine : palette.text), rim = rgb(palette.halo);
                    const bool large = (kind == City || kind == Town) && z >= 10;
                    if (kind == ContourName) {
                        // the height of a contour line, lying in the line
                        char line[12];
                        const int n = snprintf(line, sizeof(line), "%u", (unsigned)number);
                        canvas.turned(vectormapfont::small, fine, angle, line, (size_t)n, rgb(palette.contourMain), rim);
                    } else if (angle != 0 && !large) {
                        canvas.turned(vectormapfont::small, fine, angle, text, length, ink, rim);
                    } else if (kind == Peak) {
                        // a small triangle where the top is, the name under it
                        for (int row = 0; row < 4; row++)
                            for (int col = -row; col <= row; col++)
                                canvas.dot(at.x + col, at.y - 2 + row, ink);
                        char line[64];
                        // snprintf tells the length asked for, which a long name takes past the buffer
                        int n = snprintf(line, sizeof(line), "%.*s", (int)length, text);
                        n = std::max(0, std::min<int>(n, (int)sizeof(line) - 1));
                        if (number && z >= 14)
                            n += snprintf(line + n, sizeof(line) - n, " %u'", (unsigned)number);
                        n = std::min<int>(n, (int)sizeof(line) - 1);
                        const int w = Canvas::textWidth(vectormapfont::small, line, (size_t)n);
                        canvas.text(vectormapfont::small, at.x - w / 2, at.y + 4, line, (size_t)n, ink, rim);
                    } else if (large) {
                        const int w = Canvas::textWidth(vectormapfont::large, text, length);
                        canvas.text(vectormapfont::large, at.x - w / 2, at.y - vectormapfont::largeHeight / 2, text, length, ink, rim);
                    } else {
                        const int w = Canvas::textWidth(vectormapfont::small, text, length);
                        canvas.text(vectormapfont::small, at.x - w / 2, at.y - vectormapfont::smallHeight / 2, text, length, ink, rim);
                    }
                }
            }
        }
    }
    return true;
}

// -------- Mapbox vector tiles: OpenFreeMap (OpenMapTiles) and Contournado's contour lines --------

namespace
{
// a feature of a vector tile, as far as the drawing needs it
struct MvtFeature {
    uint8_t kind;
    uint8_t rank;           // where it comes in the order of drawing (rankOf)
    uint8_t type;           // 1 point, 2 line, 3 polygon
    const uint8_t *geometry; // packed commands
    uint32_t geometryLength;
    uint16_t extent;
    const char *label; // places, peaks, waters, street numbers: UTF-8 in the tile, made ASCII when drawn
    uint32_t labelLength;
    int32_t number; // the height of a peak or a contour line, feet
    const char *ref; // the number of a road
    uint32_t refLength;
    uint8_t road; // the kind of the road a name is of
};

// the order of drawing, the last on top
int rankOf(uint8_t kind)
{
    static const uint8_t order[] = {VectorMap::Water, VectorMap::Building, VectorMap::Contour20, VectorMap::Contour100, VectorMap::Contour500, VectorMap::Stream,
                                    VectorMap::River, VectorMap::Coast, VectorMap::Boundary, VectorMap::StateLine, VectorMap::NationLine,
                                    VectorMap::Path, VectorMap::Track, VectorMap::Service, VectorMap::Rail, VectorMap::Minor,
                                    VectorMap::Secondary, VectorMap::Primary, VectorMap::Motorway};
    for (size_t i = 0; i < sizeof(order); i++)
        if (order[i] == kind)
            return (int)i;
    // the names, the most important first: one that has no room next to those before it is left out
    switch (kind) {
    case VectorMap::City:
        return 100;
    case VectorMap::Town:
        return 101;
    case VectorMap::Village:
        return 102;
    case VectorMap::Peak:
        return 103;
    case VectorMap::RoadName:
        return 110; // and up to 119 by the road, see nameRank
    case VectorMap::WaterName:
        return 114;
    default:
        return 120;
    }
}

uint8_t nameRank(uint8_t road)
{
    switch (road) {
    case VectorMap::Motorway:
        return 110;
    case VectorMap::Primary:
        return 111;
    case VectorMap::Secondary:
        return 112;
    case VectorMap::Minor:
        return 113;
    case VectorMap::Path:
    case VectorMap::Track:
        return 115;
    default:
        return 116;
    }
}

// the first zoom at which the names of such roads are shown; before it a road with a number has that
uint8_t nameZoom(uint8_t road)
{
    switch (road) {
    case VectorMap::Motorway:
    case VectorMap::Primary:
        return 13;
    case VectorMap::Secondary:
        return 13;
    case VectorMap::Minor:
        return 14;
    default:
        return 15;
    }
}

// Where names are in a tile already, in squares of 4 pixels: the next one goes where there is room
class Taken
{
  public:
    // the squares under a strip of that length and height around a place, turned; mark: take them. True: all were free
    bool strip(float x, float y, float co, float si, int length, int height, bool mark)
    {
        bool free = true;
        for (float along = -length * 0.5f; along <= length * 0.5f + 2; along += 3) {
            for (float across = -height * 0.5f; across <= height * 0.5f + 2; across += 3) {
                const int cx = (int)floorf((x + along * co - across * si) / 4), cy = (int)floorf((y + along * si + across * co) / 4);
                if ((unsigned)cx >= c_squares || (unsigned)cy >= c_squares)
                    continue;
                if (mark)
                    rows[cy] |= 1ull << cx;
                else if (rows[cy] >> cx & 1)
                    free = false;
            }
        }
        return free;
    }

  private:
    static constexpr unsigned c_squares = c_size / 4;
    uint64_t rows[c_squares] = {};
};

/**
 * A place for a name of that width on a line (sixteenths of a pixel): a stretch that is nearly straight, whole inside
 * the tile, and free. Of those the one nearest to the middle of the tile. angle in 256ths of a turn, never upside down.
 */
bool placeOnLine(const std::vector<Point> &line, int width, Taken &taken, Point &middle, int8_t &angle)
{
    constexpr int height = 11;
    // how far along the line each of its points is
    std::vector<float> at(line.size(), 0);
    for (size_t i = 1; i < line.size(); i++)
        at[i] = at[i - 1] + hypotf((line[i].x - line[i - 1].x) / 16.0f, (line[i].y - line[i - 1].y) / 16.0f);
    const float all = at.empty() ? 0 : at.back();
    if (all < width * 0.9f)
        return false; // a name longer than its road says nothing
    size_t from = 0, to = 0;
    auto pointAt = [&](float along, size_t &hint, float &x, float &y) {
        while (hint + 2 < line.size() && at[hint + 1] < along)
            hint++;
        const float span = at[hint + 1] - at[hint], part = span > 0 ? std::min(1.0f, std::max(0.0f, (along - at[hint]) / span)) : 0;
        x = (line[hint].x + (line[hint + 1].x - line[hint].x) * part) / 16.0f;
        y = (line[hint].y + (line[hint + 1].y - line[hint].y) * part) / 16.0f;
    };
    // a long line that is mostly outside is walked in longer steps: no more than 400 of them
    const float room = std::max(0.0f, all - width), step = std::max(6.0f, room / 400);
    float best = 1e9f;
    for (float along = 0; along <= room; along += step) {
        float ax, ay, bx, by;
        pointAt(along, from, ax, ay);
        pointAt(along + width, to, bx, by);
        const float x = (ax + bx) * 0.5f, y = (ay + by) * 0.5f;
        if (x < 0 || y < 0 || x > c_size || y > c_size)
            continue;
        const float chord = hypotf(bx - ax, by - ay);
        if (chord < width * 0.94f)
            continue; // the road bends too much under it
        float co = (bx - ax) / chord, si = (by - ay) / chord;
        if (co < 0 || (co < 0.01f && si > 0))
            co = -co, si = -si;
        const float reachX = (fabsf(co) * width + fabsf(si) * height) * 0.5f + 2, reachY = (fabsf(si) * width + fabsf(co) * height) * 0.5f + 2;
        if (x - reachX < 0 || y - reachY < 0 || x + reachX > c_size || y + reachY > c_size)
            continue; // cut at the edge of the tile
        const float far = hypotf(x - c_size / 2, y - c_size / 2);
        if (far >= best || !taken.strip(x, y, co, si, width + 4, height, false))
            continue;
        best = far;
        middle = {(int)(x * 16), (int)(y * 16)};
        angle = (int8_t)lroundf(atan2f(si, co) * (128.0f / 3.14159265f));
    }
    if (best > 1e8f)
        return false;
    const float turn = angle * (3.14159265f / 128.0f);
    taken.strip(middle.x / 16.0f, middle.y / 16.0f, cosf(turn), sinf(turn), width + 4, height, true);
    return true;
}

// UTF-8 to what the map font has: accents dropped from the Latin letters, anything else left out; no more
// than most letters (what a label has room for), however long the text in the tile
std::string asciiOf(const char *text, size_t length, size_t most)
{
    static const char latin1[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";
    std::string out;
    for (size_t i = 0; i < length && out.size() < most; i++) {
        const uint8_t c = (uint8_t)text[i];
        if (c < 0x80) {
            out += (char)c;
        } else if ((c == 0xC3) && i + 1 < length) {
            const uint8_t d = (uint8_t)text[++i];
            if (d >= 0x80 && d <= 0xBF)
                out += latin1[d - 0x80];
        } else if ((c & 0xE0) == 0xC0) {
            i += 1;
        } else if ((c & 0xF0) == 0xE0) {
            i += 2;
        } else if ((c & 0xF8) == 0xF0) {
            i += 3;
        }
    }
    return out;
}

struct MvtValue {
    const char *text = nullptr;
    uint32_t length = 0;
    double number = 0;
    bool isNumber = false;
    bool isTrue = false;
    bool isFalse = false; // there, and false
    bool is(const char *what) const { return text && length == strlen(what) && memcmp(text, what, length) == 0; }
};

MvtValue valueOf(const uint8_t *data, uint32_t size)
{
    MvtValue v;
    Reader in(data, size);
    // a value has one field set: only the first is read, so that a value padded out with more of them costs
    // no more for every tag that points at it
    if (in.more()) {
        const uint32_t key = in.varint(), field = key >> 3, wire = key & 7;
        if (field == 1 && wire == 2) {
            v.length = in.varint();
            v.text = (const char *)in.bytes(v.length);
        } else if (field == 2 && wire == 5) {
            const uint8_t *b = in.bytes(4);
            float f = 0;
            if (b)
                memcpy(&f, b, 4);
            v.number = f;
            v.isNumber = true;
        } else if (field == 3 && wire == 1) {
            const uint8_t *b = in.bytes(8);
            double d = 0;
            if (b)
                memcpy(&d, b, 8);
            v.number = d;
            v.isNumber = true;
        } else if ((field == 4 || field == 5) && wire == 0) {
            v.number = (double)(int64_t)in.varint64();
            v.isNumber = true;
        } else if (field == 6 && wire == 0) {
            const uint64_t z = in.varint64();
            v.number = (double)((int64_t)(z >> 1) ^ -(int64_t)(z & 1));
            v.isNumber = true;
        } else if (field == 7 && wire == 0) {
            v.isTrue = in.varint() != 0;
            v.isFalse = !v.isTrue;
        } else {
            in.skipField(wire);
        }
    }
    return v;
}
} // namespace

bool VectorMap::renderMvt(const uint8_t *data, size_t size, uint8_t tz, uint32_t tx, uint32_t ty, uint8_t z, uint32_t x, uint32_t y,
                          uint16_t *pixels, bool dark, const Layers &layers, uint8_t parts)
{
#if defined(__cpp_exceptions)
    // what is read from the tile is held in vectors: when the memory is not there for them, no tile rather than an
    // abort (without exceptions the caps on features, layers and geometry keep them to a few MB)
    try {
        return drawMvt(data, size, tz, tx, ty, z, x, y, pixels, dark, layers, parts);
    } catch (const std::bad_alloc &) {
        ILOG_WARN("vector tile %u/%u/%u: no memory to draw it", (unsigned)tz, (unsigned)tx, (unsigned)ty);
        return false;
    }
#else
    return drawMvt(data, size, tz, tx, ty, z, x, y, pixels, dark, layers, parts);
#endif
}

bool VectorMap::drawMvt(const uint8_t *data, size_t size, uint8_t tz, uint32_t tx, uint32_t ty, uint8_t z, uint32_t x, uint32_t y,
                        uint16_t *pixels, bool dark, const Layers &layers, uint8_t parts)
{
    if (!data || !pixels || z < tz || z - tz > 8 || (x >> (z - tz)) != tx || (y >> (z - tz)) != ty)
        return false;
    const int shift = z - tz;
    const Palette &palette = dark ? c_dark : c_light;
    Canvas canvas(pixels);
    if (parts & Ground)
        canvas.fill(rgb(palette.ground));

    // the features to draw, layer by layer
    std::vector<MvtFeature> features;
    Reader tile(data, size);
    while (tile.more() && features.size() < c_maxFeatures) {
        const uint32_t key = tile.varint();
        if ((key >> 3) != 3 || (key & 7) != 2) {
            tile.skipField(key & 7);
            continue;
        }
        const uint32_t layerLength = tile.varint();
        const uint8_t *layerData = tile.bytes(layerLength);
        if (!layerData)
            break;
        // first the name, the keys, the values and where the features are
        const char *layerName = "";
        uint32_t layerNameLength = 0;
        uint32_t extent = 4096;
        std::vector<std::pair<const char *, uint32_t>> keys;
        std::vector<std::pair<const uint8_t *, uint32_t>> values, raw;
        Reader layer(layerData, layerLength);
        while (layer.more()) {
            const uint32_t k = layer.varint(), field = k >> 3, wire = k & 7;
            if (field == 1 && wire == 2) {
                layerNameLength = layer.varint();
                layerName = (const char *)layer.bytes(layerNameLength);
            } else if (field == 2 && wire == 2) {
                const uint32_t n = layer.varint();
                const uint8_t *bytes = layer.bytes(n);
                if (raw.size() < c_maxLayerItems)
                    raw.push_back({bytes, n});
            } else if (field == 3 && wire == 2) {
                const uint32_t n = layer.varint();
                const char *bytes = (const char *)layer.bytes(n);
                if (keys.size() < c_maxLayerItems)
                    keys.push_back({bytes, n});
            } else if (field == 4 && wire == 2) {
                const uint32_t n = layer.varint();
                const uint8_t *bytes = layer.bytes(n);
                if (values.size() < c_maxLayerItems)
                    values.push_back({bytes, n});
            } else if (field == 5 && wire == 0) {
                extent = layer.varint();
            } else {
                layer.skipField(wire);
            }
        }
        if (!layer.good() || !layerName || extent == 0 || extent > 65535)
            continue;
        auto named = [&](const char *what) { return layerNameLength == strlen(what) && memcmp(layerName, what, layerNameLength) == 0; };
        const bool contours = named("contours"), water = named("water"), waterway = named("waterway"),
                   transportation = named("transportation"), boundary = named("boundary"), place = named("place"),
                   peak = named("mountain_peak"), waterName = named("water_name"), building = named("building"),
                   houseNumber = named("housenumber"), roadName = named("transportation_name");
        if (!(contours || water || waterway || transportation || boundary || place || peak || waterName || building || houseNumber || roadName))
            continue;
        // the lines and the names are drawn in passes of their own: what is not of this one is not read
        const bool isName = place || peak || waterName || houseNumber || roadName;
        if (!(parts & (isName ? Names : Lines)))
            continue;
        if (roadName && !layers.names)
            continue;
        if ((building || houseNumber) && (!layers.structures || z < 15))
            continue; // a town's worth of shapes for nothing
        const size_t layerStart = features.size();
        bool metric = false; // contour lines at whole meters, not at every 20 feet
        for (const auto &one : raw) {
            if (features.size() >= c_maxFeatures)
                break;
            if (!one.first)
                continue;
            MvtFeature f{0, 0, 0, nullptr, 0, (uint16_t)extent, nullptr, 0, 0, nullptr, 0, 0};
            const uint8_t *tags = nullptr;
            uint32_t tagsLength = 0;
            Reader feature(one.first, one.second);
            while (feature.more()) {
                const uint32_t k = feature.varint(), field = k >> 3, wire = k & 7;
                if (field == 2 && wire == 2) {
                    tagsLength = feature.varint();
                    tags = feature.bytes(tagsLength);
                } else if (field == 3 && wire == 0) {
                    f.type = (uint8_t)feature.varint();
                } else if (field == 4 && wire == 2) {
                    f.geometryLength = feature.varint();
                    f.geometry = feature.bytes(f.geometryLength);
                } else {
                    feature.skipField(wire);
                }
            }
            if (!feature.good() || !f.geometry)
                continue;
            // the tags this drawing reads
            MvtValue cls, name, latin, ele, eleFt, idx, level, maritime, number, ref;
            Reader tagReader(tags ? tags : (const uint8_t *)"", tagsLength);
            while (tags && tagReader.more()) {
                const uint32_t k = tagReader.varint(), v = tagReader.varint();
                if (k >= keys.size() || v >= values.size() || !keys[k].first || values[v].second > c_maxValueBytes)
                    continue;
                const std::pair<const char *, uint32_t> &key = keys[k];
                auto keyIs = [&](const char *what) { return key.second == strlen(what) && memcmp(key.first, what, key.second) == 0; };
                if (keyIs("class"))
                    cls = valueOf(values[v].first, values[v].second);
                else if (keyIs("name"))
                    name = valueOf(values[v].first, values[v].second);
                else if (keyIs("name:latin"))
                    latin = valueOf(values[v].first, values[v].second);
                else if (keyIs("ele"))
                    ele = valueOf(values[v].first, values[v].second);
                else if (keyIs("ele_ft"))
                    eleFt = valueOf(values[v].first, values[v].second);
                else if (keyIs("idx"))
                    idx = valueOf(values[v].first, values[v].second);
                else if (keyIs("admin_level"))
                    level = valueOf(values[v].first, values[v].second);
                else if (keyIs("maritime"))
                    maritime = valueOf(values[v].first, values[v].second);
                else if (keyIs("housenumber"))
                    number = valueOf(values[v].first, values[v].second);
                else if (keyIs("ref"))
                    ref = valueOf(values[v].first, values[v].second);
            }
            if (contours) {
                // Contournado: ele in feet, idx on every fifth line (the hundreds, or every 50 m). A height that is no
                // multiple of 20 feet, or an idx that does not go with the hundreds, tells a layer in meters
                const int32_t feet = std::fabs(ele.number) < 1e6 ? (int32_t)lround(ele.number) : 0;
                f.number = feet;
                metric = metric || feet % 20 != 0 || (feet % 100 == 0 ? idx.isFalse : idx.isTrue);
                f.kind = feet % 500 == 0 ? Contour500 : (idx.isTrue || feet % 100 == 0) ? Contour100 : Contour20;
            } else if (water) {
                f.kind = f.type == 3 ? Water : 0;
            } else if (building) {
                f.kind = f.type == 3 ? Building : 0;
            } else if (houseNumber) {
                if (!number.text || f.type != 1)
                    continue;
                f.label = number.text, f.labelLength = number.length;
                f.kind = HouseNumber;
            } else if (waterway) {
                f.kind = (cls.is("river") || cls.is("canal")) ? River : Stream;
            } else if (transportation || roadName) {
                uint8_t road = 0;
                if (cls.is("motorway") || cls.is("trunk"))
                    road = Motorway;
                else if (cls.is("primary"))
                    road = Primary;
                else if (cls.is("secondary") || cls.is("tertiary"))
                    road = Secondary;
                else if (cls.is("minor"))
                    road = Minor;
                else if (cls.is("service"))
                    road = Service;
                else if (cls.is("track"))
                    road = Track;
                else if (cls.is("path"))
                    road = Path;
                else if (cls.is("rail") || cls.is("transit"))
                    road = Rail;
                f.kind = road;
                if (roadName) {
                    // no name for a road that is not drawn, nor before there is room for it
                    const MvtValue &label = latin.text ? latin : name;
                    const bool named = label.text && z >= nameZoom(road);
                    const bool numbered = ref.text && ref.length <= 8 && road >= Motorway && road <= Secondary;
                    if (!road || road == Rail || f.type != 2 || !(named || numbered) ||
                        !(road == Track || road == Path ? layers.trails : layers.roads))
                        continue;
                    if (named)
                        f.label = label.text, f.labelLength = label.length;
                    if (numbered)
                        f.ref = ref.text, f.refLength = ref.length;
                    f.road = road;
                    f.kind = RoadName;
                }
            } else if (boundary) {
                const int admin = (int)level.number;
                if (maritime.number != 0 || maritime.isTrue)
                    f.kind = 0;
                else
                {
                    // zoomed out only the bigger borders: counties and towns would cover the map
                    const int deepest = z < 7 ? 4 : z < 10 ? 6 : 8;
                    f.kind = admin > deepest ? 0 : admin <= 2 ? NationLine : admin <= 4 ? StateLine : Boundary;
                }
            } else if (place || peak || waterName) {
                const MvtValue &label = latin.text ? latin : name;
                if (!label.text || f.type != 1)
                    continue;
                f.label = label.text, f.labelLength = label.length;
                if (peak) {
                    f.kind = Peak;
                    f.number = (int32_t)eleFt.number;
                } else if (waterName) {
                    f.kind = WaterName;
                } else if (cls.is("city")) {
                    f.kind = City;
                } else if (cls.is("town")) {
                    f.kind = Town;
                } else if (cls.is("village") || cls.is("hamlet")) {
                    f.kind = Village;
                }
            }
            if (f.kind) {
                f.rank = f.kind == RoadName ? nameRank(f.road) : (uint8_t)rankOf(f.kind);
                features.push_back(f);
            }
        }
        // lines every 10 m: every 50 m stronger, every 250 m strongest. Feet rounded to a whole number still give
        // back the meter they came from
        for (size_t i = layerStart; metric && i < features.size(); i++) {
            const int32_t meters = (int32_t)lround(features[i].number * 0.3048);
            features[i].kind = meters % 250 == 0 ? Contour500 : meters % 50 == 0 ? Contour100 : Contour20;
            features[i].rank = (uint8_t)rankOf(features[i].kind);
        }
    }

    // where tile z/x/y lies in the vector tile, in its units, and from there to sixteenths of a pixel
    std::stable_sort(features.begin(), features.end(), [](const MvtFeature &a, const MvtFeature &b) { return a.rank < b.rank; });
    Look looks[64];
    for (uint8_t kind = 0; kind < 64; kind++)
        looks[kind] = lookOf(kind, z, palette, layers);
    bool drawn = false;
    Rings rings;
    Taken taken;
    std::vector<Point> road;
    std::vector<std::string> roadsNamed; // each road once a tile, however many pieces it is in
    const int64_t scale = (int64_t)1 << shift;
    // the name of a road along it, or its number in a frame
    auto nameRoad = [&](const MvtFeature &f) {
        if (!canvas.afford((uint64_t)f.labelLength + f.geometryLength + 64))
            return false;
        std::string name = f.label ? asciiOf(f.label, f.labelLength, c_labelLetters) : "";
        const bool framed = name.empty();
        if (framed && f.ref)
            name = asciiOf(f.ref, f.refLength, c_labelLetters);
        if (name.empty() || std::find(roadsNamed.begin(), roadsNamed.end(), name) != roadsNamed.end())
            return false;
        const int64_t span = f.extent, subX = (int64_t)(x - (tx << shift)), subY = (int64_t)(y - (ty << shift));
        const int width = Canvas::textWidth(vectormapfont::small, name.c_str(), name.size());
        bool done = false;
        Point middle{0, 0};
        int8_t angle = 0;
        auto place = [&]() {
            if (done || road.size() < 2)
                return;
            int left = INT32_MAX, right = INT32_MIN, top = INT32_MAX, bottom = INT32_MIN;
            for (const Point &p : road)
                left = std::min(left, p.x), right = std::max(right, p.x), top = std::min(top, p.y), bottom = std::max(bottom, p.y);
            if (right < 0 || bottom < 0 || left > c_size * 16 || top > c_size * 16 || !canvas.afford((uint64_t)road.size() * 4 + 4000))
                return; // the road is not in this part of the tile
            if (!framed) {
                done = placeOnLine(road, width, taken, middle, angle);
                return;
            }
            // a number lies level, somewhere on the road: also between its points, which may be far apart
            float best = 1e9f;
            for (size_t i = 1; i < road.size(); i++) {
                const Point &a = road[i - 1], &b = road[i];
                const int64_t reach = std::max(std::llabs((int64_t)b.x - a.x), std::llabs((int64_t)b.y - a.y));
                const int steps = (int)std::min<int64_t>(256, reach / (8 * 16) + 1);
                if (std::max(a.x, b.x) < 0 || std::max(a.y, b.y) < 0 || std::min(a.x, b.x) > c_size * 16 || std::min(a.y, b.y) > c_size * 16 ||
                    !canvas.afford((uint64_t)steps * 4))
                    continue;
                for (int k = 0; k <= steps; k++) {
                    const Point p{(int)(a.x + ((int64_t)b.x - a.x) * k / steps), (int)(a.y + ((int64_t)b.y - a.y) * k / steps)};
                    const float px = p.x / 16.0f, py = p.y / 16.0f, far = hypotf(px - c_size / 2, py - c_size / 2);
                    if (far >= best || px < width / 2 + 5 || py < 9 || px > c_size - width / 2 - 5 || py > c_size - 9 ||
                        !taken.strip(px, py, 1, 0, width + 10, 16, false))
                        continue;
                    best = far;
                    middle = p;
                }
            }
            done = best < 1e8f;
            if (done)
                taken.strip(middle.x / 16.0f, middle.y / 16.0f, 1, 0, width + 10, 16, true);
        };
        road.clear();
        Reader g(f.geometry, f.geometryLength);
        int32_t cx = 0, cy = 0;
        while (g.more() && !done) {
            const uint32_t command = g.varint(), id = command & 7, count = command >> 3;
            if (id != 1 && id != 2)
                break;
            for (uint32_t i = 0; i < count && g.good() && !done; i++) {
                cx = (int32_t)((uint32_t)cx + (uint32_t)g.zigzag());
                cy = (int32_t)((uint32_t)cy + (uint32_t)g.zigzag());
                if (id == 1) {
                    place();
                    road.clear();
                }
                if (road.size() < c_maxRingPoints)
                    road.push_back({(int)(((int64_t)cx * scale - subX * span) * 4096 / span), (int)(((int64_t)cy * scale - subY * span) * 4096 / span)});
            }
        }
        place();
        if (!done)
            return false;
        const uint16_t ink = rgb(palette.text), rim = rgb(palette.halo);
        if (framed) {
            const int left = middle.x / 16 - width / 2 - 3, top = middle.y / 16 - 6, right = left + width + 5, bottom = top + 12;
            for (int py = top; py <= bottom; py++)
                for (int px = left; px <= right; px++)
                    canvas.dot(px, py, py == top || py == bottom || px == left || px == right ? ink : rim);
            canvas.text(vectormapfont::small, left + 3, top + 2, name.c_str(), name.size(), ink, rim);
        } else if (angle == 0) {
            canvas.text(vectormapfont::small, middle.x / 16 - width / 2, middle.y / 16 - vectormapfont::smallHeight / 2, name.c_str(), name.size(), ink, rim);
        } else {
            canvas.turned(vectormapfont::small, middle, angle, name.c_str(), name.size(), ink, rim);
        }
        roadsNamed.push_back(name);
        return true;
    };
    for (const MvtFeature &f : features) {
        if (canvas.spent())
            break;
        // what is not drawn in this pass is not unpacked either
        if (f.kind < 64 && (!(parts & Lines) || !looks[f.kind].width))
            continue;
        std::string name;
        if (f.kind >= 64) {
            if (!(parts & Names) || (f.kind == HouseNumber ? !layers.structures || z < 17 : !layers.names))
                continue;
            if ((f.kind == Village && z < 12) || (f.kind == Town && z < 10) || (f.kind == Peak && z < 12) || (f.kind == WaterName && z < 12))
                continue;
            if (f.kind == RoadName) {
                if (nameRoad(f))
                    drawn = true;
                continue;
            }
            // a long label of letters the font has not is walked to its end: charged like the rest
            if (!canvas.afford((uint64_t)f.labelLength + 1))
                continue;
            name = asciiOf(f.label, f.labelLength, c_labelLetters);
            if (name.empty())
                continue;
        }
        const int64_t span = (int64_t)f.extent << 0; // units across the vector tile
        const int64_t subX = (int64_t)(x - (tx << shift)), subY = (int64_t)(y - (ty << shift));
        // fine = (u * 2^shift - sub * extent) * 4096 / extent
        auto toFine = [&](int32_t ux, int32_t uy) {
            return Point{(int)(((int64_t)ux * scale - subX * span) * 4096 / span), (int)(((int64_t)uy * scale - subY * span) * 4096 / span)};
        };
        Reader g(f.geometry, f.geometryLength);
        int32_t cx = 0, cy = 0;
        if (f.kind >= 64) {
            // a name needs only its place: the first point of the first MoveTo, after the steps before it
            bool found = false;
            Point fine{0, 0};
            while (g.more() && !found) {
                const uint32_t command = g.varint(), id = command & 7, count = command >> 3;
                if (id != 1 && id != 2) {
                    if (id != 7)
                        break;
                    continue;
                }
                for (uint32_t i = 0; i < count && g.good() && !found; i++) {
                    cx = (int32_t)((uint32_t)cx + (uint32_t)g.zigzag());
                    cy = (int32_t)((uint32_t)cy + (uint32_t)g.zigzag());
                    if (id == 1) {
                        fine = toFine(cx, cy);
                        found = true;
                    }
                }
            }
            if (!found || !canvas.afford(1))
                continue;
            // a name at a point: drawn only when it fits in the tile whole, so that it is never cut at the edge
            const Point at{fine.x >= 0 ? fine.x / 16 : -((15 - fine.x) / 16), fine.y >= 0 ? fine.y / 16 : -((15 - fine.y) / 16)};
            const uint16_t ink = rgb(f.kind == WaterName ? palette.waterLine : f.kind == HouseNumber ? 0x6B5E48 : palette.text),
                           rim = rgb(palette.halo);
            const bool large = (f.kind == City || f.kind == Town) && z >= 10;
            char line[64];
            // snprintf tells the length asked for, which a long name takes past the buffer
            int n = snprintf(line, sizeof(line), "%s", name.c_str());
            n = std::max(0, std::min<int>(n, (int)sizeof(line) - 1));
            if (f.kind == Peak && f.number && z >= 14)
                n += snprintf(line + n, sizeof(line) - n, " %d'", (int)f.number);
            n = std::min<int>(n, (int)sizeof(line) - 1);
            const int w = large ? Canvas::textWidth(vectormapfont::large, line, (size_t)n) : Canvas::textWidth(vectormapfont::small, line, (size_t)n);
            const int h = large ? vectormapfont::largeHeight : vectormapfont::smallHeight;
            const int left = at.x - w / 2, top = f.kind == Peak ? at.y + 4 : at.y - h / 2;
            if (left < 1 || top < 1 || left + w > c_size - 1 || top + h > c_size - 1)
                continue;
            if (!canvas.afford((uint64_t)w * h / 8 + 1) || !taken.strip(left + w * 0.5f, top + h * 0.5f, 1, 0, w, h, false))
                continue; // another name is there
            taken.strip(left + w * 0.5f, top + h * 0.5f, 1, 0, w, h, true);
            if (f.kind == Peak)
                for (int row = 0; row < 4; row++)
                    for (int col = -row; col <= row; col++)
                        canvas.dot(at.x + col, at.y - 2 + row, ink);
            if (large)
                canvas.text(vectormapfont::large, left, top, line, (size_t)n, ink, rim);
            else
                canvas.text(vectormapfont::small, left, top, line, (size_t)n, ink, rim);
            drawn = true;
            continue;
        }
        // the commands: MoveTo, LineTo, ClosePath
        rings.clear();
        size_t ringPoints = 0;
        bool full = false; // more parts or points than a feature may have: what there is so far is drawn
        while (g.more() && !full) {
            const uint32_t command = g.varint(), id = command & 7, count = command >> 3;
            if (id == 1 || id == 2) {
                for (uint32_t i = 0; i < count && g.good(); i++) {
                    if (ringPoints >= c_maxRingPoints || (id == 1 && rings.size() >= c_maxParts)) {
                        full = true;
                        break;
                    }
                    // wrapping, not overflowing: a hostile tile can step past the range
                    cx = (int32_t)((uint32_t)cx + (uint32_t)g.zigzag());
                    cy = (int32_t)((uint32_t)cy + (uint32_t)g.zigzag());
                    if (id == 1)
                        rings.starts.push_back((uint32_t)rings.points.size());
                    if (!rings.empty()) {
                        rings.points.push_back(toFine(cx, cy));
                        ringPoints++;
                    }
                }
            } else if (id != 7) {
                break;
            }
        }
        if (rings.empty())
            continue;
        const Look &look = looks[f.kind];
        if (f.kind == Water) {
            canvas.areas(rings, look.color);
            drawn = true;
            continue;
        }
        if (f.kind == Building) {
            // a little darker than the ground inside, the outline around
            const uint32_t g = palette.ground;
            const uint32_t inside = (((g >> 16 & 0xFF) * 7 / 8) << 16) | (((g >> 8 & 0xFF) * 7 / 8) << 8) | ((g & 0xFF) * 7 / 8);
            canvas.areas(rings, rgb(inside));
        }
        for (size_t r = 0; r < rings.size(); r++) {
            const Ring ring = rings[r];
            float phase = 0;
            for (size_t i = 1; i < ring.size(); i++)
                canvas.line(ring[i - 1], ring[i], look, phase);
        }
        drawn = true;
    }
    return drawn || (parts & Ground);
}
