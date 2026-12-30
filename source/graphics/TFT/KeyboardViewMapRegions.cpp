#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#if defined(ARDUINO_ARCH_ESP32)
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif
#include "graphics/map/MapCard.h"
#include "graphics/map/MapRegions.h"
#include "graphics/view/TFT/KeyboardView_320x240.h"
#include "util/BoxNeighbors.h"
#include "util/ILog.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <set>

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
std::vector<size_t> areaOffered; // of areaList: what is next to the one picked, or all of them
std::set<size_t> areaMarked;     // of areaList: to be downloaded with it
uint8_t areaKinds = mapregions::AllKinds; // what of them
bool areaAll = false;            // all are offered
std::set<size_t> areaAsked;      // the marked ones whose hillshade was asked for: once each
uint64_t freeBytes = 0;          // on the card, with freeText; 0: not known
uint32_t nextTried = 0;          // when the next area of the queue was last begun
int regionCount = -1; // regions on the card, for the tile; -1: not read yet
bool wasRunning = false;
bool wasDeleting = false;
uint32_t deleteAgain = 0;             // when a deletion the card refused is tried once more; 0: not
uint8_t deleteTries = 0;
std::atomic<bool> cardAtWork{false}; // read by the task that puts the processor to sleep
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

std::string kindName(uint8_t kinds)
{
    return kinds == mapregions::Contours ? "contours" : kinds == mapregions::Hillshade ? "hillshade" : "contours + hillshade";
}

std::string sourceName(const mapregions::Installed &region)
{
    return region.source == "openfreemap" ? "map" : kindName(region.kinds);
}

uint32_t partsOf(uint32_t tiles)
{
    return (tiles + mapregions::c_partTiles - 1) / mapregions::c_partTiles;
}
} // namespace

constexpr uint32_t c_regionDownload = 0xFFFF0001, c_regionStop = 0xFFFF0002, c_deleting = 0xFFFF0003, c_deleteAll = 0xFFFF0004,
                   c_waiting = 0xFFFF0005, c_start = 0xFFFF0006, c_allAreas = 0xFFFF0007,
                   c_here = 0xFFFF0008, c_around = 0xFFFF0009;
constexpr double c_aroundMiles = 25; // at most latitudes that is one part of OpenFreeMap's, see c_partTiles
constexpr size_t c_mostNeighbors = 16;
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
    sub = regionCount == 1 ? "region · OK: open" : regionCount > 1 ? "regions · OK: open" : "OK: download maps";
}

void KeyboardView_320x240::openMapRegions(bool rescan)
{
    if (rescan && !askStorage()) {
        toast(noCardText());
        return;
    }
    mapregions::setStorage(storage);
    if (rescan) {
        regionList = mapregions::installed();
        for (mapregions::Installed &r : regionList) {
            // one that was found again on the card: by the town in its middle, where that is known
            if (r.source != "openfreemap" || r.name.compare(0, strlen(mapregions::c_aroundName), mapregions::c_aroundName) != 0 || !openTowns())
                continue;
            const TownIndex::Place middle = towns.find((int32_t)((r.south + r.north) * 0.5e7), (int32_t)((r.west + r.east) * 0.5e7));
            if (middle.town.valid())
                r.name = mapregions::c_aroundName + middle.town.name;
        }
        regionCount = (int)regionList.size();
        std::vector<std::string> known;
        for (const mapregions::Installed &r : regionList)
            known.insert(known.end(), r.paths.begin(), r.paths.end());
        if (mapregions::progress().running || mapregions::progress().waiting)
            known.push_back(mapcard::c_partFiles);
        setList = mapcard::sets(*storage, known);
        StorageInfo info;
        const bool spaceKnown = storage->info(info) && info.statsValid && info.size;
        freeText = spaceKnown ? " · " + megabytes(info.free) + " free" : "";
        freeBytes = spaceKnown ? info.free : 0;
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
        items.push_back(p.trouble.empty() ? std::string(text) : text + (" · " + p.trouble));
        values.push_back(c_regionStop);
    } else {
        items.push_back("Download a region");
        values.push_back(c_regionDownload);
        const mapregions::Area around = aroundHere();
        if (!around.code.empty()) {
            items.push_back("Map, " + around.name);
            values.push_back(c_around);
        }
    }
    if (p.waiting) {
        items.push_back((p.held ? "Paused: " : "Next: ") + p.next + (p.waiting > 1 ? " and " + std::to_string(p.waiting - 1) + " more" : ""));
        values.push_back(c_waiting);
    }
    for (size_t i = 0; i < regionList.size(); i++) {
        const mapregions::Installed &r = regionList[i];
        std::string line = r.name + ": " + megabytes(r.bytes); // first, what is cut off at the end is the longest
        if (r.source == "openfreemap" && !r.complete()) {
            char part[40];
            snprintf(part, sizeof(part), ", %u/%u", (unsigned)partsOf(r.nextTile), (unsigned)partsOf(r.tiles));
            line += part;
        } else if (!r.complete()) {
            line += ", " + std::to_string(r.nextTile) + " of " + std::to_string(r.tiles) + " files";
        }
        line += ", " + sourceName(r);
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
    if (mapregions::progress().busy()) {
        toast("Stop the download first"); // it writes into the same folders
        return;
    }
    const bool all = what == c_deleteAll;
    openPicker(Setting::MapDelete, all ? "Are you sure?" : ("Delete " + name + "?").c_str(), {"Cancel", all ? "Yes, delete all maps" : "Delete"},
               {0, 1}, -1, all ? "Deletes all maps, contour lines, and hillshade. Towns, roads, and waypoints are kept" : "", what);
}

void KeyboardView_320x240::deleteMaps(uint32_t what)
{
    if (!ensureStorage() || mapregions::progress().busy())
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
        name = r.name + ": " + sourceName(r);
        gone = mapregions::remove(r);
    }
    toast(gone ? (name + " deleted").c_str() : "Could not delete from the SD card", 3000);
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
    std::vector<uint32_t> values;
    // the state this device is in, unless its maps are here
    const std::string here = stateHere();
    const bool have = std::any_of(regionList.begin(), regionList.end(), [&here](const mapregions::Installed &r) {
        return r.source == "contournado" && r.complete() && (r.area == here || r.area.compare(0, here.size() + 1, here + "-") == 0);
    });
    if (!here.empty() && !have) {
        std::string state = here.substr(here.size() - 2);
        for (char &c : state)
            c = (char)toupper((unsigned char)c);
        items.push_back("Here: " + ownPlace().town.name + ", " + state);
        values.push_back(c_here);
    }
    for (size_t i = 0; i < countryList.size(); i++) {
        items.push_back(countryList[i].name);
        values.push_back((uint32_t)i);
    }
    openPicker(Setting::MapCountry, "Download a region", std::move(items), std::move(values));
}

/**
 * OpenFreeMap's map of the country around this device; no code when the position is not known or that map is here.
 */
mapregions::Area KeyboardView_320x240::aroundHere(void)
{
    const NodeRecord *own = nodeStore.find(ownNode);
    if (!own || !own->position.hasCoordinates())
        return {};
    const double latitude = own->position.latitude * 1e-7, longitude = own->position.longitude * 1e-7;
    for (const mapregions::Installed &r : regionList) {
        // whichever map of OpenFreeMap has this place well inside it
        const double high = (r.north - r.south) / 4, wide = (r.east - r.west) / 4;
        if (r.source == "openfreemap" && latitude > r.south + high && latitude < r.north - high && longitude > r.west + wide && longitude < r.east - wide)
            return {};
    }
    const TownIndex::Place &place = ownPlace();
    char name[80];
    snprintf(name, sizeof(name), "%.0f miles around %.40s", c_aroundMiles, place.town.valid() ? place.town.name.c_str() : "here");
    return mapregions::around(latitude, longitude, c_aroundMiles, name);
}

std::string KeyboardView_320x240::stateHere(void)
{
    // the town data is of the US: "Washington County, VT"
    const TownIndex::Place &place = ownPlace();
    const std::string &area = place.town.area;
    if (!place.town.valid() || area.size() < 4 || area.compare(area.size() - 4, 2, ", ") != 0)
        return "";
    std::string code = "us-";
    for (size_t i = area.size() - 2; i < area.size(); i++) {
        if (!isalpha((unsigned char)area[i]))
            return "";
        code += (char)tolower((unsigned char)area[i]);
    }
    return code;
}

std::vector<size_t> KeyboardView_320x240::areasHere(void)
{
    const NodeRecord *own = nodeStore.find(ownNode);
    if (!own || !own->position.hasCoordinates())
        return {};
    std::vector<GeoBox> boxes;
    for (const mapregions::Area &a : areaList)
        boxes.push_back({a.west, a.south, a.east, a.north});
    std::vector<size_t> out = boxesAround(boxes, own->position.latitude * 1e-7, own->position.longitude * 1e-7);
    // the boxes of neighbors overlap; the town data knows the state
    const std::string state = stateHere();
    const auto known = [&state](size_t i) {
        return !state.empty() && (areaList[i].code == state || areaList[i].code.compare(0, state.size() + 1, state + "-") == 0);
    };
    if (std::any_of(out.begin(), out.end(), known))
        out.erase(std::remove_if(out.begin(), out.end(), [&known](size_t i) { return !known(i); }), out.end());
    out.erase(std::remove_if(out.begin(), out.end(),
                             [](size_t i) {
                                 return std::any_of(regionList.begin(), regionList.end(), [i](const mapregions::Installed &r) {
                                     return r.source == "contournado" && r.complete() && r.area == areaList[i].code;
                                 });
                             }),
              out.end());
    if (out.size() > 3)
        out.resize(3);
    return out;
}

bool KeyboardView_320x240::openAreas(size_t country)
{
    std::string error;
    if (country >= countryList.size() || !mapregions::areas(countryList[country], areaList, error)) {
        toast(("Contournado's list: " + error).c_str(), 4000);
        return false;
    }
    std::vector<std::string> items;
    std::vector<uint32_t> values;
    const std::vector<size_t> here = areasHere();
    for (size_t i : here) {
        items.push_back("Near you: " + areaList[i].name + ", " + megabytes(areaList[i].mapBytes(mapregions::Contours)));
        values.push_back((uint32_t)i);
    }
    for (size_t i = 0; i < areaList.size(); i++) {
        if (std::find(here.begin(), here.end(), i) != here.end())
            continue;
        items.push_back(areaList[i].name + ", " + megabytes(areaList[i].mapBytes(mapregions::Contours)));
        values.push_back((uint32_t)i);
    }
    openPicker(Setting::MapArea, countryList[country].name.c_str(), std::move(items), std::move(values), -1,
               "Sizes are for contour lines. Hillshade is much larger and can be selected next");
    return true;
}

void KeyboardView_320x240::pickArea(size_t index)
{
    if (index >= areaList.size())
        return;
    areaChosen = index;
    mapregions::hillshade(areaList[index]); // its pieces, where Contournado has made them
    const mapregions::Area &a = areaList[index];
    const uint32_t tiles = mapregions::openFreeMapTiles(a.west, a.south, a.east, a.north);
    char ofm[96];
    snprintf(ofm, sizeof(ofm), "Map, %u parts", (unsigned)partsOf(tiles));
    if (partsOf(tiles) == 1)
        snprintf(ofm, sizeof(ofm), "Map, 1 part");
    std::vector<std::string> items;
    std::vector<uint32_t> values;
    for (uint8_t kinds : {mapregions::AllKinds, mapregions::Contours, mapregions::Hillshade}) {
        std::string line = kindName(kinds);
        line[0] = (char)toupper((unsigned char)line[0]);
        // the size of the hillshade is not known when its list did not come: it is asked for again at the start
        items.push_back(line + (a.shadeAsked || kinds == mapregions::Contours ? ", " + megabytes(a.mapBytes(kinds)) : ""));
        values.push_back(kinds);
    }
    items.push_back(ofm);
    values.push_back(0);
    openPicker(Setting::MapAreaSource, a.name.c_str(), std::move(items), std::move(values), -1,
               "Contours, hillshade: Contournado. Map: OpenFreeMap, up to 50 MB per part, started one at a time");
}

/**
 * What to download: the area picked, and beside it, to be marked with OK, the areas next to it. They come one
 * after another.
 */
void KeyboardView_320x240::openMoreAreas(size_t focus)
{
    if (areaChosen >= areaList.size())
        return;
    areaOffered.clear();
    if (areaAll) {
        for (size_t i = 0; i < areaList.size(); i++)
            if (i != areaChosen)
                areaOffered.push_back(i);
    } else {
        std::vector<GeoBox> boxes;
        for (const mapregions::Area &a : areaList)
            boxes.push_back({a.west, a.south, a.east, a.north});
        areaOffered = boxNeighbors(boxes, areaChosen, c_mostNeighbors);
        for (size_t i : areaMarked) // marked before, while all were shown
            if (std::find(areaOffered.begin(), areaOffered.end(), i) == areaOffered.end())
                areaOffered.push_back(i);
    }
    uint64_t bytes = areaList[areaChosen].mapBytes(areaKinds);
    for (size_t i : areaMarked)
        bytes += areaList[i].mapBytes(areaKinds);
    std::vector<std::string> items;
    std::vector<uint32_t> values;
    items.push_back(areaMarked.empty() ? "Download " + areaList[areaChosen].name + ", " + megabytes(bytes)
                                       : "Download " + std::to_string(areaMarked.size() + 1) + " regions, " + megabytes(bytes));
    values.push_back(c_start);
    for (size_t i : areaOffered) {
        const mapregions::Area &a = areaList[i];
        const bool have = std::any_of(regionList.begin(), regionList.end(),
                                      [&a](const mapregions::Installed &r) { return r.source == "contournado" && r.complete() && r.area == a.code && (r.kinds & areaKinds) == areaKinds; });
        const bool sized = areaKinds == mapregions::Contours || areaAsked.count(i) || a.shadeAsked;
        items.push_back((areaMarked.count(i) ? "[x] " : "[ ] ") + a.name + (have ? ", downloaded" : sized ? ", " + megabytes(a.mapBytes(areaKinds)) : ""));
        values.push_back((uint32_t)i);
    }
    if (!areaAll && areaOffered.size() + 1 < areaList.size()) {
        items.push_back("More regions");
        values.push_back(c_allAreas);
    }
    openPicker(Setting::MapAreaMore, areaAll ? "Select additional regions" : "Add neighboring regions?", std::move(items), std::move(values), -1,
               !freeBytes || bytes < freeBytes ? ("OK: select. Regions download one at a time" + freeText).c_str()
                                               : ("Not enough space on the SD card" + freeText).c_str());
    popup.focus = std::min(focus, popup.items.size() - 1);
}

bool KeyboardView_320x240::regionsPick(Setting what, uint32_t value, uint32_t target)
{
    switch (what) {
    case Setting::MapRegions:
        if (value == c_regionDownload) {
            openRegionCountries();
        } else if (value == c_regionStop) {
            const bool more = mapregions::progress().waiting > 0;
            mapregions::dropWaiting();
            mapregions::cancel();
            toast(more ? "All downloads stopped" : "Download stopped");
        } else if (value == c_around) {
            const mapregions::Area area = aroundHere();
            std::string error = "No position yet";
            if (!wifiUp)
                toast("Wi-Fi first: Settings, Wi-Fi");
            else if (!area.code.empty() && mapregions::startOpenFreeMap(area, error))
                toast((area.name + ": " + std::to_string(mapregions::aroundTiles(area)) + " tiles").c_str(), 3000);
            else
                toast(error.c_str(), 4000);
        } else if (value == c_waiting) {
            const mapregions::Progress p = mapregions::progress();
            openPicker(Setting::MapWaiting, (p.held ? "Paused: " + p.next : "Waiting: " + p.next).c_str(),
                       p.held ? std::vector<std::string>{"Continue", "Remove from queue"} : std::vector<std::string>{"Back", "Remove from queue"},
                       {0, 1}, -1, p.held ? "The previous download did not complete" : "Regions download one at a time while Wi-Fi is on");
        } else if (value == c_deleting) {
            toast("It continues by itself, also after a restart", 3000);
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
                // a part that ended early is continued, not a new one
                items.push_back(r.nextTile % mapregions::c_partTiles ? "Continue" : text);
                values.push_back(2);
            } else if (!r.complete()) {
                items.push_back("Continue");
                values.push_back(0);
            }
            if (r.complete() || r.source == "openfreemap") {
                items.push_back("Update");
                values.push_back(0);
            }
            if (r.source == "contournado" && r.kinds != mapregions::AllKinds) {
                items.push_back(r.kinds == mapregions::Contours ? "Add hillshade" : "Add contours");
                values.push_back(3);
            }
            items.push_back("Delete");
            values.push_back(1);
            openPicker(Setting::MapRegionMenu, (r.name + ": " + sourceName(r)).c_str(), std::move(items),
                       std::move(values), -1, "", value);
        }
        return true;
    case Setting::MapRegionMenu: {
        if (target >= regionList.size())
            return true;
        const mapregions::Installed r = regionList[target];
        std::string error;
        if (value == 1) {
            askMapDelete(target, r.name + ": " + sourceName(r));
        } else if (!wifiUp) {
            toast("Wi-Fi first: Settings, Wi-Fi");
        } else if (value == 2   ? mapregions::nextOpenFreeMapPart(r, error)
                   : value == 3 ? mapregions::update(r, error, mapregions::AllKinds & ~r.kinds)
                                : mapregions::update(r, error)) {
            const mapregions::Progress p = mapregions::progress();
            const unsigned percent = p.total ? (unsigned)(p.done * 100 / p.total) : 0;
            toast((r.name + (value == 3 ? ": downloading " + kindName(mapregions::AllKinds & ~r.kinds) : r.complete() ? ": update found, downloading" : percent ? ": continuing at " + std::to_string(percent) + "%" : ": downloading")).c_str());
        } else {
            toast(error.c_str(), 5000);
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
            toast((s.name + " is now the active map").c_str());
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
        if (value != c_here) {
            openAreas(value);
            return true;
        }
        for (size_t i = 0; i < countryList.size(); i++) {
            if (countryList[i].code != "us" || !openAreas(i))
                continue;
            // straight to the state; where it comes in pieces (Montana), the list with the likeliest on top
            const std::vector<size_t> here = areasHere();
            if (here.size() == 1)
                pickArea(here[0]);
            break;
        }
        return true;
    }
    case Setting::MapArea:
        pickArea(value);
        return true;
    case Setting::MapWaiting:
        if (value == 1)
            mapregions::dropWaiting();
        else
            mapregions::goOn();
        openMapRegions();
        return true;
    case Setting::MapAreaMore: {
        // where the row was, to stay on it
        size_t row = 1;
        while (row <= areaOffered.size() && areaOffered[row - 1] != value)
            row++;
        if (value == c_allAreas) {
            areaAll = true;
            openMoreAreas(1);
        } else if (value == c_start) {
            if (areaChosen >= areaList.size())
                return true;
            uint64_t bytes = areaList[areaChosen].mapBytes(areaKinds);
            for (size_t i : areaMarked)
                bytes += areaList[i].mapBytes(areaKinds);
            if (freeBytes && bytes >= freeBytes) {
                toast(("Not enough space on the SD card" + freeText).c_str(), 3000);
                openMoreAreas();
                return true;
            }
            // the one picked first, then the marked ones as they were offered
            const auto enqueue = [](mapregions::Area &a) {
                a.kinds = areaKinds;
                mapregions::enqueue(a);
            };
            enqueue(areaList[areaChosen]);
            for (size_t i : areaOffered)
                if (areaMarked.count(i))
                    enqueue(areaList[i]);
            const size_t count = areaMarked.size() + 1;
            nextTried = 0;
            toast(count == 1 ? (areaList[areaChosen].name + ": downloading").c_str() : (std::to_string(count) + " regions queued").c_str());
        } else if (value < areaList.size()) {
            if (!areaMarked.erase(value))
                areaMarked.insert(value);
            openMoreAreas(row);
        }
        return true;
    }
    case Setting::MapAreaSource: {
        if (areaChosen >= areaList.size())
            return true;
        const mapregions::Area &a = areaList[areaChosen];
        if (value) {
            areaKinds = (uint8_t)value;
            areaMarked.clear();
            areaAsked.clear();
            areaAll = false;
            openMoreAreas();
            return true;
        }
        std::string error;
        if (mapregions::progress().busy())
            toast("A download is already in progress");
        else if (mapregions::startOpenFreeMap(a, error))
            toast((a.name + ": downloading").c_str());
        else
            toast(error.c_str(), 4000);
        return true;
    }
    default:
        return false;
    }
}

#if defined(ARDUINO_ARCH_ESP32)
// Requests for memory that were turned down: internal RAM gets scarce while a secure connection is made. Noted here
// and logged from the task of the view, since the one who asked may hold locks
namespace
{
volatile uint32_t turnedDown = 0, turnedDownSize = 0, turnedDownCaps = 0;
char turnedDownTask[16] = "";

void memoryTurnedDown(size_t size, uint32_t caps, const char *)
{
    turnedDownSize = size, turnedDownCaps = caps;
    const char *task = xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED ? "" : pcTaskGetName(nullptr);
    strncpy(turnedDownTask, task ? task : "", sizeof(turnedDownTask) - 1);
    turnedDown = turnedDown + 1;
}

void watchMemory(void)
{
    static bool asked = false;
    static uint32_t told = 0, toldAt = 0;
    static size_t lowest = SIZE_MAX;
    if (!asked) {
        asked = true;
        heap_caps_register_failed_alloc_callback(memoryTurnedDown);
    }
    if (lv_tick_elaps(toldAt) < 1000)
        return;
    toldAt = lv_tick_get();
    if (turnedDown != told) {
        ILOG_WARN("memory: %u requests turned down, the last of %u bytes (caps 0x%x) by %s", (unsigned)(turnedDown - told),
                  (unsigned)turnedDownSize, (unsigned)turnedDownCaps, turnedDownTask);
        told = turnedDown;
    }
    const size_t least = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (least + 1024 < lowest) {
        lowest = least;
        ILOG_INFO("memory: internal RAM was down to %u bytes, now %u%s", (unsigned)least,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                  mapregions::progress().running ? ", a map download runs" : "");
    }
}
} // namespace
#endif

void KeyboardView_320x240::regionsTask(void)
{
#if defined(ARDUINO_ARCH_ESP32)
    watchMemory();
#endif
    if (cardTask()) {
        // the archives of the map were open on the card as it was before
        regionCount = -1;
        rechooseMap(mapStyleShown());
        toast("SD card reconnected");
    }
    if (!wifiUp) {
        mapregions::suspend(true); // it goes on by itself when Wi-Fi is back
        mapregions::closeTiles();
    } else if (mapSettled) {
        mapregions::suspend(); // the map's own tiles need the memory
    } else {
        mapregions::closeTiles(); // and the other way round
        const mapregions::Progress p = mapregions::progress();
        if (!p.running && p.waiting && !p.held && mounted && (!nextTried || lv_tick_elaps(nextTried) > 1500)) {
            // asks for the hillshade of the area first, which takes a moment
            nextTried = lv_tick_get() | 1;
            mapregions::setStorage(storage);
            std::string error;
            if (!mapregions::startNext(error) && !error.empty())
                toast(error.c_str(), 4000);
        }
        // not under the map: its own tile fetching needs the memory a second secure connection would take
        mapregions::step();
    }
    if (menu != Menu::Pick && (!areaList.empty() || !countryList.empty())) {
        // the lists to choose from are read anew each time: the hundreds of names in them do not stay
        std::vector<mapregions::Area>().swap(areaList);
        std::vector<mapregions::Country>().swap(countryList);
        areaOffered.clear();
        areaMarked.clear();
        areaAsked.clear();
    }
    if (wifiUp && menu == Menu::Pick && popup.what == Setting::MapAreaMore && (areaKinds & mapregions::Hillshade)) {
        // the hillshade is most of what a region takes: asked for once a region is marked, so that the sum is right
        for (size_t i : areaMarked) {
            if (i >= areaList.size() || !areaAsked.insert(i).second)
                continue;
            mapregions::hillshade(areaList[i]);
            openMoreAreas(popup.focus);
            break;
        }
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
        if (deleteAgain && (int32_t)(lv_tick_get() - deleteAgain) >= 0) {
            deleteAgain = 0;
            mapcard::resume(*storage);
        }
        mapcard::step(*storage, c_deleteFor);
    }
    const bool deleting = mapcard::progress().running;
    if (wasDeleting && !deleting) {
        // one bad answer of the card is not the end of it: some more tries, from where it stopped
        if (mapcard::progress().files > 50)
            deleteTries = 0;
        if (!mapcard::progress().failed)
            deleteTries = 0;
        else if (++deleteTries <= 5)
            deleteAgain = (lv_tick_get() + 10000) | 1;
        else
            toast("Some files could not be deleted from the SD card", 4000);
    }
    cardAtWork = deleting || deleteAgain;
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

/**
 * Asked by the firmware before the processor sleeps: asleep in the middle of it, the card answers with errors, and the
 * thousands of files of a deleted map would take days of short waking moments. A download keeps it awake by its Wi-Fi.
 */
extern "C" bool jinxmesh_card_at_work(void)
{
    return cardAtWork;
}

#endif
