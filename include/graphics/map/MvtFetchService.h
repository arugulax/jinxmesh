#pragma once
#include "graphics/map/TileService.h"
#include "graphics/map/VectorTileService.h"
#include "lvgl.h"

/**
 * The background source of the OpenFreeMap style: fetches a tile from OpenFreeMap into the card's cache
 * (VectorTileService::fetchTile) and answers with an image without pixels, which tells the map to draw that
 * tile again from the card, on its own task, where the vector maps are drawn.
 */
class MvtFetchService : public ITileService
{
  public:
    MvtFetchService() : ITileService("") {}
    bool load(const char *, void *) override { return false; }
    lv_image_dsc_t *loadRaw(const char *name) override
    {
        if (!VectorTileService::fetchTile(name))
            return nullptr;
        return (lv_image_dsc_t *)lv_malloc_zeroed(sizeof(lv_image_dsc_t)); // no data: "draw it again"
    }
};
