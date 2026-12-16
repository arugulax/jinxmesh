#pragma once
#include "graphics/map/pmtiles.hpp"
#include <cstdint>
#include <functional>
#include <vector>

/**
 * A PMTiles archive of Mapbox vector tiles: OpenFreeMap's maps (OpenMapTiles) or Contournado's contour lines.
 * Reads a tile's bytes, unpacked; the drawing is VectorMap::renderMvt(). No display code in here.
 */
class MvtArchive
{
  public:
    using Read = std::function<bool(uint64_t offset, void *buffer, uint32_t length)>;

    // type: what the archive must hold, pmtiles::TILETYPE_MVT or, for elevation, TILETYPE_WEBP / TILETYPE_PNG
    bool open(Read read, uint8_t type = pmtiles::TILETYPE_MVT);
    void close(void);
    bool isOpen(void) const { return opened; }
    uint8_t minZoom(void) const { return header.min_zoom; }
    uint8_t maxZoom(void) const { return header.max_zoom; }
    // what it covers, degrees times 1e7
    void bounds(int32_t &s, int32_t &w, int32_t &n, int32_t &e) const
    {
        s = header.min_lat_e7, w = header.min_lon_e7, n = header.max_lat_e7, e = header.max_lon_e7;
    }
    bool covers(double south, double west, double north, double east) const;
    // the tile z/x/y, unpacked into out; false: not in the archive
    bool tile(uint8_t z, uint32_t x, uint32_t y, std::vector<uint8_t> &out);

  private:
    bool directory(uint64_t offset, uint32_t length, pmtiles::directory &out);
    Read read;
    pmtiles::headerv3 header{};
    pmtiles::directory root;
    // the leaf directories read last: tiles on screen lie close together, so a few are enough
    struct Leaf {
        uint64_t offset = 0;
        pmtiles::directory entries;
        uint32_t used = 0;
    };
    Leaf leaves[4];
    uint32_t tick = 0;
    bool opened = false;
};
