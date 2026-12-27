#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#include "graphics/map/MapCard.h"
#include "graphics/map/MapRegions.h"
#include "graphics/view/TFT/KeyboardView_320x240.h"
#include "util/ILog.h"
#include <algorithm>
#include <cstdio>

/**
 * Maps (Settings, or the Maps tile): everything the card holds below /maps, the regions by source with Update and
 * Delete, the other maps with Show and Delete, all of them at once with Delete all maps; and Download a region: a state or province from Contournado's list, its contour lines and hillshade from
 * Contournado, its map from OpenFreeMap in parts. Downloads run in the background while Wi-Fi is up.
 */

namespace
{
std::vector<mapregions::Country> countryList;
std::vector<mapregions::Area> areaList;
std::vector<mapregions::Installed> regionList;
std::vector<mapcard::Set> setList; // the maps on the card that are no regions
std::string freeText;              // " · 12.3 GB free", as of the last look at the card
size_t areaChosen = 0;
int regionCount = -1; // regions on the card, for the tile; -1: not read yet
bool wasRunning = false;
bool wasDeleting = false;
uint32_t cardSeen = 0; // the mount of the card on which a deletion begun before was looked for
uint32_t shownAt = 0;         // when the list was last brought up to date

std::string megabytes(uint64_t bytes)
{
    char text[24];
    if (bytes >= 1000ull * 1000 * 1000)
        snprintf(text, sizeof(text), "%.1f GB", bytes / 1e9);
    else
        snprintf(text, sizeof(text), "%.0f MB", std::max(1.0, bytes / 1e6));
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

constexpr uint32_t c_regionDownload = 0xFFFF0001, c_regionStop = 0xFFFF0002, c_deleting = 0xFFFF0003, c_deleteAll = 0xFFFF0004;
constexpr uint32_t c_set = 0x10000;    // and up: an entry of setList; below it one of regionList
constexpr uint32_t c_deleteFor = 25;   // ms of deleting between two looks at the keys

std::string KeyboardView_320x240::mapRegionsSummary(void) const
{
    const mapregions::Progress p = mapregions::progress();
    if (p.running && p.total) {
        char text[32];
        snprintf(text, sizeof(text), "Downloading %u%%", (unsigned)(p.done * 100 / p.total));
        return text;
    }
    if (mapcard::progress().running)
        return "Deleting";
    return "";
}

void KeyboardView_320x240::mapRegionsTile(std::string &value, std::string &sub, bool &accent)
{
    const mapregions::Progress p = mapregions::progress();
    if (p.running && p.total) {
        value = std::to_string((unsigned)(p.done * 100 / p.total)) + "%";
        sub = p.what;
        accent = true;
        return;
    }
    if (mapcard::progress().running) {
        value = std::to_string(mapcard::progress().files);
        sub = "files deleted";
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

void KeyboardView_320x240::openMapRegions(bool rescan)
{
    if (rescan && !ensureStorage()) {
        toast("No SD card");
        return;
    }
    mapregions::setStorage(storage);
    if (rescan) {
        regionList = mapregions::installed();
        regionCount = (int)regionList.size();
        std::vector<std::string> known;
        for (const mapregions::Installed &r : regionList)
            known.insert(known.end(), r.paths.begin(), r.paths.end());
        setList = mapcard::sets(*storage, known);
        StorageInfo info;
        freeText = storage->info(info) && info.statsValid && info.size ? " · " + megabytes(info.free) + " free" : "";
    }
    std::vector<std::string> items;
    std::vector<uint32_t> values;
    const mapregions::Progress p = mapregions::progress();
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
    const std::string inView = mapStyleShown();
    for (size_t i = 0; i < setList.size(); i++) {
        const mapcard::Set &s = setList[i];
        items.push_back((s.style && s.name == inView ? "> " : "") + s.name + ": " + s.kind + (s.bytes ? ", " + megabytes(s.bytes) : ""));
        values.push_back(c_set + (uint32_t)i);
    }
    const mapcard::Progress d = mapcard::progress();
    if (d.running) {
        items.push_back("Deleting: " + std::to_string(d.files) + " files so far");
        values.push_back(c_deleting);
    }
    if (!regionList.empty() || !setList.empty()) {
        items.push_back("Delete all maps");
        values.push_back(c_deleteAll);
    }
    openPicker(Setting::MapRegions, ("Maps" + freeText).c_str(), std::move(items), std::move(values), -1,
               "Contours, hillshade: Contournado. Map: OpenFreeMap, (c) OpenMapTiles, data from OpenStreetMap");
    if (p.running && p.total)
        popup.progress = (int32_t)(p.done * 1000 / p.total);
    shownAt = lv_tick_get();
}

/**
 * The question before a deletion. what: an entry of the list, or c_deleteAll.
 */
void KeyboardView_320x240::askMapDelete(uint32_t what, const std::string &name)
{
    if (mapregions::progress().running) {
        toast("Stop the download first"); // it writes into the same folders
        return;
    }
    const bool all = what == c_deleteAll;
    openPicker(Setting::MapDelete, all ? "Are you sure?" : ("Delete " + name + "?").c_str(), {"Cancel", all ? "Yes, delete all maps" : "Delete it"},
               {0, 1}, -1, all ? "Every map, contour line, and hillshade on the card. Towns, roads, and waypoints stay" : "", what);
}

void KeyboardView_320x240::deleteMaps(uint32_t what)
{
    if (!ensureStorage() || mapregions::progress().running)
        return;
    const std::string style = mapStyleShown();
    releaseMap();
    bool gone = true;
    std::string name = "All maps";
    if (what == c_deleteAll) {
        gone = mapcard::discard(*storage, "/maps");
        if (storage->exists("/map"))
            gone = mapcard::discard(*storage, "/map") && gone;
    } else if (what >= c_set && what - c_set < setList.size()) {
        const mapcard::Set &s = setList[what - c_set];
        name = s.name;
        for (const std::string &path : s.paths)
            gone = mapcard::discard(*storage, path) && gone;
    } else if (what < regionList.size()) {
        const mapregions::Installed r = regionList[what];
        name = r.name + ": " + sourceName(r.source);
        gone = mapregions::remove(r);
    }
    toast(gone ? (name + " deleted").c_str() : "The card would not delete it", 3000);
    regionCount = -1;
    rechooseMap(style);
    openMapRegions();
    wasDeleting = mapcard::progress().running; // a small one ends before the next look: the list is told then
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
        } else if (value == c_deleting) {
            toast("It goes on by itself, also after a restart", 3000);
        } else if (value == c_deleteAll) {
            askMapDelete(c_deleteAll, "all maps");
        } else if (value >= c_set && value - c_set < setList.size()) {
            const mapcard::Set &s = setList[value - c_set];
            std::vector<std::string> items;
            std::vector<uint32_t> values;
            if (s.style) {
                items.push_back("Show on the map");
                values.push_back(0);
            }
            items.push_back("Delete");
            values.push_back(1);
            openPicker(Setting::MapSetMenu, (s.name + ": " + s.kind).c_str(), std::move(items), std::move(values), -1, "", value);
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
            askMapDelete(target, r.name + ": " + sourceName(r.source));
        } else if (!wifiUp) {
            toast("Wi-Fi first: Settings, Wi-Fi");
        } else if (value == 2 ? mapregions::nextOpenFreeMapPart(r, error) : mapregions::update(r, error)) {
            toast((r.name + ": downloading").c_str());
        } else {
            toast(error.c_str(), 4000);
        }
        return true;
    }
    case Setting::MapSetMenu: {
        if (target < c_set || target - c_set >= setList.size())
            return true;
        const mapcard::Set &s = setList[target - c_set];
        if (value == 1) {
            askMapDelete(target, s.name);
        } else if (s.style) {
            prefs.mapStyle = s.name;
            savePrefs();
            rechooseMap(s.name); // before the map was opened first: it opens with it
            toast((s.name + " is the map now").c_str());
        }
        return true;
    }
    case Setting::MapDelete:
        if (value == 1)
            deleteMaps(target);
        else
            openMapRegions();
        return true;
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
                   "Sizes: contour lines; the hillshade is looked up when you pick one");
        return true;
    }
    case Setting::MapArea: {
        if (value >= areaList.size())
            return true;
        areaChosen = value;
        mapregions::hillshade(areaList[value]); // its pieces, where Contournado has made them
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
        // Contournado brings the hillshade made; where it has none yet, the map shades from the elevation
        std::string error;
        if (value == 0 ? mapregions::startContournado(a, error) : mapregions::startOpenFreeMap(a, error))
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
    const bool running = mapregions::progress().running;
    const std::string message = mapregions::takeMessage();
    if (!message.empty()) {
        toast(message.c_str(), 4000);
        regionCount = -1;
        // what came is shown at once
        rechooseMap(mapStyleShown());
    }
    // deleted maps: on with it, a little at a time; and what a restart or a pulled card left undone, once a mount
    if (mounted && storage) {
        if (cardSeen != storage->generation() + 1) {
            cardSeen = storage->generation() + 1;
            mapcard::resume(*storage);
        }
        mapcard::step(*storage, c_deleteFor);
    }
    const bool deleting = mapcard::progress().running;
    if (wasDeleting && !deleting && mapcard::progress().failed)
        toast("The card would not delete some map files", 4000);
    // the list, while it shows, follows the work: once a second, and at once when it starts or ends
    const bool changed = wasRunning != running || wasDeleting != deleting;
    if ((changed || ((running || deleting) && lv_tick_elaps(shownAt) > 1000)) && menu == Menu::Pick &&
        popup.what == Setting::MapRegions) {
        const size_t focus = popup.focus, top = popup.top;
        openMapRegions(changed);
        popup.focus = std::min(focus, popup.items.size() - 1);
        popup.top = top;
    }
    if (changed)
        dirty = true;
    wasRunning = running;
    wasDeleting = deleting;
}

#endif
