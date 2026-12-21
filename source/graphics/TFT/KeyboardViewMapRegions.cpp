#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#include "graphics/map/MapRegions.h"
#include "graphics/map/MapTileSettings.h"
#include "graphics/map/VectorTileService.h"
#include "graphics/view/TFT/KeyboardView_320x240.h"
#include "util/ILog.h"
#include <cstdio>

/**
 * Maps and regions (Settings, Wi-Fi page): what is on the card by region and source, with Update and Delete,
 * and Download a region: a state or province from Contournado's list, its contour lines and hillshade from
 * Contournado, its map from OpenFreeMap in parts. Downloads run in the background while Wi-Fi is up.
 */

namespace
{
std::vector<mapregions::Country> countryList;
std::vector<mapregions::Area> areaList;
std::vector<mapregions::Installed> regionList;
size_t areaChosen = 0;
int regionCount = -1; // regions on the card, for the tile; -1: not read yet
bool wasRunning = false;
bool wasShading = false;
bool shadeAfter = false;      // the hillshade is made once the download is done
std::string shadeName;        // of the region it is made for
std::vector<std::string> shadeArchives; // the card's elevation files, for "Prepare hillshade"
uint32_t shownAt = 0;         // when the list was last brought up to date

// "about 25 min", "1 h 10 min", "under a minute"
std::string timeLeft(uint32_t seconds)
{
    char text[32];
    if (seconds < 60)
        return "under a minute";
    if (seconds < 3600)
        snprintf(text, sizeof(text), "%u min", (unsigned)((seconds + 30) / 60));
    else
        snprintf(text, sizeof(text), "%u h %u min", (unsigned)(seconds / 3600), (unsigned)(seconds % 3600 / 60));
    return text;
}

std::string shadeLine(const VectorTileService::ShadeProgress &s)
{
    return "Stop · " + timeLeft(s.secondsLeft) + " left" + (s.paused ? " · paused: map" : "");
}

std::string megabytes(uint64_t bytes)
{
    char text[24];
    if (bytes >= 1000ull * 1000 * 1000)
        snprintf(text, sizeof(text), "%.1f GB", bytes / 1e9);
    else
        snprintf(text, sizeof(text), "%.0f MB", bytes / 1e6 + 0.5);
    return text;
}

std::string sourceName(const std::string &source)
{
    return source == "openfreemap" ? "map" : "contours";
}

uint32_t partsOf(uint32_t tiles)
{
    return (tiles + mapregions::c_partTiles - 1) / mapregions::c_partTiles;
}
} // namespace

constexpr uint32_t c_regionDownload = 0xFFFF0001, c_regionStop = 0xFFFF0002, c_regionShade = 0xFFFF0003,
                   c_shadeStop = 0xFFFF0004;
// the answers to "prepare the hillshade?"
constexpr uint32_t c_askDownloadOnly = 0, c_askDownloadShade = 1, c_askShadeNow = 2, c_askNotNow = 3;

std::string KeyboardView_320x240::mapRegionsSummary(void) const
{
    const VectorTileService::ShadeProgress s = VectorTileService::shadingProgress();
    if (s.running && s.total)
        return "Hillshade " + std::to_string((unsigned)((uint64_t)s.done * 100 / s.total)) + "%";
    const mapregions::Progress p = mapregions::progress();
    if (p.running && p.total) {
        char text[32];
        snprintf(text, sizeof(text), "Downloading %u%%", (unsigned)(p.done * 100 / p.total));
        return text;
    }
    return "";
}

void KeyboardView_320x240::mapRegionsTile(std::string &value, std::string &sub, bool &accent)
{
    const VectorTileService::ShadeProgress s = VectorTileService::shadingProgress();
    if (s.running && s.total) {
        value = std::to_string((unsigned)((uint64_t)s.done * 100 / s.total)) + "%";
        sub = "Hillshade · " + timeLeft(s.secondsLeft);
        accent = true;
        return;
    }
    const mapregions::Progress p = mapregions::progress();
    if (p.running && p.total) {
        value = std::to_string((unsigned)(p.done * 100 / p.total)) + "%";
        sub = p.what;
        accent = true;
        return;
    }
    if (regionCount < 0 && storage) {
        mapregions::setStorage(storage);
        regionCount = (int)mapregions::installed().size();
    }
    value = regionCount > 0 ? std::to_string(regionCount) : "--";
    sub = regionCount == 1 ? "region · OK: open" : regionCount > 1 ? "regions · OK: open" : "OK: get maps";
}

void KeyboardView_320x240::openMapRegions(void)
{
    mapregions::setStorage(storage);
    regionList = mapregions::installed();
    regionCount = (int)regionList.size();
    std::vector<std::string> items;
    std::vector<uint32_t> values;
    const mapregions::Progress p = mapregions::progress();
    const VectorTileService::ShadeProgress shading = VectorTileService::shadingProgress();
    // the card's elevation files, for "Prepare hillshade"
    shadeArchives.clear();
    if (storage)
        storage->list("/maps/elevation", [&](const char *name, bool isDir) {
            const size_t length = strlen(name);
            if (!isDir && length > 8 && strcmp(name + length - 8, ".pmtiles") == 0 && name[0] != '.')
                shadeArchives.push_back(std::string("/maps/elevation/") + name);
        });
    if (shading.running) {
        items.push_back(shadeLine(shading));
        values.push_back(c_shadeStop);
    }
    if (p.running) {
        char text[96];
        snprintf(text, sizeof(text), "Stop: %s, %s of %s (%u%%)", p.what.c_str(), megabytes(p.done).c_str(), megabytes(p.total).c_str(),
                 (unsigned)(p.total ? p.done * 100 / p.total : 0));
        if (p.what.find("OpenFreeMap") != std::string::npos)
            snprintf(text, sizeof(text), "Stop: %s, tile %u of %u", p.what.c_str(), (unsigned)p.done, (unsigned)p.total);
        items.push_back(text);
        values.push_back(c_regionStop);
    } else {
        items.push_back("Download a region");
        values.push_back(c_regionDownload);
    }
    if (!shading.running && !shadeArchives.empty()) {
        items.push_back("Prepare hillshade");
        values.push_back(c_regionShade);
    }
    for (size_t i = 0; i < regionList.size(); i++) {
        const mapregions::Installed &r = regionList[i];
        std::string line = r.name + ": " + sourceName(r.source) + ", " + megabytes(r.bytes);
        if (r.source == "openfreemap" && !r.complete()) {
            char part[40];
            snprintf(part, sizeof(part), ", %u/%u", (unsigned)partsOf(r.nextTile), (unsigned)partsOf(r.tiles));
            line += part;
        }
        items.push_back(line);
        values.push_back((uint32_t)i);
    }
    std::string title = "Maps and regions";
    if (shading.running)
        title = "Hillshade: " + std::to_string(shading.done) + " of " + std::to_string(shading.total) + " tiles";
    openPicker(Setting::MapRegions, title.c_str(), std::move(items), std::move(values), -1,
               "Contours and hillshade: Contournado. Map: OpenFreeMap, (c) OpenMapTiles, data from OpenStreetMap");
    if (shading.running && shading.total)
        popup.progress = (int32_t)((uint64_t)shading.done * 1000 / shading.total);
    else if (p.running && p.total)
        popup.progress = (int32_t)(p.done * 1000 / p.total);
    shownAt = lv_tick_get();
}

// "prepare the hillshade?": what it takes, before it starts
void KeyboardView_320x240::askShading(const std::string &name, uint32_t tiles, bool download)
{
    const uint32_t seconds = (uint32_t)((uint64_t)tiles * VectorTileService::c_shadeGuessMs / 1000);
    const std::string cost = "About " + timeLeft(seconds) + " and " + megabytes((uint64_t)tiles * VectorTileService::c_shadeBytes) +
                             " of the card. It pauses while the map shows.";
    shadeName = name;
    if (download)
        openPicker(Setting::MapShadeAsk, (name + ": prepare the hillshade?").c_str(),
                   {"Download, then prepare it", "Download only"}, {c_askDownloadShade, c_askDownloadOnly}, -1, cost.c_str());
    else
        openPicker(Setting::MapShadeAsk, "Prepare the hillshade?", {"Prepare it now", "Not now"}, {c_askShadeNow, c_askNotNow}, -1,
                   cost.c_str());
}

void KeyboardView_320x240::openRegionCountries(void)
{
    if (!wifiUp) {
        toast("Wi-Fi first: Settings, Wi-Fi");
        return;
    }
    std::string error;
    if (!mapregions::countries(countryList, error)) {
        toast(("Contournado's list: " + error).c_str(), 4000);
        return;
    }
    std::vector<std::string> items;
    for (const mapregions::Country &c : countryList)
        items.push_back(c.name);
    openPicker(Setting::MapCountry, "Download a region", std::move(items));
}

bool KeyboardView_320x240::regionsPick(Setting what, uint32_t value, uint32_t target)
{
    switch (what) {
    case Setting::MapRegions:
        if (value == c_regionDownload) {
            openRegionCountries();
        } else if (value == c_regionStop) {
            mapregions::cancel();
            toast("Download stopped");
        } else if (value == c_shadeStop) {
            VectorTileService::stopShading();
            toast("Hillshade stopped; what is made stays");
        } else if (value == c_regionShade) {
            askShading("the card's regions", VectorTileService::shadeTilesOf(shadeArchives), false);
        } else if (value < regionList.size()) {
            const mapregions::Installed &r = regionList[value];
            std::vector<std::string> items;
            std::vector<uint32_t> values;
            if (r.source == "openfreemap" && !r.complete()) {
                char text[48];
                snprintf(text, sizeof(text), "Download part %u of %u", (unsigned)partsOf(r.nextTile) + 1,
                         (unsigned)partsOf(r.tiles));
                items.push_back(text);
                values.push_back(2);
            }
            items.push_back("Update map");
            values.push_back(0);
            items.push_back("Delete");
            values.push_back(1);
            openPicker(Setting::MapRegionMenu, (r.name + ": " + sourceName(r.source)).c_str(), std::move(items),
                       std::move(values), -1, "", value);
        }
        return true;
    case Setting::MapRegionMenu: {
        if (target >= regionList.size())
            return true;
        const mapregions::Installed r = regionList[target];
        std::string error;
        if (value == 1) {
            mapregions::remove(r);
            toast((r.name + ": " + sourceName(r.source) + " deleted").c_str());
            if (mapShown)
                selectMapStyle(MapTileSettings::getTileStyle());
        } else if (!wifiUp) {
            toast("Wi-Fi first: Settings, Wi-Fi");
        } else if (value == 2 ? mapregions::nextOpenFreeMapPart(r, error) : mapregions::update(r, error)) {
            toast((r.name + ": downloading").c_str());
        } else {
            toast(error.c_str(), 4000);
        }
        return true;
    }
    case Setting::MapCountry: {
        if (value >= countryList.size())
            return true;
        std::string error;
        if (!mapregions::areas(countryList[value], areaList, error)) {
            toast(("Contournado's list: " + error).c_str(), 4000);
            return true;
        }
        std::vector<std::string> items;
        for (const mapregions::Area &a : areaList)
            items.push_back(a.name + ", " + megabytes(a.mapBytes()));
        openPicker(Setting::MapArea, countryList[value].name.c_str(), std::move(items), {}, -1,
                   "Sizes: contours and hillshade");
        return true;
    }
    case Setting::MapArea: {
        if (value >= areaList.size())
            return true;
        areaChosen = value;
        const mapregions::Area &a = areaList[value];
        const uint32_t tiles = mapregions::openFreeMapTiles(a.west, a.south, a.east, a.north);
        char ofm[96];
        snprintf(ofm, sizeof(ofm), "Map, %u parts", (unsigned)partsOf(tiles));
        if (partsOf(tiles) == 1)
            snprintf(ofm, sizeof(ofm), "Map, 1 part");
        openPicker(Setting::MapAreaSource, a.name.c_str(), {"Contours + hillshade, " + megabytes(a.mapBytes()), ofm}, {0, 1}, -1,
                   "Contours: Contournado. Map: OpenFreeMap, up to 50 MB a part, each part started by you");
        return true;
    }
    case Setting::MapAreaSource: {
        if (areaChosen >= areaList.size())
            return true;
        const mapregions::Area &a = areaList[areaChosen];
        bool readyShading = false; // Contournado made the hillshade itself: nothing to prepare
        for (const mapregions::File &f : a.files)
            readyShading = readyShading || f.name.find("-hillshade.pmtiles") != std::string::npos;
        std::string error;
        if (value == 0 && readyShading) {
            if (mapregions::startContournado(a, error))
                toast((a.name + ": downloading").c_str());
            else
                toast(error.c_str(), 4000);
            return true;
        }
        if (value == 0) {
            askShading(a.name, VectorTileService::shadeTiles(a.west, a.south, a.east, a.north), true);
            return true;
        }
        if (mapregions::startOpenFreeMap(a, error))
            toast((a.name + ": downloading").c_str());
        else
            toast(error.c_str(), 4000);
        return true;
    }
    case Setting::MapShadeAsk: {
        if (value == c_askShadeNow) {
            if (VectorTileService::startShading(shadeArchives, shadeName))
                toast("Hillshade: preparing");
            else
                toast("Hillshade: nothing to prepare", 3000);
            return true;
        }
        if (value == c_askNotNow || areaChosen >= areaList.size())
            return true;
        const mapregions::Area &a = areaList[areaChosen];
        std::string error;
        shadeAfter = value == c_askDownloadShade;
        if (mapregions::startContournado(a, error))
            toast((a.name + ": downloading").c_str());
        else
            toast(error.c_str(), 4000);
        return true;
    }
    default:
        return false;
    }
}

void KeyboardView_320x240::regionsTask(void)
{
    if (!wifiUp) {
        if (mapregions::progress().running)
            mapregions::cancel();
    } else if (!mapShown) {
        // not under the map: its own tile fetching needs the memory a second secure connection would take
        mapregions::step();
    }
    // the hillshade made ahead waits while the map shows: both decode, and there is memory for one
    VectorTileService::pauseShading(mapShown);
    const bool running = mapregions::progress().running;
    const std::string message = mapregions::takeMessage();
    if (!message.empty()) {
        toast(message.c_str(), 4000);
        regionCount = -1;
        // what came is shown at once
        if (mapShown)
            selectMapStyle(MapTileSettings::getTileStyle());
    }
    const std::string elevation = mapregions::takeElevation();
    if (shadeAfter && !running) {
        shadeAfter = false;
        if (!elevation.empty() && VectorTileService::startShading({elevation}, shadeName))
            toast((shadeName + ": preparing the hillshade").c_str(), 4000);
    }
    const VectorTileService::ShadeProgress shading = VectorTileService::shadingProgress();
    if (wasShading && !shading.running)
        toast((shading.name + ": hillshade " + (shading.done >= shading.total ? "ready" : "stopped")).c_str(), 4000);
    // the list, while it shows, follows the work
    if ((shading.running || running || wasShading != shading.running || wasRunning != running) && menu == Menu::Pick &&
        popup.what == Setting::MapRegions && lv_tick_elaps(shownAt) > 1000) {
        const size_t focus = popup.focus, top = popup.top;
        openMapRegions();
        popup.focus = std::min(focus, popup.items.size() - 1);
        popup.top = top;
    }
    wasShading = shading.running;
    if (running != wasRunning)
        dirty = true;
    wasRunning = running;
}

#endif
