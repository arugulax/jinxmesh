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
 * The caller is the UI task: step() moves a download on by a few milliseconds' worth at a time. Whatever waits for a
 * server (a list, a connection, a tile) is done by a task of its own meanwhile.
 * Contournado's lists are kept on the card, below /geo/contournado: they show at once, also old ones, and are brought up
 * to date behind them.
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
    bool shadeAsked = false;   // the area's hillshade pieces are among its files, where it has any
    bool current = false;      // out of a list that was fetched lately: its checksums can be downloaded by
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
    std::string preparing;  // the region that something is being looked up for before its download or update; else empty
    bool busy(void) const { return running || !preparing.empty() || (waiting && !held); }
};

void setStorage(IStorage *storage);
// sources; false and error set on failure (no Wi-Fi, no answer)
// The lists of Contournado as the card has them; false: it has none yet (then ask for it). hillshade() adds the pieces of
// an area to its files, where there are any.
constexpr const char *c_countries = "countries";
std::string hillshadeList(const std::string &area); // the name of an area's list; that of a country's areas is its code
bool countries(std::vector<Country> &out);
bool areas(const std::string &country, std::vector<Area> &out);
bool hillshade(Area &area);
// Fetches a list in the background, unless the one on the card is younger than that (ms). It runs beside the caller; its
// outcome comes out of takeNews(). False: nothing was asked for.
constexpr uint32_t c_day = 24u * 3600 * 1000;
bool refresh(const std::string &list, uint32_t age = c_day);
bool fetching(const std::string &list);
struct News {
    std::string list, error; // error empty: it is on the card now
    bool changed = false;    // and not what it was
};
bool takeNews(News &out);
// before Wi-Fi goes off: lets go of all connections and makes none until wake(). False: one is still being made, to be
// asked again in a moment (closed after the driver is gone, they crash)
bool quiet(void);
void wake(void);
bool netBusy(void);
// the regions on the card, also those that its list has lost
std::vector<Installed> installed(void);
constexpr const char *c_aroundName = "Around "; // begins the name of a map found again, its place in degrees after it
// starts the download of Contournado's files of an area, those of area.kinds. What else of it is on the card stays
bool startContournado(const Area &area, std::string &error);
// more areas, one after another: they wait here (in memory), and startNext() begins the first of them, once the lists it
// needs are there and current. An area whose download failed goes back to the front. False: nothing began (yet); error
// says why, empty when only nothing was new or something is still looked up
void enqueue(const Area &area);
bool startNext(std::string &error);
void goOn(void);       // the user says so after a failure
void dropWaiting(void);
// starts the next part of the OpenFreeMap map of an area, by step() as soon as OpenFreeMap has said where its tiles are
bool startOpenFreeMap(const Area &area, std::string &error);
bool nextOpenFreeMapPart(const Installed &region, std::string &error);
// how many tiles a part holds and how many the map of the area has, to show before it starts
uint32_t openFreeMapTiles(double west, double south, double east, double north);
// the area so many miles around a position, for startOpenFreeMap(), and its tiles: a circle, not the box
Area around(double latitude, double longitude, double miles, const std::string &name);
uint32_t aroundTiles(const Area &area);
constexpr uint32_t c_partTiles = 2900;
constexpr uint64_t c_partBytes = 49ull * 1000 * 1000;
// Update: Contournado files that changed are fetched again; OpenFreeMap starts over when its map is newer. True: it is being
// looked up; what comes of it is a download, or a message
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
bool step(uint32_t budgetMs = 30);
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
