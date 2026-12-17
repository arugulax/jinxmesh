#pragma once
#include "graphics/map/TileService.h"
#include "storage/IStorage.h"
#include "util/VectorMap.h"
#include <memory>
#include <string>
#include <vector>

/**
 * Tiles drawn on the spot from the vector maps on the storage (util/VectorMap.h) instead of read as pictures.
 * While a vector map is in use every tile comes from it; otherwise, and for tiles it has nothing for, the
 * fallback service is asked, which is the one for picture tiles.
 */
class VectorTileService : public ITileService
{
  public:
    // takes ownership of fallback
    explicit VectorTileService(IStorage &storage, ITileService *fallback = nullptr);
    virtual ~VectorTileService();
    bool load(const char *name, void *img) override;
    bool save(const char *name, void *img, size_t len) override;

    // the vector maps to draw from: all files *.jmv of that folder on the storage, each a state or region,
    // side by side; the folders "state" and "province" count as one. Empty: none, picture tiles again.
    // False: no vector map in there
    static bool use(const std::string &folder);
    static bool inUse(void);
    // the vector maps of that folder only to lay their contour lines over picture tiles; inUse() stays false
    static bool useOverlay(const std::string &folder);
    static bool overlayInUse(void);
    // only Contournado's contour lines (<mapsFolder>/contours/*.pmtiles) over picture tiles
    static bool useContours(const std::string &mapsFolder);
    // Contournado's contour lines are on the card and drawn over the map
    static bool contoursInUse(void);
    // the contour lines of tile z/x/y drawn into a decoded picture tile (256 x 256 RGB565); false: nothing drawn
    static bool overlay(uint8_t z, uint32_t x, uint32_t y, lv_image_dsc_t *dsc);
    // what the map in use says about itself; valid while inUse()
    static uint8_t minZoom(void);
    static uint8_t maxZoom(void);
    static void center(double &latitude, double &longitude);
    // dark ground or light, and which layers; the tiles on screen have to be drawn anew afterwards
    static void setDark(bool dark);
    static VectorMap::Layers &layers(void);
    /**
     * How far it is from a place (degrees) to the nearest border of a country, by the maps in use: meters,
     * and the bearing to it. crossed: the way from the place asked about before to this one went across one.
     * False when no map in use covers the place: nothing is known then.
     */
    static bool border(double latitude, double longitude, float &meters, float &bearing, bool &crossed);
    // how long the last tile took, ms (reading and drawing)
    static uint32_t lastTileMs(void);

    // The hillshade of whole elevation archives made ahead, on a task of its own, and kept on the card, so that the
    // map need not make it as it goes (over half a second an elevation tile on the M9). Paused while the map shows.
    struct ShadeProgress {
        bool running = false, paused = false;
        uint32_t done = 0, total = 0, secondsLeft = 0;
        std::string name;
    };
    static constexpr uint32_t c_shadeGuessMs = 1500;   // an elevation tile on the M9, before it is measured
    static constexpr uint32_t c_shadeBytes = 65548;    // the shades of one, on the card
    static uint32_t shadeTiles(double west, double south, double east, double north, uint8_t deepest = 12);
    static uint32_t shadeTilesOf(const std::vector<std::string> &archives);
    static bool startShading(const std::vector<std::string> &archives, const std::string &name);
    static void pauseShading(bool paused);
    static void stopShading(void);
    static ShadeProgress shadingProgress(void);

    // The OpenFreeMap style (a folder named "openfreemap") also comes from OpenFreeMap itself while this is on
    // (Wi-Fi up, "Fetch missing map tiles" on): what is missing goes to <folder>/cache, z/x/y.pbf.
    static void setOnline(bool on);
    static bool onlineSource(void);
    // the tile load() drew last was not the one wanted (only its parent's lines, or nothing): worth fetching
    static bool lastTilePartial(void);
    // on the fetching task: gets the tile of name (a z/x/y path) from OpenFreeMap into the cache
    static bool fetchTile(const char *name);

  private:
    bool loadMvt(const char *name, void *img);
    ITileService *fallback;
};
