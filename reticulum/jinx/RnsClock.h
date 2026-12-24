#pragma once

/*
 * The time of day for a device that has none of its own, from what announces say, and the time its own
 * announces carry.
 *
 * An announce's emission time is signed only by its sender, so a single announcer must not be able to set
 * the clock. A peer the user keeps (a favorite) may; anyone else only votes. The estimate moves to the
 * lowest time among at least three distinct announcers heard within ten minutes: a sender who wants the clock
 * far ahead then needs every other announcer around to agree, and the worst a few of them can do is hold the
 * estimate back. A hint before the build time or before the last real time stored is ignored, as is one more
 * than ten years after the build.
 *
 * Nothing here names a firmware or Reticulum type, so it can be compiled and tested alone.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace jinxrns
{
namespace clock
{

constexpr size_t ID_LEN = 16;
constexpr size_t VOTE_SLOTS = 8;
constexpr size_t VOTERS_NEEDED = 3;
constexpr uint64_t VOTE_WINDOW_MS = 10ULL * 60 * 1000;
constexpr uint64_t CEILING_MS = 3653ULL * 24 * 3600 * 1000; // ten years
/* What an announce can carry: five bytes of seconds. */
constexpr uint64_t HINT_MAX_SECONDS = (1ULL << 40) - 1;
constexpr uint32_t STORED_MAGIC = 0x3243524a; // "JRC2"

struct Vote {
    uint8_t who[ID_LEN];
    int64_t offset;   // the time of day the vote stands for, less the uptime it was heard at
    uint64_t heardMs; // uptime
    bool used;
};

/* About 300 bytes: allocated once, not static. */
struct Votes {
    Vote slot[VOTE_SLOTS];
};

/* What is kept on flash: the last real time of day (0 for none), the last estimate (0 for none), and the
 * emission time of the last own announce in seconds. */
struct Stored {
    uint64_t syncedMs;
    uint64_t estimateMs;
    uint64_t emittedS;
};

constexpr size_t STORED_BYTES = 8 + 3 * 8;

inline uint64_t ceilingOf(uint64_t buildMs)
{
    return buildMs + CEILING_MS;
}

/* A hint worth looking at: not before the build or the last real time kept, not past the ceiling. */
inline bool plausible(uint64_t ms, uint64_t buildMs, uint64_t syncedMs)
{
    const uint64_t floor = buildMs > syncedMs ? buildMs : syncedMs;
    return ms >= floor && ms <= ceilingOf(buildMs);
}

/*
 * One announce's emission time. `kept`: the announcer is a peer the user keeps. `upMs`: the uptime now.
 * `offset` is the clock's (time of day less uptime); it is moved forward only, and true is returned when it
 * was. Nothing is taken while the clock is synced. `votes` may be null (no memory): then only kept peers count.
 */
inline bool hint(Votes *votes, const uint8_t who[ID_LEN], bool kept, uint64_t hintMs, uint64_t upMs, uint64_t buildMs,
                 uint64_t syncedMs, bool synced, int64_t *offset)
{
    if (synced || !offset || !who || hintMs / 1000 > HINT_MAX_SECONDS || !plausible(hintMs, buildMs, syncedMs))
        return false;
    const int64_t wanted = (int64_t)hintMs - (int64_t)upMs;
    if (kept) {
        if (wanted <= *offset)
            return false;
        *offset = wanted;
        return true;
    }
    if (!votes)
        return false;
    /* Votes heard too long ago are dropped; an announcer's newer vote replaces its older one. */
    Vote *same = nullptr, *empty = nullptr, *highest = nullptr;
    for (Vote &vote : votes->slot) {
        if (vote.used && upMs - vote.heardMs > VOTE_WINDOW_MS)
            vote.used = false;
        if (!vote.used) {
            if (!empty)
                empty = &vote;
            continue;
        }
        if (memcmp(vote.who, who, ID_LEN) == 0)
            same = &vote;
        if (!highest || vote.offset > highest->offset)
            highest = &vote;
    }
    Vote *into = same ? same : empty;
    if (!into) {
        /* Full: the highest goes, so that a flood of far-future announcers cannot push the lower votes out. */
        if (!highest || wanted >= highest->offset)
            return false;
        into = highest;
    }
    memcpy(into->who, who, ID_LEN);
    into->offset = wanted;
    into->heardMs = upMs;
    into->used = true;

    size_t voters = 0;
    int64_t lowest = 0;
    for (const Vote &vote : votes->slot) {
        if (!vote.used)
            continue;
        if (voters == 0 || vote.offset < lowest)
            lowest = vote.offset;
        voters++;
    }
    if (voters < VOTERS_NEEDED || lowest <= *offset)
        return false;
    *offset = lowest;
    return true;
}

/* The firmware's own time of day (GPS, network time, a phone) as an offset to the uptime. The first one
 * replaces an estimate whichever way it differs; after that the clock goes forward only, and not for the
 * second's worth of jitter the firmware's clock has. */
inline void sync(int64_t wanted, bool *synced, int64_t *offset)
{
    if (!*synced || wanted - *offset > 2000) {
        if (wanted > *offset || !*synced)
            *offset = wanted;
        *synced = true;
    }
}

/* The clock's offset after a start, from what was kept: the later of the last real time and an estimate that
 * still passes the floor and ceiling; 0 when there is neither. */
inline int64_t restoredOffset(const Stored &stored, uint64_t buildMs)
{
    uint64_t base = 0;
    if (stored.syncedMs && stored.syncedMs <= ceilingOf(buildMs))
        base = stored.syncedMs;
    if (stored.estimateMs && plausible(stored.estimateMs, buildMs, stored.syncedMs) && stored.estimateMs > base)
        base = stored.estimateMs;
    return (int64_t)base;
}

/* The emission time of an own announce: never at or before the last one. */
inline uint64_t emission(uint64_t nowS, uint64_t *lastS)
{
    const uint64_t s = nowS > *lastS ? nowS : *lastS + 1;
    *lastS = s;
    return s;
}

/* An emission time more than this past the first real time came from a wrong estimate. */
static const uint64_t EMITTED_LEAD_MAX_S = 3600ULL;

/* At the first real time of day: an emission time far ahead of it came from a wrong estimate. Going back
 * costs a path refresh; keeping it would make every own announce a far-future vote for other devices.
 * True when the last emission was brought back. */
inline bool capLead(uint64_t nowS, uint64_t *lastS)
{
    if (nowS > UINT64_MAX - EMITTED_LEAD_MAX_S || *lastS <= nowS + EMITTED_LEAD_MAX_S)
        return false;
    *lastS = nowS;
    return true;
}

/* Reads what was kept. The file of earlier builds held a single clock, which may have been an estimate: it is
 * taken as an estimate and as the last emission. Values past the ceiling are dropped. */
inline bool parse(const uint8_t *data, size_t length, uint64_t buildMs, Stored *out)
{
    *out = Stored{};
    if (length == 8) {
        uint64_t ms;
        memcpy(&ms, data, 8);
        out->estimateMs = ms;
        out->emittedS = ms / 1000;
    } else if (length == STORED_BYTES) {
        uint32_t magic;
        memcpy(&magic, data, 4);
        if (magic != STORED_MAGIC)
            return false;
        memcpy(&out->syncedMs, data + 8, 8);
        memcpy(&out->estimateMs, data + 16, 8);
        memcpy(&out->emittedS, data + 24, 8);
    } else {
        return false;
    }
    const uint64_t ceiling = ceilingOf(buildMs);
    if (out->syncedMs > ceiling)
        out->syncedMs = 0;
    if (out->estimateMs > ceiling)
        out->estimateMs = 0;
    if (out->emittedS > ceiling / 1000 || out->emittedS > HINT_MAX_SECONDS)
        out->emittedS = 0;
    return true;
}

inline void serialize(const Stored &stored, uint8_t out[STORED_BYTES])
{
    const uint32_t head[2] = {STORED_MAGIC, 0};
    memcpy(out, head, 8);
    memcpy(out + 8, &stored.syncedMs, 8);
    memcpy(out + 16, &stored.estimateMs, 8);
    memcpy(out + 24, &stored.emittedS, 8);
}

} // namespace clock
} // namespace jinxrns
