#include "util/MvtArchive.h"
#include "util/Gunzip.h"
#include "util/ILog.h"
#include "lvgl.h"
#include <cstring>

bool MvtArchive::open(Read reader, uint8_t type)
{
    close();
    read = std::move(reader);
    uint8_t head[pmtiles::HEADER_BYTES];
    if (!read || !read(0, head, sizeof(head)) || !pmtiles::deserialize_header(head, sizeof(head), header))
        return false;
    if (header.tile_type != type) {
        ILOG_DEBUG("PMTiles archive holds tiles of type %u, not %u", (unsigned)header.tile_type, (unsigned)type);
        return false;
    }
    if (header.tile_compression != pmtiles::COMPRESSION_NONE && header.tile_compression != pmtiles::COMPRESSION_GZIP) {
        ILOG_WARN("PMTiles: tile compression %u is not read here", (unsigned)header.tile_compression);
        return false;
    }
    if (header.root_dir_bytes > 64 * 1024 || !directory(header.root_dir_offset, (uint32_t)header.root_dir_bytes, root))
        return false;
    opened = true;
    return true;
}

void MvtArchive::close(void)
{
    opened = false;
    root.clear();
    for (Leaf &leaf : leaves) {
        leaf.entries.clear();
        leaf.offset = 0;
    }
}

bool MvtArchive::covers(double south, double west, double north, double east) const
{
    return opened && !(header.min_lon_e7 * 1e-7 > east || header.max_lon_e7 * 1e-7 < west || header.min_lat_e7 * 1e-7 > north ||
                       header.max_lat_e7 * 1e-7 < south);
}

bool MvtArchive::directory(uint64_t offset, uint32_t length, pmtiles::directory &out)
{
    std::vector<uint8_t> raw(length);
    if (!length || !read(offset, raw.data(), length))
        return false;
    if (header.internal_compression == pmtiles::COMPRESSION_GZIP) {
        size_t size = 0;
        uint8_t *plain = decompressGzip(raw.data(), raw.size(), size);
        if (!plain)
            return false;
        out = pmtiles::deserialize_directory((const char *)plain, size);
        lv_free(plain);
    } else if (header.internal_compression == pmtiles::COMPRESSION_NONE) {
        out = pmtiles::deserialize_directory((const char *)raw.data(), raw.size());
    } else {
        return false;
    }
    return !out.empty();
}

bool MvtArchive::tile(uint8_t z, uint32_t x, uint32_t y, std::vector<uint8_t> &out)
{
    if (!opened || z < header.min_zoom || z > header.max_zoom)
        return false;
    const uint64_t id = pmtiles::zxy_to_tileid(z, x, y);
    const pmtiles::directory *dir = &root;
    for (int depth = 0; depth < 4; depth++) {
        const pmtiles::entryv3 entry = pmtiles::find_tile(*dir, id);
        if (entry.length == 0)
            return false;
        if (entry.run_length > 0) {
            // the tile itself
            std::vector<uint8_t> raw(entry.length);
            if (!read(header.tile_data_offset + entry.offset, raw.data(), entry.length))
                return false;
            const bool gzipped = raw.size() > 2 && raw[0] == 0x1f && raw[1] == 0x8b;
            if (!gzipped) {
                out = std::move(raw);
                return true;
            }
            size_t size = 0;
            uint8_t *plain = decompressGzip(raw.data(), raw.size(), size);
            if (!plain)
                return false;
            out.assign(plain, plain + size);
            lv_free(plain);
            return true;
        }
        // a leaf directory
        const uint64_t at = header.leaf_dirs_offset + entry.offset;
        Leaf *found = nullptr, *oldest = &leaves[0];
        for (Leaf &leaf : leaves) {
            if (!leaf.entries.empty() && leaf.offset == at)
                found = &leaf;
            if (leaf.entries.empty() || leaf.used < oldest->used)
                oldest = &leaf;
        }
        if (!found) {
            found = oldest;
            found->entries.clear();
            if (!directory(at, entry.length, found->entries))
                return false;
            found->offset = at;
        }
        found->used = ++tick;
        dir = &found->entries;
    }
    return false;
}
