#include "graphics/map/MapCard.h"
#include "util/ILog.h"
#include <algorithm>
#include <chrono>
#include <cstring>

namespace mapcard
{
const char *const c_trash = "/.deleted";
const char *const c_partFiles = "*.part";

namespace
{
constexpr size_t c_mostNames = 512; // names of a folder held at a time; the rest at the next listing
constexpr size_t c_deepest = 12;    // folders in folders; a card made by hand may hold anything

struct {
    std::vector<std::string> folders; // the one being emptied last, the ones it lies in before it
    std::vector<std::string> names;   // the files of it still to delete
    Progress progress;
} run;

bool endsWith(const std::string &s, const char *end)
{
    const size_t n = strlen(end);
    return s.size() >= n && s.compare(s.size() - n, n, end) == 0;
}

bool isNumber(const std::string &s)
{
    return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos;
}

struct Entry {
    std::string name;
    bool isDir;
};

std::vector<Entry> entriesOf(IStorage &storage, const std::string &dir)
{
    std::vector<Entry> out;
    storage.list(dir.c_str(), [&](const char *name, bool isDir) {
        if (name[0] && strcmp(name, ".") != 0 && strcmp(name, "..") != 0 && out.size() < c_mostNames)
            out.push_back({name, isDir});
    });
    std::sort(out.begin(), out.end(), [](const Entry &a, const Entry &b) { return a.name < b.name; });
    return out;
}

uint64_t sizeOf(IStorage &storage, const std::string &path)
{
    auto file = storage.open(path.c_str(), OpenMode::Read);
    return file ? file->size() : 0;
}

std::string counted(size_t n, const char *one, const char *many)
{
    return n == 1 ? one : std::to_string(n) + " " + many;
}

// the files of a folder that no region of the list has: from an upload, or of a region whose entry was lost
void strays(IStorage &storage, const std::string &dir, const char *name, const std::vector<std::string> &known, std::vector<Set> &out)
{
    const bool downloading = std::find(known.begin(), known.end(), c_partFiles) != known.end();
    Set set;
    for (const Entry &e : entriesOf(storage, dir)) {
        const std::string path = dir + "/" + e.name;
        if (e.isDir || std::find(known.begin(), known.end(), path) != known.end() || (downloading && endsWith(e.name, ".part")))
            continue;
        set.paths.push_back(path);
        set.bytes += sizeOf(storage, path);
    }
    if (set.paths.empty())
        return;
    set.name = name;
    set.kind = counted(set.paths.size(), "1 unassigned file", "unassigned files");
    out.push_back(std::move(set));
}

Set folderSet(IStorage &storage, const std::string &path, const std::string &name)
{
    Set set;
    set.name = name;
    set.paths = {path};
    set.style = true;
    size_t vector = 0;
    bool loose = false, packed = false, online = false;
    for (const Entry &e : entriesOf(storage, path)) {
        if (e.isDir) {
            loose = loose || isNumber(e.name);
        } else if (e.name == ".url") {
            online = true;
        } else {
            set.bytes += sizeOf(storage, path + "/" + e.name);
            vector += endsWith(e.name, ".jmv");
            packed = packed || endsWith(e.name, ".pmtiles");
        }
    }
    set.kind = vector ? counted(vector, "vector map", "vector maps") : packed ? "packed tiles" : loose ? "individual tiles" : online ? "online" : "no map data";
    if (loose && packed)
        set.kind += " and individual tiles";
    if (loose)
        set.bytes = 0; // the tiles are not counted, and the rest alone would mislead
    return set;
}
} // namespace

std::vector<Set> sets(IStorage &storage, const std::vector<std::string> &known)
{
    std::vector<Set> out;
    for (const Entry &e : entriesOf(storage, "/maps")) {
        const std::string path = "/maps/" + e.name;
        if (!e.isDir) {
            // the list of the regions, also while it is being written
            if (e.name.compare(0, 12, "regions.json") != 0) {
                Set set;
                set.name = e.name;
                set.kind = "a file";
                set.paths = {path};
                set.bytes = sizeOf(storage, path);
                out.push_back(std::move(set));
            }
        } else if (e.name[0] == '.') {
            continue;
        } else if (e.name == "contours") {
            strays(storage, path, "Contours", known, out);
        } else if (e.name == "elevation") {
            strays(storage, path, "Elevation", known, out);
        } else if (e.name == "hillshade") {
            strays(storage, path, "Hillshade", known, out);
        } else if (e.name == "openfreemap") {
            strays(storage, path, "OpenFreeMap", known, out);
            if (storage.exists((path + "/cache").c_str())) {
                Set set;
                set.name = "OpenFreeMap";
                set.kind = "cached online tiles";
                set.paths = {path + "/cache"};
                out.push_back(std::move(set));
            }
        } else {
            out.push_back(folderSet(storage, path, e.name));
        }
    }
    if (storage.exists("/map")) {
        Set set = folderSet(storage, "/map", "/map");
        set.style = false;
        out.push_back(std::move(set));
    }
    return out;
}

bool discard(IStorage &storage, const std::string &path, bool anywhere)
{
    // maps only, whatever a list on the card says; by hand anything but the whole card and what is being deleted
    const bool byHand = anywhere && path.size() > 1 && path[0] == '/' && path.back() != '/' && path.compare(0, strlen(c_trash), c_trash) != 0;
    const bool below = path.size() > 6 && path.compare(0, 6, "/maps/") == 0;
    if ((!below && !byHand && path != "/maps" && path != "/map") || path.find("..") != std::string::npos)
        return false;
    if (!storage.exists(path.c_str()) || !storage.mkdir(c_trash))
        return false;
    std::string to;
    for (uint32_t n = 1; to.empty() || storage.exists(to.c_str()); n++) {
        if (n > 999)
            return false;
        to = std::string(c_trash) + "/" + std::to_string(n);
    }
    if (!storage.rename(path.c_str(), to.c_str()))
        return false;
    if (path == "/maps")
        storage.mkdir("/maps");
    ILOG_INFO("card: %s is being deleted", path.c_str());
    if (!run.progress.running)
        resume(storage);
    return true;
}

bool resume(IStorage &storage)
{
    run.folders.clear();
    run.names.clear();
    run.progress = Progress();
    if (!storage.exists(c_trash))
        return false;
    run.folders.push_back(c_trash);
    run.progress.running = true;
    return true;
}

bool step(IStorage &storage, uint32_t budgetMs)
{
    if (!run.progress.running)
        return false;
    const auto started = std::chrono::steady_clock::now();
    auto stop = [&](bool failed) {
        ILOG_INFO("card: %u files deleted%s", (unsigned)run.progress.files, failed ? ", then the card refused" : "");
        run.folders.clear();
        run.names.clear();
        run.progress.running = false;
        run.progress.failed = failed;
        return false;
    };
    do {
        const std::string folder = run.folders.back(); // a copy: the list grows below
        if (!run.names.empty()) {
            if (!storage.remove((folder + "/" + run.names.back()).c_str()))
                return stop(true);
            run.names.pop_back();
            run.progress.files++;
            continue;
        }
        std::string inner;
        const bool listed = storage.list(folder.c_str(), [&](const char *name, bool isDir) {
            if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
                return;
            if (isDir)
                inner = name;
            else if (run.names.size() < c_mostNames)
                run.names.push_back(name);
        });
        if (!listed)
            return stop(true); // the card is gone, most likely: resume() goes on once it is back
        if (!run.names.empty())
            continue;
        if (!inner.empty()) {
            // an empty folder goes like a file; on a computer (the simulator) so does a link to a folder, whose
            // files are not the card's to delete
            if (storage.remove((folder + "/" + inner).c_str()))
                continue;
            if (run.folders.size() >= c_deepest)
                return stop(true);
            run.folders.push_back(folder + "/" + inner);
            continue;
        }
        if (!storage.remove(folder.c_str()))
            return stop(true);
        run.folders.pop_back();
        if (run.folders.empty())
            return stop(false);
    } while (std::chrono::steady_clock::now() - started < std::chrono::milliseconds(budgetMs));
    return true;
}

Progress progress(void)
{
    return run.progress;
}
} // namespace mapcard
