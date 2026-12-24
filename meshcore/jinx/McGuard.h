#pragma once
/*
 * Small guards of JinxMesh for MeshCore that need neither MeshCore's types nor the firmware's: what was
 * accepted from whom (MeshCore has no protection against a message that is recorded and sent again), and a
 * limit on how fast something new may come in. Used by JinxMc.cpp and McCore.cpp.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace jinxmc
{

/* So many a time, and one more each `everyMs`: what a flood of new things may cost. */
struct TokenBucket {
    uint32_t burst;
    uint32_t everyMs;
    uint32_t tokens;
    uint32_t refillMs;

    /* nowMs: millis(), which only goes forward (and wraps). */
    TokenBucket(uint32_t burst_, uint32_t everyMs_) : burst(burst_), everyMs(everyMs_), tokens(burst_), refillMs(0) {}

    bool take(uint32_t nowMs)
    {
        const uint32_t earned = everyMs ? (nowMs - refillMs) / everyMs : burst;
        if (earned >= burst) {
            tokens = burst;
            refillMs = nowMs;
        } else if (earned) {
            tokens = tokens + earned >= burst ? burst : tokens + earned;
            refillMs += earned * everyMs;
        }
        if (!tokens)
            return false;
        tokens--;
        return true;
    }
};

/*
 * The direct messages and datagrams accepted last, as 8-byte hashes over the sender's key, its time and what
 * it sent (the caller makes them), and per sender the latest time of its own clock that was accepted. Kept as
 * one block that is also the file, made with malloc (in PSRAM on the M9).
 *
 * A repeat of one in the ring is not shown again. One that is not in it but dated more than a week before the
 * latest from the same sender is shown as dated: a recording sent again after the ring turned over is still
 * accepted (a sender without a clock restarts with an older time, and its messages are genuine), but it is
 * visible as old. A recording that is less than a week older than the latest and older than the ring passes
 * unmarked.
 */
class ReplayGuard
{
  public:
    static constexpr size_t RING = 1024;
    static constexpr size_t SENDERS = 256;
    static constexpr size_t HASH_LEN = 8;
    static constexpr size_t KEY_PREFIX = 8;
    static constexpr uint32_t DATED_SECONDS = 7 * 24 * 3600;
    /* A sender's clock that is ahead of this device's by more than this does not move its latest time: a clock
     * that was wrong and then set right would make everything after look old. */
    static constexpr uint32_t AHEAD_SECONDS = 24 * 3600;
    static constexpr uint32_t MAGIC = 0x31524d4a; // "JMR1"

    struct Sender {
        uint8_t key[KEY_PREFIX];
        uint32_t latest; // by the sender's clock; 0: free
        uint32_t used;   // by this device's clock, when it was last accepted from
    };
    struct State {
        uint32_t magic;
        uint32_t size;
        uint32_t next;
        uint32_t reserved;
        uint8_t ring[RING][HASH_LEN]; // all zero: free
        Sender senders[SENDERS];
    };

    bool ready() const { return state != nullptr; }
    bool dirty() const { return changed; }
    void clean() { changed = false; }
    const uint8_t *image() const { return (const uint8_t *)state; }
    static constexpr size_t imageSize() { return sizeof(State); }

    /* Made on the first start; false when there is no memory for it (then only the short lists guard). */
    bool begin()
    {
        if (!state) {
            state = (State *)malloc(sizeof(State));
            if (!state)
                return false;
        }
        reset();
        return true;
    }

    void reset()
    {
        if (!state)
            return;
        memset(state, 0, sizeof(State));
        state->magic = MAGIC;
        state->size = (uint32_t)sizeof(State);
        changed = false;
    }

    /* What was read from the file: taken only when it is whole and of this kind, else the guard starts empty. */
    bool load(const uint8_t *bytes, size_t length)
    {
        if (!state)
            return false;
        State *in = (State *)bytes;
        if (!bytes || length != sizeof(State) || in->magic != MAGIC || in->size != sizeof(State) || in->next >= RING) {
            reset();
            return false;
        }
        if (bytes != (const uint8_t *)state)
            memcpy(state, bytes, sizeof(State));
        changed = false;
        return true;
    }
    /* Read straight into the block, then load(image(), got). */
    uint8_t *buffer() { return (uint8_t *)state; }

    /* Zero is a free slot: a hash that comes out as zero is made one. */
    static void fixHash(uint8_t hash[HASH_LEN])
    {
        for (size_t i = 0; i < HASH_LEN; i++) {
            if (hash[i])
                return;
        }
        hash[0] = 1;
    }

    bool seen(const uint8_t hash[HASH_LEN]) const
    {
        if (!state)
            return false;
        for (size_t i = 0; i < RING; i++) {
            if (memcmp(state->ring[i], hash, HASH_LEN) == 0)
                return true;
        }
        return false;
    }

    /* The latest time accepted from this sender; 0: none. */
    uint32_t latest(const uint8_t *key) const
    {
        const Sender *one = find(key);
        return one ? one->latest : 0;
    }

    /* True when a message from this sender at that time is to be shown as dated. */
    bool dated(const uint8_t *key, uint32_t senderTime) const
    {
        const uint32_t last = latest(key);
        return last > DATED_SECONDS && senderTime < last - DATED_SECONDS;
    }

    /* Remembers what was accepted. now: this device's clock. */
    void accept(const uint8_t *key, uint32_t senderTime, const uint8_t hash[HASH_LEN], uint32_t now)
    {
        if (!state)
            return;
        memcpy(state->ring[state->next], hash, HASH_LEN);
        state->next = (state->next + 1) % RING;
        changed = true;
        if (!senderTime || (now && senderTime > now && senderTime - now > AHEAD_SECONDS))
            return;
        Sender *one = find(key);
        if (!one) {
            /* A free slot, or the one accepted from longest ago. */
            one = &state->senders[0];
            for (size_t i = 0; i < SENDERS; i++) {
                Sender &slot = state->senders[i];
                if (!slot.latest) {
                    one = &slot;
                    break;
                }
                if (slot.used < one->used)
                    one = &slot;
            }
            memset(one, 0, sizeof(*one));
            memcpy(one->key, key, KEY_PREFIX);
        }
        if (senderTime > one->latest)
            one->latest = senderTime;
        one->used = now;
    }

    /* "[dated 2026-12-01 14:05 UTC] ": what goes in front of a message shown as dated. */
    static void datedPrefix(uint32_t senderTime, char *out, size_t capacity)
    {
        /* Days since 1970 to a date (the civil calendar, as H. Hinnant gives it). */
        const uint32_t days = senderTime / 86400, seconds = senderTime % 86400;
        const int64_t z = (int64_t)days + 719468;
        const int64_t era = z / 146097;
        const uint32_t doe = (uint32_t)(z - era * 146097);
        const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        int64_t year = (int64_t)yoe + era * 400;
        const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        const uint32_t mp = (5 * doy + 2) / 153;
        const uint32_t day = doy - (153 * mp + 2) / 5 + 1;
        const uint32_t month = mp < 10 ? mp + 3 : mp - 9;
        if (month <= 2)
            year++;
        snprintf(out, capacity, "[dated %04d-%02u-%02u %02u:%02u UTC] ", (int)year, (unsigned)month, (unsigned)day,
                 (unsigned)(seconds / 3600), (unsigned)(seconds / 60 % 60));
    }

  private:
    State *state = nullptr;
    bool changed = false;

    Sender *find(const uint8_t *key) const
    {
        if (!state)
            return nullptr;
        for (size_t i = 0; i < SENDERS; i++) {
            Sender &slot = state->senders[i];
            if (slot.latest && memcmp(slot.key, key, KEY_PREFIX) == 0)
                return &slot;
        }
        return nullptr;
    }
};

} // namespace jinxmc
