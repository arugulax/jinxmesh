#include "graphics/map/VectorTileService.h"
#include "util/ILog.h"
#include "util/MvtArchive.h"
#include "graphics/map/MapRegions.h"
#include "util/Gunzip.h"
#include <map>
#include <mutex>
#include "src/webp/decode.h"
#ifdef ARDUINO_ARCH_ESP32
#include "esp_heap_caps.h"
#endif
#include <memory>
#include <new>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace
{
// one map for the one map panel there is; the service object comes and goes with the panel
IStorage *store = nullptr;

// Archives of Mapbox vector tiles (*.pmtiles) in one folder: OpenFreeMap's maps of a state each, or
// Contournado's contour lines. They are opened as tiles ask for them, a few at a time.
class MvtSet
{
  public:
    explicit MvtSet(uint8_t type = pmtiles::TILETYPE_MVT) : type(type) {}
    void close(void)
    {
        items.clear();
        open.clear();
    }
    bool inUse(void) const { return !items.empty(); }
    // the archives of that folder; false: none
    bool load(const std::string &folder)
    {
        close();
        if (!store)
            return false;
        std::vector<std::string> names;
        store->list(folder.c_str(), [&](const char *name, bool isDir) {
            const size_t length = strlen(name);
            if (!isDir && length > 8 && strcmp(name + length - 8, ".pmtiles") == 0 && name[0] != '.' && names.size() < 120)
                names.push_back(folder + "/" + name);
        });
        for (const std::string &name : names) {
            Item item;
            item.path = name;
            auto file = store->open(name.c_str(), OpenMode::Read);
            if (!file)
                continue;
            MvtArchive probe;
            IFile *raw = file.get();
            if (!probe.open([raw](uint64_t offset, void *buffer, uint32_t length) { return raw->readAt(offset, buffer, length); }, type)) {
                ILOG_WARN("%s holds no tiles of type %u", name.c_str(), (unsigned)type);
                continue;
            }
            probe.bounds(item.south, item.west, item.north, item.east);
            item.minZoom = probe.minZoom();
            item.maxZoom = probe.maxZoom();
            ILOG_INFO("%s %s, zoom %u to %u", type == pmtiles::TILETYPE_MVT ? "vector tiles" : "WebP tiles", name.c_str(), item.minZoom, item.maxZoom);
            items.push_back(item);
        }
        return !items.empty();
    }
    // the bytes of the tile that holds z/x/y: z/x/y itself, or the one of the deepest zoom an archive has
    bool tile(uint8_t z, uint32_t x, uint32_t y, std::vector<uint8_t> &out, uint8_t &tz, uint32_t &tx, uint32_t &ty)
    {
        // the deepest tile any archive has here; one that is missing (the edge of what was downloaded, a part not
        // yet there) is drawn from its parent's lines, enlarged as lines and so still sharp
        for (int up = 0; up <= 8 && up <= z; up++) {
            for (size_t i = 0; i < items.size(); i++) {
                const Item &item = items[i];
                const int deepest = std::min<int>(z, item.maxZoom) - up;
                if (z < item.minZoom || deepest < item.minZoom || z - deepest > 8)
                    continue;
                const uint8_t pz = (uint8_t)deepest;
                const uint32_t px = x >> (z - pz), py = y >> (z - pz);
                const double span = 360.0 / (double)(1u << pz);
                const double west = px * span - 180.0, east = west + span;
                auto latitudeOf = [&](uint32_t row) { return atan(sinh(M_PI * (1.0 - 2.0 * row / (double)(1u << pz)))) * 180.0 / M_PI; };
                const double north = latitudeOf(py), south = latitudeOf(py + 1);
                if (item.west * 1e-7 > east || item.east * 1e-7 < west || item.south * 1e-7 > north || item.north * 1e-7 < south)
                    continue;
                MvtArchive *archive = archiveOf(i);
                if (archive && archive->tile(pz, px, py, out)) {
                    tz = pz, tx = px, ty = py;
                    return true;
                }
            }
        }
        return false;
    }
    uint8_t minZoom(void) const
    {
        uint8_t z = 24;
        for (const Item &item : items)
            z = std::min(z, item.minZoom);
        return z;
    }
    uint8_t maxZoom(void) const
    {
        uint8_t z = 0;
        for (const Item &item : items)
            z = std::max(z, item.maxZoom);
        return z;
    }
    void bounds(int32_t &s, int32_t &w, int32_t &n, int32_t &e) const
    {
        s = w = INT32_MAX;
        n = e = INT32_MIN;
        for (const Item &item : items) {
            s = std::min(s, item.south), w = std::min(w, item.west), n = std::max(n, item.north), e = std::max(e, item.east);
        }
    }

  private:
    struct Item {
        std::string path;
        int32_t south = 0, west = 0, north = 0, east = 0;
        uint8_t minZoom = 0, maxZoom = 0;
    };
    struct Open {
        size_t item;
        std::unique_ptr<IFile> file;
        MvtArchive archive;
        uint32_t used = 0;
    };
    MvtArchive *archiveOf(size_t item)
    {
        for (auto &one : open)
            if (one->item == item) {
                one->used = ++tick;
                return &one->archive;
            }
        if (open.size() >= 3) {
            auto oldest = std::min_element(open.begin(), open.end(), [](const auto &a, const auto &b) { return a->used < b->used; });
            open.erase(oldest);
        }
        auto one = std::make_unique<Open>();
        one->item = item;
        one->file = store->open(items[item].path.c_str(), OpenMode::Read);
        if (!one->file)
            return nullptr;
        IFile *raw = one->file.get();
        if (!one->archive.open([raw](uint64_t offset, void *buffer, uint32_t length) { return raw->readAt(offset, buffer, length); }, type))
            return nullptr;
        one->used = ++tick;
        open.push_back(std::move(one));
        return &open.back()->archive;
    }
    std::vector<Item> items;
    std::vector<std::unique_ptr<Open>> open;
    uint32_t tick = 0;
    uint8_t type;
};
MvtSet baseTiles;    // OpenFreeMap: the map style itself
MvtSet contourTiles; // Contournado: contour lines over any style, from <maps>/contours
MvtSet elevationTiles(pmtiles::TILETYPE_WEBP); // Contournado: elevation (Terrarium), from <maps>/elevation
MvtSet hillshadeTiles(pmtiles::TILETYPE_WEBP);  // Contournado: hillshade made ahead (transparent WebP), <maps>/hillshade
std::vector<uint8_t> mvtBytes;

// -------- the OpenFreeMap style online --------
std::string onlineFolder; // the style's folder when it is OpenFreeMap's, else empty
bool onlineOn = false;
bool partialTile = false;
std::mutex fetchLock;
std::map<uint64_t, uint32_t> fetchFailed; // tile key -> when it failed, not asked again for a while
constexpr uint8_t c_onlineMaxZoom = 14;
constexpr uint32_t c_fetchPause = 120000;

uint64_t tileKey(uint8_t z, uint32_t x, uint32_t y)
{
    return (uint64_t)z << 56 | (uint64_t)x << 28 | y;
}

std::string cachePath(uint8_t z, uint32_t x, uint32_t y)
{
    return onlineFolder + "/cache/" + std::to_string(z) + "/" + std::to_string(x) + "/" + std::to_string(y) + ".pbf";
}

// the cached tile, unpacked; an empty file is a tile with nothing in it (sea, nothing mapped)
bool cachedTile(uint8_t z, uint32_t x, uint32_t y, std::vector<uint8_t> &out);

// Hillshade. Each elevation tile is turned once into a grid of shades, one a pixel (-90 darker .. +35 lighter),
// kept in memory and on the card beside the elevation archives (<maps>/elevation/shade/z/x/y.bin); a map tile then
// only blends those into its pixels. A decode of an elevation tile takes over half a second on the M9, reading the
// shades back from the card a few tens of milliseconds.
struct Shades {
    uint8_t z = 0xFF;
    uint32_t x = 0, y = 0;
    int size = 0; // across
    std::vector<int8_t> grid;
    bool none = false; // there is no such tile
    uint32_t used = 0;
};
Shades shadeCache[6];
uint32_t shadeTick = 0;
std::string elevationFolder;
// decoded at this size: 512 needs about 2 MB while it decodes, more than the M9 has to spare with the map open
constexpr int c_heightPixels = 256;
constexpr uint32_t c_shadeMagic = 0x32444853; // "SHD2"; those of "SHD1" came from wrongly scaled heights

// Contournado's hillshade layer, when it is on the card: each tile a transparent WebP (black shadows, white
// highlights, the alpha how much), turned into the same grid of shades, kept for the tile asked under its key.
struct HillTile {
    uint8_t z = 0xFF; // the key: the tile asked for, at most the deepest zoom of the archives
    uint32_t x = 0, y = 0;
    Shades s;         // z/x/y in it: the tile it came from, maybe a parent
};
HillTile hillCache[6];

void clearHeights(void)
{
    for (Shades &s : shadeCache) {
        s.z = 0xFF;
        std::vector<int8_t>().swap(s.grid);
    }
    for (HillTile &h : hillCache) {
        h.z = 0xFF;
        std::vector<int8_t>().swap(h.s.grid);
    }
}

uint32_t fnv(const uint8_t *data, size_t length)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < length; i++)
        h = (h ^ data[i]) * 16777619u;
    return h;
}

std::string shadePath(const std::string &folder, uint8_t z, uint32_t x, uint32_t y)
{
    return folder + "/shade/" + std::to_string(z) + "/" + std::to_string(x) + "/" + std::to_string(y) + ".bin";
}

// one decode at a time: it takes about 2 MB of PSRAM (the map's and the one made ahead)
std::mutex shadeWork;

// whether the card holds the shades of this elevation tile already (only its head is read)
bool hasShades(const std::string &folder, uint8_t z, uint32_t x, uint32_t y, uint32_t hash)
{
    auto file = store ? store->open(shadePath(folder, z, x, y).c_str(), OpenMode::Read) : nullptr;
    uint32_t head[3];
    return file && file->readAt(0, (uint8_t *)head, sizeof(head)) && head[0] == c_shadeMagic && head[1] == hash &&
           head[2] >= 64 && head[2] <= 1024 && file->size() == sizeof(head) + (uint64_t)head[2] * head[2];
}

// from the card, made from this very elevation tile (its hash)
bool readShades(const std::string &folder, Shades &s, uint32_t hash)
{
    if (!store || folder.empty())
        return false;
    auto file = store->open(shadePath(folder, s.z, s.x, s.y).c_str(), OpenMode::Read);
    if (!file)
        return false;
    uint32_t head[3];
    if (!file->readAt(0, (uint8_t *)head, sizeof(head)) || head[0] != c_shadeMagic || head[1] != hash || head[2] < 64 ||
        head[2] > 1024 || file->size() != sizeof(head) + (uint64_t)head[2] * head[2])
        return false;
    s.grid.resize((size_t)head[2] * head[2]);
    if (!file->readAt(sizeof(head), (uint8_t *)s.grid.data(), (uint32_t)s.grid.size())) {
        std::vector<int8_t>().swap(s.grid);
        return false;
    }
    s.size = (int)head[2];
    return true;
}

bool writeShades(const std::string &base, const Shades &s, uint32_t hash)
{
    if (!store || base.empty())
        return false;
    std::string folder = base + "/shade";
    store->mkdir(folder.c_str());
    for (uint32_t part : {(uint32_t)s.z, s.x}) {
        folder += "/" + std::to_string(part);
        store->mkdir(folder.c_str());
    }
    const std::string path = shadePath(base, s.z, s.x, s.y), part = path + ".part";
    {
        auto file = store->open(part.c_str(), OpenMode::Write);
        const uint32_t head[3] = {c_shadeMagic, hash, (uint32_t)s.size};
        if (!file || file->write(head, sizeof(head)) != (int32_t)sizeof(head) ||
            file->write(s.grid.data(), (uint32_t)s.grid.size()) != (int32_t)s.grid.size())
            return false;
    }
    store->remove(path.c_str());
    return store->rename(part.c_str(), path.c_str());
}

// the largest piece of memory to be had, for the log
size_t largestBlock(void)
{
#ifdef ARDUINO_ARCH_ESP32
    return heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return 0;
#endif
}

// the elevation tile decoded and shaded: the light from the north-west, 45 degrees up
bool makeShades(Shades &s, const std::vector<uint8_t> &webp)
{
    int w = 0, h = 0;
    if (!WebPGetInfo(webp.data(), webp.size(), &w, &h) || w != h || w < 64 || w > 1024) {
        ILOG_WARN("elevation %u/%u/%u: no WebP of a square", (unsigned)s.z, (unsigned)s.x, (unsigned)s.y);
        return false;
    }
    // Decoded whole: the decoder's own scaling averages red, green and blue each on its own, and Terrarium's height
    // is red and green together, so that gives heights off by 256 m where the green wraps. Pixels of a full decode
    // are averaged here instead, as heights.
    const int fold = std::max(1, w / c_heightPixels);
    const int size = w / fold;
    std::vector<uint16_t> heights((size_t)size * size);
    // Whole if the memory is there (about 2 MB in one piece: the decoder's 1 MB and the pixels), else in quarters
    // (the decoder's 1 MB and a quarter of the pixels), each a full decode, so four times as slow.
    bool decoded = false;
    for (int split = 1; split <= 2 && !decoded; split++) {
        const int piece = w / split;
        uint8_t *rgb = (uint8_t *)malloc((size_t)piece * piece * 3); // malloc: a vector that cannot be had aborts
        if (!rgb)
            continue;
        decoded = true;
        for (int py = 0; py < split && decoded; py++) {
            for (int px = 0; px < split && decoded; px++) {
                WebPDecoderConfig config;
                if (!WebPInitDecoderConfig(&config)) {
                    decoded = false;
                    break;
                }
                if (split > 1) {
                    config.options.use_cropping = 1;
                    config.options.crop_left = px * piece, config.options.crop_top = py * piece;
                    config.options.crop_width = config.options.crop_height = piece;
                }
                config.output.colorspace = MODE_RGB;
                config.output.is_external_memory = 1;
                config.output.u.RGBA.rgba = rgb;
                config.output.u.RGBA.stride = piece * 3;
                config.output.u.RGBA.size = (size_t)piece * piece * 3;
                decoded = WebPDecode(webp.data(), webp.size(), &config) == VP8_STATUS_OK;
                WebPFreeDecBuffer(&config.output);
                if (!decoded)
                    break;
                // Terrarium: red * 256 + green + blue / 256 - 32768 meters; here eighths of a meter above -1000 m
                const int cells = piece / fold, area = fold * fold;
                for (int cy = 0; cy < cells; cy++) {
                    for (int cx = 0; cx < cells; cx++) {
                        int32_t sum = 0;
                        for (int dy = 0; dy < fold; dy++) {
                            const uint8_t *p = rgb + ((size_t)(cy * fold + dy) * piece + (size_t)cx * fold) * 3;
                            for (int dx = 0; dx < fold; dx++, p += 3)
                                sum += ((int32_t)p[0] * 256 + p[1] - 32768 + 1000) * 8 + p[2] / 32;
                        }
                        heights[(size_t)(py * cells + cy) * size + px * cells + cx] =
                            (uint16_t)std::max<int32_t>(0, std::min<int32_t>(65535, sum / area));
                    }
                }
            }
        }
        free(rgb);
        if (!decoded || split > 1)
            ILOG_INFO("elevation %u/%u/%u: %s %s; largest free block %u KB", (unsigned)s.z, (unsigned)s.x, (unsigned)s.y,
                      split > 1 ? "in quarters" : "whole", decoded ? "decoded" : "failed", (unsigned)(largestBlock() / 1024));
    }
    if (!decoded) {
        ILOG_WARN("elevation %u/%u/%u: could not be decoded (%d px)", (unsigned)s.z, (unsigned)s.x, (unsigned)s.y, w);
        return false;
    }
    // meters across one elevation pixel, here
    const double n = M_PI * (1.0 - 2.0 * (s.y + 0.5) / (double)(1u << s.z));
    const float meters = (float)(40075016.686 * cos(atan(sinh(n))) / ((double)(1u << s.z) * size));
    const float scale = 1.0f / (8.0f * 2.0f * meters);
    s.grid.resize((size_t)size * size);
    // L = (-0.5, -0.5, 0.7071) with x east, y south; the ground's normal (-dz/dx, -dz/dy, 1). Their cosine, less
    // that of flat ground, is how much lighter or darker. Central differences, held to the tile at its edges.
    for (int gy = 0; gy < size; gy++) {
        const uint16_t *up = heights.data() + (size_t)std::max(gy - 1, 0) * size;
        const uint16_t *down = heights.data() + (size_t)std::min(gy + 1, size - 1) * size;
        const uint16_t *row = heights.data() + (size_t)gy * size;
        int8_t *out = s.grid.data() + (size_t)gy * size;
        for (int gx = 0; gx < size; gx++) {
            const int l = gx > 0 ? gx - 1 : 0, r = gx + 1 < size ? gx + 1 : size - 1;
            const float p = (float)((int)row[r] - (int)row[l]) * scale * (2.0f / (r - l));
            const float q = (float)((int)down[gx] - (int)up[gx]) * scale * (2.0f / ((gy + 1 < size ? gy + 1 : gy) - (gy > 0 ? gy - 1 : gy)));
            const float shade = (0.5f * p + 0.5f * q + 0.70711f) / sqrtf(1.0f + p * p + q * q) - 0.70711f;
            const int strength = (int)(shade * 120.0f);
            out[gx] = (int8_t)(strength < -90 ? -90 : strength > 100 ? 100 : strength);
        }
    }
    s.size = size;
    return true;
}

// the shades of an elevation tile: from memory, the card, or made
const Shades *shadesOf(uint8_t ez, uint32_t ex, uint32_t ey)
{
    for (Shades &s : shadeCache) {
        if (s.z == ez && s.x == ex && s.y == ey) {
            s.used = ++shadeTick;
            return s.none ? nullptr : &s;
        }
    }
    Shades *slot = &shadeCache[0];
    for (Shades &s : shadeCache)
        if (s.used < slot->used)
            slot = &s;
    Shades &s = *slot;
    s.z = ez, s.x = ex, s.y = ey;
    s.used = ++shadeTick;
    s.none = true;
    std::vector<int8_t>().swap(s.grid);
    uint8_t tz;
    uint32_t tx, ty;
    std::vector<uint8_t> webp;
    if (!elevationTiles.tile(ez, ex, ey, webp, tz, tx, ty) || tz != ez)
        return nullptr;
    const uint32_t start = lv_tick_get();
    const uint32_t hash = fnv(webp.data(), webp.size());
    if (readShades(elevationFolder, s, hash)) {
        s.none = false;
        ILOG_DEBUG("shades %u/%u/%u from the card in %u ms", (unsigned)ez, (unsigned)ex, (unsigned)ey, (unsigned)lv_tick_elaps(start));
        return &s;
    }
    {
        std::lock_guard<std::mutex> guard(shadeWork);
        if (!makeShades(s, webp))
            return nullptr;
    }
    s.none = false;
    const uint32_t made = lv_tick_elaps(start);
    writeShades(elevationFolder, s, hash);
    ILOG_DEBUG("shades %u/%u/%u: %d px made in %u ms, kept in %u ms", (unsigned)ez, (unsigned)ex, (unsigned)ey, s.size,
               (unsigned)made, (unsigned)(lv_tick_elaps(start) - made));
    return &s;
}

// the shades of the hillshade layer's tile over z/x/y: the deepest one its archives have here; null when none has one
const Shades *hillshadeOf(uint8_t z, uint32_t x, uint32_t y)
{
    if (!hillshadeTiles.inUse())
        return nullptr;
    const uint8_t kz = std::min<uint8_t>(z, hillshadeTiles.maxZoom());
    const uint32_t kx = x >> (z - kz), ky = y >> (z - kz);
    for (HillTile &h : hillCache) {
        if (h.z == kz && h.x == kx && h.y == ky) {
            h.s.used = ++shadeTick;
            return h.s.none ? nullptr : &h.s;
        }
    }
    HillTile *slot = &hillCache[0];
    for (HillTile &h : hillCache)
        if (h.s.used < slot->s.used)
            slot = &h;
    HillTile &h = *slot;
    h.z = kz, h.x = kx, h.y = ky;
    h.s.used = ++shadeTick;
    h.s.none = true;
    std::vector<int8_t>().swap(h.s.grid);
    std::vector<uint8_t> webp;
    uint8_t tz;
    uint32_t tx, ty;
    if (!hillshadeTiles.tile(kz, kx, ky, webp, tz, tx, ty))
        return nullptr;
    const uint32_t start = lv_tick_get();
    int w = 0, hgt = 0;
    uint8_t *rgba = WebPDecodeRGBA(webp.data(), webp.size(), &w, &hgt);
    if (!rgba || w != hgt || w < 16) {
        if (rgba)
            WebPFree(rgba);
        ILOG_WARN("hillshade %u/%u/%u: could not be decoded", (unsigned)tz, (unsigned)tx, (unsigned)ty);
        return nullptr;
    }
    h.s.grid.resize((size_t)w * w);
    for (size_t i = 0; i < h.s.grid.size(); i++) {
        const int alpha = rgba[i * 4 + 3] >> 1;
        h.s.grid[i] = (int8_t)(rgba[i * 4] > 127 ? alpha : -alpha);
    }
    WebPFree(rgba);
    h.s.z = tz, h.s.x = tx, h.s.y = ty, h.s.size = w, h.s.none = false;
    ILOG_DEBUG("hillshade %u/%u/%u decoded in %u ms", (unsigned)tz, (unsigned)tx, (unsigned)ty, (unsigned)lv_tick_elaps(start));
    return &h.s;
}

/**
 * Shading of the land into a tile already filled with its ground color: the shades of the hillshade layer or of the
 * elevation tile, between its pixels (bilinear, in fixed point), darken or lighten each pixel.
 */
bool drawHillshade(uint8_t z, uint32_t x, uint32_t y, uint16_t *pixels)
{
    const Shades *found = hillshadeOf(z, x, y);
    if (!found && elevationTiles.inUse()) {
        const uint8_t ez = std::min<uint8_t>(z, elevationTiles.maxZoom());
        found = shadesOf(ez, x >> (z - ez), y >> (z - ez));
    }
    if (!found)
        return false;
    const int shift = z - found->z;
    const uint32_t ex = found->x, ey = found->y;
    const Shades &s = *found;
    const int size = s.size;
    const int8_t *grid = s.grid.data();
    // positions in the grid in 1/65536 of a pixel; a pixel's middle, less half a grid pixel for the bilinear
    const int64_t part = ((int64_t)size << 16) >> shift; // this tile's width in the grid
    const int64_t step = part / VectorMap::c_tile;
    const int64_t left = (int64_t)(x - ((uint64_t)ex << shift)) * part + step / 2 - 32768;
    const int64_t top = (int64_t)(y - ((uint64_t)ey << shift)) * part + step / 2 - 32768;
    const int32_t most = (size - 1) << 16;
    for (int py = 0; py < VectorMap::c_tile; py++) {
        int32_t gy = (int32_t)std::max<int64_t>(0, std::min<int64_t>(most, top + py * step));
        const int iy = gy >> 16, iy2 = iy + 1 < size ? iy + 1 : iy;
        const int fy = (gy >> 8) & 0xFF;
        const int8_t *row = grid + (size_t)iy * size, *row2 = grid + (size_t)iy2 * size;
        uint16_t *out = pixels + py * VectorMap::c_tile;
        int64_t gx64 = left;
        for (int px = 0; px < VectorMap::c_tile; px++, gx64 += step) {
            const int32_t gx = (int32_t)(gx64 < 0 ? 0 : gx64 > most ? most : gx64);
            const int ix = gx >> 16, ix2 = ix + 1 < size ? ix + 1 : ix;
            const int fx = (gx >> 8) & 0xFF;
            const int a = row[ix], b = row[ix2], c = row2[ix], d = row2[ix2];
            const int topMix = a * 256 + (b - a) * fx, bottomMix = c * 256 + (d - c) * fx;
            const int strength = (topMix * 256 + (bottomMix - topMix) * fy) >> 16;
            if (!strength)
                continue;
            uint16_t &pixel = out[px];
            int r = (pixel >> 11) & 0x1F, g = (pixel >> 5) & 0x3F, bl = pixel & 0x1F;
            if (strength < 0) {
                const int keep = 128 + strength;
                r = r * keep >> 7, g = g * keep >> 7, bl = bl * keep >> 7;
            } else {
                r += (31 - r) * strength >> 7, g += (63 - g) * strength >> 7, bl += (31 - bl) * strength >> 7;
            }
            pixel = (uint16_t)(r << 11 | g << 5 | bl);
        }
    }
    return true;
}

// the contour lines of the contour archives into a tile; false: none for it
bool drawContours(uint8_t z, uint32_t x, uint32_t y, uint16_t *pixels)
{
    uint8_t tz;
    uint32_t tx, ty;
    if (!contourTiles.inUse() || !contourTiles.tile(z, x, y, mvtBytes, tz, tx, ty))
        return false;
    VectorMap::Layers contours;
    contours.water = contours.roads = contours.trails = contours.boundaries = contours.names = false;
    return VectorMap::renderMvt(mvtBytes.data(), mvtBytes.size(), tz, tx, ty, z, x, y, pixels, false, contours, VectorMap::Lines);
}

// the maps of the folder in use: one a state or region. They are opened as tiles ask for them, a few at a time.
struct Entry {
    std::string path;
    int32_t south, west, north, east;
    uint16_t group; // see VectorMap::group()
};
struct Slot {
    int entry = -1;
    std::unique_ptr<IFile> file;
    VectorMap map;
    uint32_t used = 0;
};
constexpr size_t c_maps = 240, c_open = 3;
std::vector<Entry> catalog;
Slot slots[c_open];
uint32_t useTick = 0;
// the borders around the place last asked about: of its cell and the eight around it
std::vector<double> borderLines;
int64_t borderCell = -1;
bool borderCovered = false;
bool borderHasBefore = false;
double borderBeforeX = 0, borderBeforeY = 0;
uint8_t lowZoom = 0, highZoom = 0;
// the maps are loaded only to lay their contour lines over picture tiles (overlay()), not to draw whole tiles
bool overlayOnly = false;
int32_t allSouth = 0, allWest = 0, allNorth = 0, allEast = 0;

bool openInto(Slot &slot, const std::string &path)
{
    slot.map.close();
    slot.entry = -1;
    slot.file = store ? store->open(path.c_str(), OpenMode::Read) : nullptr;
    if (!slot.file)
        return false;
    Slot *self = &slot;
    if (!slot.map.open([self](uint32_t offset, void *buffer, uint32_t length) { return self->file && self->file->readAt(offset, buffer, length); })) {
        slot.file.reset();
        return false;
    }
    return true;
}

void closeAll(void)
{
    for (Slot &slot : slots) {
        slot.map.close();
        slot.file.reset();
        slot.entry = -1;
    }
    catalog.clear();
    baseTiles.close();
    {
        // fetchTile() reads it on the loader's task
        std::lock_guard<std::mutex> guard(fetchLock);
        onlineFolder.clear();
    }
    overlayOnly = false;
    borderCell = -1;
    borderHasBefore = false;
}

// the open map of that entry of the catalog; the one unused longest makes room
VectorMap *mapOf(int entry)
{
    Slot *oldest = &slots[0];
    for (Slot &slot : slots) {
        if (slot.entry == entry) {
            slot.used = ++useTick;
            return &slot.map;
        }
        if (slot.entry < 0 || (oldest->entry >= 0 && slot.used < oldest->used))
            oldest = &slot;
    }
    if (!openInto(*oldest, catalog[entry].path))
        return nullptr;
    oldest->entry = entry;
    oldest->used = ++useTick;
    return &oldest->map;
}
VectorMap::Layers shownLayers;
bool darkGround = true;
uint32_t tileMs = 0;
uint16_t serial = 0;

// ".../<z>/<x>/<y>.png"
bool parseZXY(const char *name, uint32_t &z, uint32_t &x, uint32_t &y)
{
    if (!name)
        return false;
    const char *slash[3] = {nullptr, nullptr, nullptr};
    for (const char *p = name; *p; ++p) {
        if (*p == '/') {
            slash[0] = slash[1];
            slash[1] = slash[2];
            slash[2] = p;
        }
    }
    return slash[0] && sscanf(slash[0], "/%u/%u/%u", &z, &x, &y) == 3;
}

// Draws what the maps have for tile z/x/y into pixels (256 x 256 RGB565). linesOnly: the lines alone over what
// is there already (no ground, no names), for the contour lines over a picture tile. False: nothing to draw.
bool drawTile(uint8_t z, uint32_t x, uint32_t y, uint16_t *pixels, bool dark, const VectorMap::Layers &layers, bool linesOnly)
{
    // the maps that reach into this tile each draw their lines, the first the ground under them; then their names
    const double span = 360.0 / (double)(1u << z);
    const double tileWest = x * span - 180.0, tileEast = tileWest + span;
    auto latitudeOf = [&](uint32_t row) { return atan(sinh(M_PI * (1.0 - 2.0 * row / (double)(1u << z)))) * 180.0 / M_PI; };
    const double tileNorth = latitudeOf(y), tileSouth = latitudeOf(y + 1);
    std::vector<int> here;
    for (size_t i = 0; i < catalog.size(); i++) {
        const Entry &entry = catalog[i];
        if (!(entry.west * 1e-7 > tileEast || entry.east * 1e-7 < tileWest || entry.south * 1e-7 > tileNorth || entry.north * 1e-7 < tileSouth))
            here.push_back((int)i);
    }
    // Along a border two maps hold the same cells, each of them whole: such a cell is drawn from the map
    // that has the most for it (the first of equals). Asked per cell, as names reach in from the cells around.
    // In the coarse levels a map holds its state alone and all maps are laid over each other, but the pieces
    // of one map that was cut up share cells there too: among those of a group the same rule holds.
    int16_t owner[3][3];
    int32_t ownerGroup = -1;
    auto ownerOf = [&](int dx, int dy, uint16_t group) { // group 0: among all maps
        if (ownerGroup != group) {
            for (auto &row : owner)
                for (int16_t &known : row)
                    known = -2; // not asked yet
            ownerGroup = group;
        }
        int16_t &known = owner[dy + 1][dx + 1];
        if (known == -2) {
            known = -1;
            uint32_t most = 0;
            for (int i : here) {
                if (group && catalog[i].group != group)
                    continue;
                VectorMap *map = mapOf(i);
                const uint32_t weight = map ? map->weight((uint8_t)z, x, y, dx, dy) : 0;
                if (weight > most) {
                    most = weight;
                    known = (int16_t)i;
                }
            }
        }
        return (int)known;
    };
    bool drawn = false;
    for (uint8_t part : {(uint8_t)VectorMap::Lines, (uint8_t)VectorMap::Names}) {
        if (linesOnly && part != VectorMap::Lines)
            break;
        for (int i : here) {
            VectorMap *map = mapOf(i);
            if (!map)
                continue;
            const uint8_t parts = part | (part == VectorMap::Lines && !drawn && !linesOnly ? VectorMap::Ground : 0);
            const uint16_t among = map->whole((uint8_t)z) ? 0 : catalog[i].group;
            const VectorMap::Mine mine = [&, i, among](int dx, int dy) { return ownerOf(dx, dy, among) == i; };
            const bool shared = here.size() > 1 && (map->whole((uint8_t)z) || among);
            if (shared) {
                // settle who draws what before drawing: asking opens the other maps, and this one has to be
                // the open one while it draws
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++)
                        ownerOf(dx, dy, among);
                map = mapOf(i);
                if (!map)
                    continue;
            }
            if (map->render(z, x, y, pixels, dark, layers, parts, shared ? &mine : nullptr))
                drawn = true;
        }
        if (!drawn)
            break;
    }
    return drawn;
}
} // namespace

VectorTileService::VectorTileService(IStorage &storage, ITileService *fallback) : ITileService("V:"), fallback(fallback)
{
    store = &storage;
}

VectorTileService::~VectorTileService()
{
    closeAll();
    delete fallback;
}

bool VectorTileService::use(const std::string &folder)
{
    closeAll();
    if (folder.empty() || !store)
        return false;
    // The maps of the states and those of the provinces are one map, whichever of the two is picked: they
    // lie in folders of their own next to each other, "state" and "province", and meet at the border.
    const size_t cut = folder.rfind('/');
    const std::string parent = cut == std::string::npos ? "" : folder.substr(0, cut), last = folder.substr(cut == std::string::npos ? 0 : cut + 1);
    std::vector<std::string> folders{folder};
    if (last == "state")
        folders.push_back(parent + "/province");
    else if (last == "province")
        folders.push_back(parent + "/state");
    std::vector<std::string> names;
    for (const std::string &from : folders) {
        store->list(from.c_str(), [&](const char *name, bool isDir) {
            const size_t length = strlen(name);
            if (!isDir && length > 4 && strcmp(name + length - 4, ".jmv") == 0 && name[0] != '.' && names.size() < c_maps)
                names.push_back(from + "/" + name);
        });
    }
    for (const std::string &name : names) {
        Entry entry;
        entry.path = name;
        if (!openInto(slots[0], entry.path)) {
            ILOG_WARN("%s is no vector map of this version", entry.path.c_str());
            continue;
        }
        const VectorMap &map = slots[0].map;
        map.bounds(entry.south, entry.west, entry.north, entry.east);
        entry.group = map.group();
        if (catalog.empty()) {
            lowZoom = map.minZoom();
            highZoom = map.maxZoom();
            allSouth = entry.south;
            allWest = entry.west;
            allNorth = entry.north;
            allEast = entry.east;
        } else {
            lowZoom = std::min(lowZoom, map.minZoom());
            highZoom = std::max(highZoom, map.maxZoom());
            allSouth = std::min(allSouth, entry.south);
            allWest = std::min(allWest, entry.west);
            allNorth = std::max(allNorth, entry.north);
            allEast = std::max(allEast, entry.east);
        }
        ILOG_INFO("vector map %s, zoom %u to %u", entry.path.c_str(), map.minZoom(), map.maxZoom());
        catalog.push_back(entry);
    }
    slots[0].map.close();
    slots[0].file.reset();
    // the contour lines of Contournado next to the styles, for every style
    const std::string contoursFolder = (parent.empty() ? std::string() : parent) + "/contours";
    if (last != "contours")
        contourTiles.load(contoursFolder);
    else
        contourTiles.close();
    clearHeights();
    elevationFolder = (parent.empty() ? std::string() : parent) + "/elevation";
    if (!elevationTiles.load(elevationFolder))
        elevationTiles.close();
    if (!hillshadeTiles.load((parent.empty() ? std::string() : parent) + "/hillshade"))
        hillshadeTiles.close();
    {
        std::lock_guard<std::mutex> guard(fetchLock);
        onlineFolder = last == "openfreemap" ? folder : std::string();
    }
    if (catalog.empty()) {
        // no maps of our own: vector tiles (OpenFreeMap)?
        if (!baseTiles.load(folder)) {
            if (onlineFolder.empty())
                return false;
            // nothing downloaded yet: all of it from OpenFreeMap, as it is looked at
            baseTiles.close();
            lowZoom = 2;
            highZoom = 19;
            allSouth = allWest = allNorth = allEast = 0;
            return true;
        }
        lowZoom = baseTiles.minZoom();
        highZoom = (uint8_t)std::min(std::max<int>(baseTiles.maxZoom(), onlineFolder.empty() ? 0 : c_onlineMaxZoom) + 5, 22);
        if (!onlineFolder.empty())
            lowZoom = std::min<uint8_t>(lowZoom, 2);
        baseTiles.bounds(allSouth, allWest, allNorth, allEast);
        return true;
    }
    // colors of one's own: <folder>.colors in it, lines like "light.ground=E9DEC3" or "dark.contour=444B53"
    const size_t slash = folder.rfind('/');
    const std::string colorsPath = folder + "/" + folder.substr(slash == std::string::npos ? 0 : slash + 1) + ".colors";
    auto colors = store->open(colorsPath.c_str(), OpenMode::Read);
    if (colors) {
        char text[1500];
        const int32_t got = colors->read(text, sizeof(text) - 1);
        text[got > 0 ? got : 0] = 0;
        for (char *line = strtok(text, "\r\n"); line; line = strtok(nullptr, "\r\n")) {
            char *equals = strchr(line, '=');
            const bool dark = strncmp(line, "dark.", 5) == 0;
            if (!equals || (!dark && strncmp(line, "light.", 6) != 0))
                continue;
            *equals = 0;
            if (!VectorMap::setColor(dark, line + (dark ? 5 : 6), (uint32_t)strtoul(equals + 1, nullptr, 16)))
                ILOG_WARN("%s: no color named %s", colorsPath.c_str(), line);
        }
    }
    return true;
}

namespace
{
bool crosses(double ax, double ay, double bx, double by, double cx, double cy, double dx, double dy)
{
    auto side = [](double px, double py, double qx, double qy, double rx, double ry) { return (qx - px) * (ry - py) - (qy - py) * (rx - px); };
    const double d1 = side(cx, cy, dx, dy, ax, ay), d2 = side(cx, cy, dx, dy, bx, by);
    const double d3 = side(ax, ay, bx, by, cx, cy), d4 = side(ax, ay, bx, by, dx, dy);
    return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
}
} // namespace

bool VectorTileService::border(double latitude, double longitude, float &meters, float &bearing, bool &crossed)
{
    crossed = false;
    if (catalog.empty() || latitude > 85 || latitude < -85)
        return false;
    const double x = (longitude + 180.0) / 360.0, y = (1.0 - asinh(tan(latitude * M_PI / 180.0)) / M_PI) / 2.0;
    // by cells of zoom 13, the finest the maps have
    const int64_t here = (int64_t)(y * 8192.0) * 8192 + (int64_t)(x * 8192.0);
    if (here != borderCell) {
        borderCell = here;
        borderLines.clear();
        borderCovered = false;
        std::vector<double> found;
        for (int dy = -1; dy <= 1; dy++) {
            for (int dx = -1; dx <= 1; dx++) {
                // of the maps that have this cell, the one with the most for it, as for drawing
                uint32_t most = 0;
                std::vector<double> best;
                for (size_t i = 0; i < catalog.size(); i++) {
                    const Entry &entry = catalog[i];
                    if (entry.west * 1e-7 > longitude + 0.2 || entry.east * 1e-7 < longitude - 0.2 || entry.south * 1e-7 > latitude + 0.2 ||
                        entry.north * 1e-7 < latitude - 0.2)
                        continue;
                    VectorMap *map = mapOf((int)i);
                    if (!map)
                        continue;
                    found.clear();
                    const uint32_t weight = map->collect(VectorMap::NationLine, x, y, dx, dy, found);
                    if (weight > most) {
                        most = weight;
                        best.swap(found);
                    }
                }
                if (most && dx == 0 && dy == 0)
                    borderCovered = true;
                borderLines.insert(borderLines.end(), best.begin(), best.end());
            }
        }
    }
    if (!borderCovered) {
        borderHasBefore = false;
        return false;
    }
    // near a place the square is as good as flat: this many meters to one of it, both ways
    const double scale = 40075016.686 * cos(latitude * M_PI / 180.0);
    double nearest = 1e30, nearX = 0, nearY = 0;
    for (size_t i = 0; i + 3 < borderLines.size(); i += 4) {
        const double ax = borderLines[i], ay = borderLines[i + 1], bx = borderLines[i + 2], by = borderLines[i + 3];
        const double ex = bx - ax, ey = by - ay, length = ex * ex + ey * ey;
        double t = length > 0 ? ((x - ax) * ex + (y - ay) * ey) / length : 0;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        const double px = ax + t * ex, py = ay + t * ey, d = (px - x) * (px - x) + (py - y) * (py - y);
        if (d < nearest) {
            nearest = d;
            nearX = px;
            nearY = py;
        }
        if (borderHasBefore && crosses(borderBeforeX, borderBeforeY, x, y, ax, ay, bx, by))
            crossed = true;
    }
    // a way of a few steps says nothing (the fix wanders), one of many kilometers is no way (a new start)
    const double moved = sqrt((x - borderBeforeX) * (x - borderBeforeX) + (y - borderBeforeY) * (y - borderBeforeY)) * scale;
    if (borderHasBefore && moved > 20000)
        crossed = false;
    if (!borderHasBefore || moved > 15 || crossed) {
        borderBeforeX = x;
        borderBeforeY = y;
        borderHasBefore = true;
    }
    meters = nearest > 1e29 ? 1e9f : (float)(sqrt(nearest) * scale);
    double degrees = atan2(nearX - x, -(nearY - y)) * 180.0 / M_PI;
    bearing = (float)(degrees < 0 ? degrees + 360.0 : degrees);
    return true;
}

bool VectorTileService::inUse(void)
{
    return (!catalog.empty() || baseTiles.inUse() || !onlineFolder.empty()) && !overlayOnly;
}

bool VectorTileService::contoursInUse(void)
{
    return contourTiles.inUse();
}

bool VectorTileService::loadMvt(const char *name, void *img)
{
    uint32_t z, x, y;
    if (!parseZXY(name, z, x, y) || z > 24)
        return false;
    uint8_t tz;
    uint32_t tx, ty;
    const uint8_t cz = (uint8_t)std::min<uint32_t>(z, c_onlineMaxZoom);
    const uint32_t cx = x >> (z - cz), cy = y >> (z - cz);
    bool found = false;
    if (!onlineFolder.empty() && cachedTile(cz, cx, cy, mvtBytes)) {
        tz = cz, tx = cx, ty = cy;
        found = true;
    }
    if (!found)
        found = baseTiles.tile((uint8_t)z, x, y, mvtBytes, tz, tx, ty);
    if (onlineOn && !onlineFolder.empty() && (!found || tz < cz)) {
        std::lock_guard<std::mutex> guard(fetchLock);
        auto failed = fetchFailed.find(tileKey(cz, cx, cy));
        partialTile = failed == fetchFailed.end() || lv_tick_elaps(failed->second) > c_fetchPause;
    }
    if (!found && !partialTile)
        return fallback ? fallback->load(name, img) : false;
    if (!found) {
        // nothing yet: the ground, the shading and the contour lines while OpenFreeMap's tile is on its way
        mvtBytes.clear();
        tz = cz, tx = cx, ty = cy;
    }
    const uint32_t start = lv_tick_get();
    const uint32_t bytes = VectorMap::c_tile * VectorMap::c_tile * 2;
    lv_image_dsc_t *dsc = (lv_image_dsc_t *)lv_malloc_zeroed(sizeof(lv_image_dsc_t));
    uint8_t *data = (uint8_t *)lv_malloc(bytes);
    if (!dsc || !data) {
        if (dsc)
            lv_free(dsc);
        if (data)
            lv_free(data);
        ILOG_WARN("no memory for a map tile");
        return false;
    }
    uint16_t *pixels = (uint16_t *)data;
    // the ground and the lines, the contour lines over them, the names on top
    std::vector<uint8_t> base;
    base.swap(mvtBytes);
    std::fill(pixels, pixels + VectorMap::c_tile * VectorMap::c_tile, VectorMap::groundColor(darkGround));
    if (shownLayers.hillshade)
        drawHillshade((uint8_t)z, x, y, pixels);
    VectorMap::renderMvt(base.data(), base.size(), tz, tx, ty, (uint8_t)z, x, y, pixels, darkGround, shownLayers, VectorMap::Lines);
    if (shownLayers.contours)
        drawContours((uint8_t)z, x, y, pixels);
    VectorMap::renderMvt(base.data(), base.size(), tz, tx, ty, (uint8_t)z, x, y, pixels, darkGround, shownLayers, VectorMap::Names);
    base.swap(mvtBytes);
    dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc->header.w = VectorMap::c_tile;
    dsc->header.h = VectorMap::c_tile;
    dsc->header.cf = LV_COLOR_FORMAT_RGB565;
    dsc->header.stride = VectorMap::c_tile * 2;
    dsc->header.flags = LV_IMAGE_FLAGS_MODIFIABLE | LV_IMAGE_FLAGS_USER1;
    dsc->header.reserved_2 = (uint16_t)(0x8000 | ++serial);
    dsc->data = data;
    dsc->data_size = bytes;
    lv_obj_t *obj = (lv_obj_t *)img;
    lv_image_set_src(obj, dsc);
    if (lv_image_get_src(obj) != dsc) {
        lv_free(data);
        lv_free(dsc);
        return false;
    }
    tileMs = lv_tick_get() - start;
    ILOG_DEBUG("vector tile %u/%u/%u from %u/%u/%u in %u ms", (unsigned)z, (unsigned)x, (unsigned)y, (unsigned)tz, (unsigned)tx,
               (unsigned)ty, (unsigned)tileMs);
    return true;
}

bool VectorTileService::useOverlay(const std::string &folder)
{
    // the contour lines of Contournado (<maps>/contours) if there are any, else those of our vector maps there
    const bool ours = use(folder);
    if (baseTiles.inUse()) {
        // vector tiles are a style of their own, not an overlay
        baseTiles.close();
        catalog.clear();
    }
    if (!ours && !contourTiles.inUse())
        return false;
    overlayOnly = true;
    return true;
}

bool VectorTileService::useContours(const std::string &mapsFolder)
{
    closeAll();
    contourTiles.close();
    if (!contourTiles.load(mapsFolder + "/contours"))
        return false;
    overlayOnly = true;
    return true;
}

bool VectorTileService::overlayInUse(void)
{
    return (!catalog.empty() || contourTiles.inUse()) && overlayOnly;
}

bool VectorTileService::overlay(uint8_t z, uint32_t x, uint32_t y, lv_image_dsc_t *dsc)
{
    if (!overlayOnly || !dsc)
        return false;
    if (contourTiles.inUse()) {
        // Contournado's lines, when they are on the card
        if (dsc->data && dsc->header.cf == LV_COLOR_FORMAT_RGB565 && dsc->header.w == VectorMap::c_tile && dsc->header.h == VectorMap::c_tile &&
            (!dsc->header.stride || dsc->header.stride == VectorMap::c_tile * 2)) {
            // the hillshade over picture tiles only from the layer made ahead: making it here would hold up every tile
            bool drawn = shownLayers.hillshade && hillshadeTiles.inUse() && drawHillshade(z, x, y, (uint16_t *)dsc->data);
            return drawContours(z, x, y, (uint16_t *)dsc->data) || drawn;
        }
        return false;
    }
    if (catalog.empty() || !dsc || !dsc->data || dsc->header.cf != LV_COLOR_FORMAT_RGB565 ||
        dsc->header.w != VectorMap::c_tile || dsc->header.h != VectorMap::c_tile ||
        (dsc->header.stride && dsc->header.stride != VectorMap::c_tile * 2))
        return false; // a grey or odd-sized picture: left as it is
    if (z < lowZoom || z > highZoom + 2)
        return false;
    // the contour lines alone, in the light look: picture maps are light
    VectorMap::Layers contours;
    contours.water = contours.roads = contours.trails = contours.boundaries = contours.names = false;
    return drawTile(z, x, y, (uint16_t *)dsc->data, false, contours, true);
}

uint8_t VectorTileService::minZoom(void)
{
    return lowZoom;
}

uint8_t VectorTileService::maxZoom(void)
{
    return highZoom;
}

void VectorTileService::center(double &latitude, double &longitude)
{
    latitude = (allSouth * 0.5 + allNorth * 0.5) * 1e-7;
    longitude = (allWest * 0.5 + allEast * 0.5) * 1e-7;
}

void VectorTileService::setDark(bool dark)
{
    darkGround = dark;
}

VectorMap::Layers &VectorTileService::layers(void)
{
    return shownLayers;
}

uint32_t VectorTileService::lastTileMs(void)
{
    return tileMs;
}

bool VectorTileService::load(const char *name, void *img)
{
    partialTile = false;
    if ((baseTiles.inUse() || !onlineFolder.empty()) && !overlayOnly)
        return loadMvt(name, img);
    if (catalog.empty() || overlayOnly) {
        // picture tiles; with an overlay the contour lines go over them
        if (!fallback || !fallback->load(name, img))
            return false;
        uint32_t z, x, y;
        if (overlayOnly && parseZXY(name, z, x, y) && z <= 24) {
            lv_image_dsc_t *dsc = (lv_image_dsc_t *)lv_image_get_src((lv_obj_t *)img);
            if (dsc && overlay((uint8_t)z, x, y, dsc))
                lv_obj_invalidate((lv_obj_t *)img);
        }
        return true;
    }
    uint32_t z, x, y;
    if (!parseZXY(name, z, x, y) || z > 24)
        return false;
    const uint32_t start = lv_tick_get();
    const uint32_t bytes = VectorMap::c_tile * VectorMap::c_tile * 2;
    lv_image_dsc_t *dsc = (lv_image_dsc_t *)lv_malloc_zeroed(sizeof(lv_image_dsc_t));
    uint8_t *data = (uint8_t *)lv_malloc(bytes);
    if (!dsc || !data) {
        if (dsc)
            lv_free(dsc);
        if (data)
            lv_free(data);
        ILOG_WARN("no memory for a map tile");
        return false;
    }
    const bool drawn = drawTile((uint8_t)z, x, y, (uint16_t *)data, darkGround, shownLayers, false);
    if (!drawn) {
        // outside of what the map covers
        lv_free(data);
        lv_free(dsc);
        return false;
    }
    // the same shape the PNG decoder hands over, so that the map tile frees it the same way
    dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc->header.w = VectorMap::c_tile;
    dsc->header.h = VectorMap::c_tile;
    dsc->header.cf = LV_COLOR_FORMAT_RGB565;
    dsc->header.stride = VectorMap::c_tile * 2;
    dsc->header.flags = LV_IMAGE_FLAGS_MODIFIABLE | LV_IMAGE_FLAGS_USER1;
    dsc->header.reserved_2 = (uint16_t)(0x8000 | ++serial); // tells images apart that land at the same address
    dsc->data = data;
    dsc->data_size = bytes;
    lv_obj_t *obj = (lv_obj_t *)img;
    lv_image_set_src(obj, dsc);
    if (lv_image_get_src(obj) != dsc) {
        lv_free(data);
        lv_free(dsc);
        return false;
    }
    tileMs = lv_tick_get() - start;
    ILOG_DEBUG("vector tile %u/%u/%u drawn in %u ms", (unsigned)z, (unsigned)x, (unsigned)y, (unsigned)tileMs);
    return true;
}

bool VectorTileService::save(const char *name, void *img, size_t len)
{
    return fallback ? fallback->save(name, img, len) : false;
}

// -------- the OpenFreeMap style online --------

namespace
{
bool cachedTile(uint8_t z, uint32_t x, uint32_t y, std::vector<uint8_t> &out)
{
    if (onlineFolder.empty() || !store)
        return false;
    auto file = store->open(cachePath(z, x, y).c_str(), OpenMode::Read);
    if (!file)
        return false;
    const uint64_t size = file->size();
    if (size > 4u * 1024 * 1024)
        return false;
    // the size is the file's: when the memory is not there for it, that is no tile, rather than an abort
    try {
        out.resize((size_t)size);
    } catch (const std::bad_alloc &) {
        return false;
    }
    if (size && !file->readAt(0, out.data(), (uint32_t)size))
        return false;
    if (out.size() > 2 && out[0] == 0x1f && out[1] == 0x8b) {
        size_t plainSize = 0;
        uint8_t *plain = decompressGzip(out.data(), out.size(), plainSize);
        if (!plain)
            return false;
        bool kept = true;
        try {
            out.assign(plain, plain + plainSize);
        } catch (const std::bad_alloc &) {
            kept = false;
        }
        lv_free(plain);
        return kept;
    }
    return true;
}
} // namespace

void VectorTileService::setOnline(bool on)
{
    onlineOn = on;
}

bool VectorTileService::onlineSource(void)
{
    return !onlineFolder.empty();
}

bool VectorTileService::lastTilePartial(void)
{
    return partialTile;
}

bool VectorTileService::fetchTile(const char *name)
{
    uint32_t z, x, y;
    // This runs on the loader's task while the screen's task may switch the style: the folder as it is now, taken
    // once under the lock, serves all of it. The tile belongs to that folder whatever the style is afterwards.
    std::string base;
    {
        std::lock_guard<std::mutex> guard(fetchLock);
        base = onlineFolder;
    }
    if (!onlineOn || base.empty() || !store || !parseZXY(name, z, x, y) || z > 24)
        return false;
    const uint8_t cz = (uint8_t)std::min<uint32_t>(z, c_onlineMaxZoom);
    const uint32_t cx = x >> (z - cz), cy = y >> (z - cz);
    const std::string path = base + "/cache/" + std::to_string(cz) + "/" + std::to_string(cx) + "/" + std::to_string(cy) + ".pbf";
    if (store->exists(path.c_str()))
        return true; // another tile of the screen brought it
    std::string url, error, body;
    bool gone = false;
    if (!mapregions::openFreeMapTiles(url, error) ||
        (!mapregions::fetch(mapregions::expandTile(url, cz, cx, cy), body, 4u * 1024 * 1024, error, &gone) && !gone)) {
        ILOG_DEBUG("OpenFreeMap tile %u/%u/%u: %s", (unsigned)cz, (unsigned)cx, (unsigned)cy, error.c_str());
        std::lock_guard<std::mutex> guard(fetchLock);
        fetchFailed[tileKey(cz, cx, cy)] = lv_tick_get();
        return false;
    }
    if (gone)
        body.clear();
    // z/x/y below the folder, each made once
    std::string folder = base + "/cache";
    store->mkdir(folder.c_str());
    for (uint32_t part : {(uint32_t)cz, cx}) {
        folder += "/" + std::to_string(part);
        store->mkdir(folder.c_str());
    }
    const std::string part = path + ".part";
    {
        auto file = store->open(part.c_str(), OpenMode::Write);
        if (!file || (!body.empty() && file->write(body.data(), (uint32_t)body.size()) != (int32_t)body.size()))
            return false;
    }
    store->rename(part.c_str(), path.c_str());
    ILOG_DEBUG("OpenFreeMap tile %u/%u/%u fetched, %u bytes", (unsigned)cz, (unsigned)cx, (unsigned)cy, (unsigned)body.size());
    return true;
}

// -------- the hillshade made ahead, for a whole elevation archive --------

#ifdef ARDUINO_ARCH_ESP32
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#else
#include <chrono>
#include <thread>
#endif
#include <atomic>

namespace
{
struct ShadeRun {
    std::vector<std::string> archives;
    std::atomic<bool> running{false}, stop{false}, paused{false};
    std::atomic<uint32_t> done{0}, made{0}, total{0}, busyMs{0}, failed{0};
    std::string name;
} shadeRun;

void napMs(uint32_t ms)
{
#ifdef ARDUINO_ARCH_ESP32
    vTaskDelay(pdMS_TO_TICKS(ms));
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#endif
}

// the tiles of zoom z over a box of degrees
void tileRange(uint8_t z, double west, double south, double east, double north, uint32_t &x0, uint32_t &y0, uint32_t &x1, uint32_t &y1)
{
    const double n = (double)(1u << z);
    auto col = [&](double lon) { return (uint32_t)std::max(0.0, std::min(n - 1, std::floor((lon + 180.0) / 360.0 * n))); };
    auto row = [&](double lat) {
        lat = std::max(-85.0511, std::min(85.0511, lat));
        const double r = lat * M_PI / 180.0;
        return (uint32_t)std::max(0.0, std::min(n - 1, std::floor((1.0 - std::log(std::tan(r) + 1.0 / std::cos(r)) / M_PI) / 2.0 * n)));
    };
    x0 = col(west), x1 = col(east), y0 = row(north), y1 = row(south);
}

constexpr uint8_t c_shadeFirstZoom = 6; // above it a screen needs only a handful, made on the way

void shadeWorker(void)
{
    for (const std::string &path : shadeRun.archives) {
        auto file = store ? store->open(path.c_str(), OpenMode::Read) : nullptr;
        if (!file)
            continue;
        IFile *raw = file.get();
        MvtArchive archive;
        if (!archive.open([raw](uint64_t offset, void *buffer, uint32_t length) { return raw->readAt(offset, buffer, length); },
                          pmtiles::TILETYPE_WEBP))
            continue;
        const std::string folder = path.substr(0, path.rfind('/'));
        int32_t s, w, n, e;
        archive.bounds(s, w, n, e);
        for (uint8_t z = std::max(c_shadeFirstZoom, archive.minZoom()); z <= archive.maxZoom() && !shadeRun.stop; z++) {
            uint32_t x0, y0, x1, y1;
            tileRange(z, w * 1e-7, s * 1e-7, e * 1e-7, n * 1e-7, x0, y0, x1, y1);
            for (uint32_t y = y0; y <= y1 && !shadeRun.stop; y++) {
                for (uint32_t x = x0; x <= x1 && !shadeRun.stop; x++) {
                    while (shadeRun.paused && !shadeRun.stop)
                        napMs(200);
                    const uint32_t start = lv_tick_get();
                    std::vector<uint8_t> webp;
                    if (archive.tile(z, x, y, webp) && !webp.empty()) {
                        const uint32_t hash = fnv(webp.data(), webp.size());
                        if (!hasShades(folder, z, x, y, hash)) {
                            Shades made;
                            made.z = z, made.x = x, made.y = y;
                            bool ok = false;
                            // a second try after a pause: memory short now may be there then
                            for (int attempt = 0; attempt < 2 && !ok && !shadeRun.stop; attempt++) {
                                if (attempt)
                                    napMs(2000);
                                std::lock_guard<std::mutex> guard(shadeWork);
                                ok = makeShades(made, webp);
                            }
                            if (ok && writeShades(folder, made, hash))
                                shadeRun.made++;
                            else
                                shadeRun.failed++;
                        }
                    }
                    shadeRun.done++;
                    shadeRun.busyMs += lv_tick_elaps(start);
                    napMs(5); // the tasks below this one run (the watchdog looks at them)
                }
            }
        }
    }
    ILOG_INFO("hillshade made ahead: %u of %u tiles, %u new, %u failed, %u s", (unsigned)shadeRun.done.load(),
              (unsigned)shadeRun.total.load(), (unsigned)shadeRun.made.load(), (unsigned)shadeRun.failed.load(),
              (unsigned)(shadeRun.busyMs / 1000));
    shadeRun.running = false;
}

#ifdef ARDUINO_ARCH_ESP32
void shadeTask(void *)
{
    shadeWorker();
    vTaskDelete(nullptr);
}
#endif
} // namespace

uint32_t VectorTileService::shadeTiles(double west, double south, double east, double north, uint8_t deepest)
{
    uint32_t count = 0;
    for (uint8_t z = c_shadeFirstZoom; z <= deepest; z++) {
        uint32_t x0, y0, x1, y1;
        tileRange(z, west, south, east, north, x0, y0, x1, y1);
        count += (x1 - x0 + 1) * (y1 - y0 + 1);
    }
    return count;
}

uint32_t VectorTileService::shadeTilesOf(const std::vector<std::string> &archives)
{
    uint32_t total = 0;
    for (const std::string &path : archives) {
        auto file = store->open(path.c_str(), OpenMode::Read);
        if (!file)
            continue;
        IFile *raw = file.get();
        MvtArchive archive;
        if (!archive.open([raw](uint64_t offset, void *buffer, uint32_t length) { return raw->readAt(offset, buffer, length); },
                          pmtiles::TILETYPE_WEBP))
            continue;
        int32_t s, w, n, e;
        archive.bounds(s, w, n, e);
        total += shadeTiles(w * 1e-7, s * 1e-7, e * 1e-7, n * 1e-7, archive.maxZoom());
    }
    return total;
}

bool VectorTileService::startShading(const std::vector<std::string> &archives, const std::string &name)
{
    if (shadeRun.running || !store || archives.empty())
        return false;
    const uint32_t total = shadeTilesOf(archives);
    if (!total)
        return false;
    shadeRun.archives = archives;
    shadeRun.name = name;
    shadeRun.stop = false;
    shadeRun.done = 0, shadeRun.made = 0, shadeRun.failed = 0, shadeRun.busyMs = 0;
    shadeRun.total = total;
    shadeRun.running = true;
#ifdef ARDUINO_ARCH_ESP32
    if (xTaskCreatePinnedToCore(shadeTask, "hillshade", 8192, nullptr, 1, nullptr, 0) != pdPASS) {
        shadeRun.running = false;
        return false;
    }
#else
    std::thread(shadeWorker).detach();
#endif
    return true;
}

void VectorTileService::pauseShading(bool paused)
{
    shadeRun.paused = paused;
}

void VectorTileService::stopShading(void)
{
    shadeRun.stop = true;
}

VectorTileService::ShadeProgress VectorTileService::shadingProgress(void)
{
    ShadeProgress p;
    p.running = shadeRun.running;
    p.paused = shadeRun.paused;
    p.done = shadeRun.done;
    p.total = shadeRun.total;
    p.name = shadeRun.name;
    const uint32_t done = p.done, busy = shadeRun.busyMs;
    // the time left at the pace so far; before a few tiles, a guess
    p.secondsLeft = p.total > done ? (uint32_t)(done >= 4 ? (uint64_t)busy * (p.total - done) / done / 1000
                                                           : (uint64_t)(p.total - done) * c_shadeGuessMs / 1000)
                                   : 0;
    return p;
}
