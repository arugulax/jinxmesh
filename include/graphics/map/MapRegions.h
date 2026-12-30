#pragma once
#include "storage/IStorage.h"
#include <cstdint>
#include <string>
#include <vector>

/**
 * Maps of a region fetched over Wi-Fi straight from their sources, and the list of those on the card:
 *  - Contournado (contournado.com): contour lines and elevation of a state or province, and its hillshade where
 *    Contournado has made it, as the files of its releases, checked against their SHA-256;
 *  - OpenFreeMap (openfreemap.org): the map of a state in parts, each part one download within OpenFreeMap's
 *    terms for offline use (at most 3,000 tiles and 50 MB, one request at a time, our own User-Agent), each
 *    started by the user.
 * Files go below /maps: contours/, elevation/, hillshade/, openfreemap/. The list of what is there: /maps/regions.json.
 * All of it runs on the UI task: step() moves a download on by a few milliseconds' worth at a time.
 */
namespace mapregions
{
struct Country {
    std::string code, name, catalog; // catalog: the url of its list of areas
};
// what Contournado has of an area, to be downloaded apart or together
enum Kind : uint8_t {
    Contours = 1,
    Hillshade = 2, // the layer made ahead, and the elevation that the device shades from where there is none
    AllKinds = Contours | Hillshade
};
struct File {
    std::string name, url, sha256, what;
    uint64_t bytes = 0;
};
struct Area {
    std::string code, name, made;
    double west = 0, south = 0, east = 0, north = 0;
    std::vector<File> files;
    bool shadeAsked = false;   // hillshade() was asked for this area's pieces
    uint8_t kinds = AllKinds;  // what of it is to be downloaded
    uint64_t mapBytes(uint8_t kinds) const; // of the files the device uses
};
struct Installed {
    std::string source; // "contournado" or "openfreemap"
    std::string area, name, version;
    std::vector<std::string> paths;
    std::vector<std::string> sha256;
    uint64_t bytes = 0;
    double west = 0, south = 0, east = 0, north = 0;
    // OpenFreeMap: where the next part begins, of how many tiles. Contournado: how many of its files are here, of how many
    uint32_t nextTile = 0, tiles = 0;
    uint8_t kinds = AllKinds; // Contournado: what of the area was asked for; Update and Continue keep to it
    bool complete(void) const { return nextTile >= tiles; }
};
struct Progress {
    bool running = false;
    std::string what;       // "Vermont: contour lines"
    uint64_t done = 0, total = 0;
    std::string trouble;    // why nothing comes right now, while it is tried again; else empty
    std::string message;    // the last outcome, for a toast; cleared by takeMessage()
    size_t waiting = 0;     // areas that come after it
    std::string next;       // the first of them
    bool held = false;      // they wait for the user: the download before them failed
    bool busy(void) const { return running || (waiting && !held); }
};

void setStorage(IStorage *storage);
// sources; false and error set on failure (no Wi-Fi, no answer)
bool countries(std::vector<Country> &out, std::string &error);
bool areas(const Country &country, std::vector<Area> &out, std::string &error);
// adds Contournado's hillshade pieces of an area to its files, where it has made them; asked once an area.
// false when the list could not be read (not a 404): it is asked again next time
bool hillshade(Area &area);
// the regions on the card, also those that its list has lost
std::vector<Installed> installed(void);
constexpr const char *c_aroundName = "Around "; // begins the name of a map found again, its place in degrees after it
// starts the download of Contournado's files of an area, those of area.kinds. What else of it is on the card stays
bool startContournado(const Area &area, std::string &error);
// more areas, one after another: they wait here (in memory), and startNext() begins the first of them. An area whose
// download failed goes back to the front. False: nothing began; error says why, empty when only
// nothing was new
void enqueue(const Area &area);
bool startNext(std::string &error);
void goOn(void);       // the user says so after a failure
void dropWaiting(void);
// starts the next part of the OpenFreeMap map of an area; partInfo says which, of about how many
bool startOpenFreeMap(const Area &area, std::string &error);
bool nextOpenFreeMapPart(const Installed &region, std::string &error);
// how many tiles a part holds and how many the map of the area has, to show before it starts
uint32_t openFreeMapTiles(double west, double south, double east, double north);
// the area so many miles around a position, for startOpenFreeMap(), and its tiles: a circle, not the box
Area around(double latitude, double longitude, double miles, const std::string &name);
uint32_t aroundTiles(const Area &area);
constexpr uint32_t c_partTiles = 2900;
constexpr uint64_t c_partBytes = 49ull * 1000 * 1000;
// Update: Contournado files that changed are fetched again; OpenFreeMap starts over when its map is newer
// add: what the region does not have yet, a Kind of Contournado's, fetched instead
bool update(const Installed &region, std::string &error, uint8_t add = 0);
bool remove(const Installed &region);
void cancel(void);
// lets go of the connection, for Wi-Fi that is gone or for others that need its memory. Nothing is lost: the next step()
// goes on where it was
void suspend(bool noWifi = false);
// closes the connection that fetchTo() keeps for the next tile
void closeTiles(void);
// moves the download on; call often (it takes a few tens of milliseconds at most). True while one runs.
bool step(void);
// one small download (a tile, a list), on any task: the whole answer in out; false and error on failure.
// gone: the server has no such thing (204, 404), which for a tile means "nothing there"
bool fetch(const std::string &url, std::string &out, size_t most, std::string &error, bool *gone = nullptr);
// the same into a file, without holding the answer in memory; on failure there is no file
bool fetchTo(IStorage &storage, const std::string &path, const std::string &url, size_t most, std::string &error, bool *gone = nullptr);
// OpenFreeMap's tile address of now, with {z} {x} {y}; asked once, then kept
bool openFreeMapTiles(std::string &tileUrl, std::string &error);
std::string expandTile(const std::string &tileUrl, uint8_t z, uint32_t x, uint32_t y);
Progress progress(void);
std::string takeMessage(void);
} // namespace mapregions
