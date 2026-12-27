#pragma once
#include "storage/IStorage.h"
#include <cstdint>
#include <string>
#include <vector>

/**
 * What the card holds below /maps beside the regions of MapRegions.h, and the deletion of it.
 *
 * A set of loose tiles is thousands of files, minutes of work for the card. So a deleted map is moved out of /maps
 * in one step, into c_trash, where nothing looks for maps, and step() deletes the files there a few at a time.
 * What a restart or a pulled card leaves there is taken up again by resume(). The file browser deletes folders the
 * same way.
 */
namespace mapcard
{
extern const char *const c_trash;
extern const char *const c_partFiles; // among the known files: a download runs, its file is none that was left over

struct Set {
    std::string name, kind;         // "m9", "loose tiles"
    std::vector<std::string> paths; // what deleting it takes away
    uint64_t bytes = 0;             // 0: not known (loose tiles are not counted)
    bool style = false;             // a folder the map can show, by its name
};

// everything below /maps (and a /map folder of old) that is not among the files known
std::vector<Set> sets(IStorage &storage, const std::vector<std::string> &known);
// takes a file or folder below /maps, or /maps itself, away at once; step() deletes it. False: it is still there.
// anywhere: any other one of the card too, as picked by hand in the file browser
bool discard(IStorage &storage, const std::string &path, bool anywhere = false);
// whether there is something left to delete from before; starts on it
bool resume(IStorage &storage);
// deletes for about that long; call often. True while there is more
bool step(IStorage &storage, uint32_t budgetMs);

struct Progress {
    bool running = false;
    bool failed = false; // the last run met something the card would not delete
    uint32_t files = 0;  // deleted in this run
};
Progress progress(void);
} // namespace mapcard
