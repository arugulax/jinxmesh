#include "RnsStamper.h"

#include <atomic>
#include <mutex>
#include <string.h>

#if defined(ESP32)
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#else
#include <chrono>
#include <thread>
#endif

namespace jinxrns
{
namespace stamper
{

namespace
{

using stamps::NET_STAMP_LEN;

constexpr size_t kPathSlots = 4;
constexpr size_t kKeySlots = 2;
/* How much is tried between two looks at what else is waiting: some tens of milliseconds on the device. */
constexpr uint32_t kHashSlice = 2048;
constexpr uint32_t kKeySliceBatches = 4;

enum class Slot : uint8_t { free, queued, working, done };

struct PathJob {
    Slot state = Slot::free;
    bool reported = false;
    uint8_t destination[HASH_LEN];
    uint8_t tag[HASH_LEN];
    uint8_t seed[NET_STAMP_LEN];
    uint8_t stamp[NET_STAMP_LEN];
};

struct MessageJob {
    Slot state = Slot::free;
    uint32_t id = 0;
    uint32_t serial = 0; // changes with every new search in this slot
    Stamp prepared;
    uint8_t target[stamps::DIGEST_LEN];
    uint8_t candidate[STAMP_SIZE];
};

struct KeyJob {
    Slot state = Slot::free;
    uint8_t destination[HASH_LEN];
    uint8_t material[HASH_LEN + 32];
    uint8_t seed[32];
    uint16_t cost = 0;
    uint8_t privateKey[32];
    uint8_t publicKey[32];
};

/* Everything both sides touch, under one lock that is only ever held for a copy. */
std::mutex lock;
PathJob pathJobs[kPathSlots];
KeyJob keyJobs[kKeySlots];
MessageJob messageJobs[MESSAGE_STAMP_KINDS];
struct {
    bool active = false;
    uint32_t generation = 0; // a new announceBegin: the worker starts over
    uint8_t material[ANNOUNCE_MATERIAL_MAX];
    size_t length = 0;
    uint16_t minCost = 0, wantedCost = 0;
    uint8_t seed[NET_STAMP_LEN];
    AnnounceState state = {};
} announceJob;
uint64_t totalHashes = 0, totalKeys = 0;

std::atomic<bool> quit{false};
std::atomic<bool> alive{false};

#if defined(ESP32)
TaskHandle_t task = nullptr;
void rest(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1);
}
#else
std::thread thread;
void rest(uint32_t ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}
#endif

/* The worker shares the idle priority with the idle task, which must run now and then (it feeds the
 * watchdog and frees memory): step aside for a tick after every so many slices. */
void breathe()
{
#if defined(ESP32)
    static uint32_t slices = 0;
    if (++slices % 8U == 0)
        vTaskDelay(1);
#endif
}

bool keyWaiting()
{
    std::lock_guard<std::mutex> guard(lock);
    for (const KeyJob &job : keyJobs) {
        if (job.state == Slot::queued)
            return true;
    }
    return false;
}

bool shorterWorkWaiting()
{
    std::lock_guard<std::mutex> guard(lock);
    for (const KeyJob &job : keyJobs) {
        if (job.state == Slot::queued)
            return true;
    }
    for (const PathJob &job : pathJobs) {
        if (job.state == Slot::queued)
            return true;
    }
    return false;
}

bool messageWaiting()
{
    std::lock_guard<std::mutex> guard(lock);
    for (const MessageJob &job : messageJobs) {
        if (job.state == Slot::queued)
            return true;
    }
    return false;
}

void workKey(size_t index, stamps::KeySearch &search)
{
    KeyJob job;
    {
        std::lock_guard<std::mutex> guard(lock);
        keyJobs[index].state = Slot::working;
        job = keyJobs[index];
    }
    bool found = false;
    bool usable = search.start(job.material, sizeof(job.material), job.seed);
    uint64_t counted = 0;
    while (usable && !found && !quit) {
        found = search.step(job.cost, kKeySliceBatches);
        if (!found && search.exhausted()) {
            /* The scalar ran out of room, which a random seed does not do in practice: go on from a seed
             * derived from this one. */
            SHA256 next;
            next.update(job.seed, sizeof(job.seed));
            next.finalize(job.seed, sizeof(job.seed));
            counted += search.attempts();
            usable = search.start(job.material, sizeof(job.material), job.seed);
        }
        {
            std::lock_guard<std::mutex> guard(lock);
            /* Dropped, or dropped and asked for anew, while it was being worked on. */
            if (keyJobs[index].state != Slot::working ||
                memcmp(keyJobs[index].material, job.material, sizeof(job.material)) != 0)
                return;
        }
        breathe();
    }
    std::lock_guard<std::mutex> guard(lock);
    totalKeys += counted + search.attempts();
    KeyJob &slot = keyJobs[index];
    if (slot.state != Slot::working || memcmp(slot.material, job.material, sizeof(job.material)) != 0)
        return;
    if (!found) {
        slot.state = Slot::free;
        return;
    }
    memcpy(slot.privateKey, search.privateKey(), 32);
    memcpy(slot.publicKey, search.publicKey(), 32);
    slot.state = Slot::done;
}

void workPath(size_t index)
{
    PathJob job;
    {
        std::lock_guard<std::mutex> guard(lock);
        pathJobs[index].state = Slot::working;
        job = pathJobs[index];
    }
    uint8_t material[2 * HASH_LEN];
    memcpy(material, job.destination, HASH_LEN);
    memcpy(material + HASH_LEN, job.tag, HASH_LEN);
    stamps::StampSearch search;
    search.start(material, sizeof(material), job.seed);
    bool found = false;
    while (!found && !quit) {
        found = search.step(stamps::COST_PATH_REQUEST, kHashSlice, job.stamp);
        if (!found && keyWaiting()) {
            /* A link key goes first; this is picked up again afterwards, from the start, which costs
             * nothing: every try is as likely to hit as any other. */
            std::lock_guard<std::mutex> guard(lock);
            totalHashes += search.attempts();
            pathJobs[index].state = Slot::queued;
            return;
        }
        breathe();
    }
    std::lock_guard<std::mutex> guard(lock);
    totalHashes += search.attempts();
    if (!found) {
        pathJobs[index].state = Slot::free;
        return;
    }
    memcpy(pathJobs[index].stamp, job.stamp, NET_STAMP_LEN);
    pathJobs[index].reported = false;
    pathJobs[index].state = Slot::done;
}

/* The stamp of a message, which someone is waiting to send: before the announce stamp, after the short jobs. */
void workMessage(size_t index)
{
    Stamp prepared;
    uint8_t target[stamps::DIGEST_LEN], candidate[STAMP_SIZE], digest[stamps::DIGEST_LEN];
    uint32_t serial = 0;
    {
        std::lock_guard<std::mutex> guard(lock);
        messageJobs[index].state = Slot::working;
        prepared = messageJobs[index].prepared;
        memcpy(target, messageJobs[index].target, sizeof(target));
        memcpy(candidate, messageJobs[index].candidate, sizeof(candidate));
        serial = messageJobs[index].serial;
    }
    uint64_t tried = 0;
    bool found = false;
    while (!found && !quit) {
        for (uint32_t i = 0; i < kHashSlice && !found; i++) {
            prepared.digest(candidate, digest);
            tried++;
            found = stamps::meets(digest, target);
            if (!found) {
                for (size_t k = STAMP_SIZE; k-- > 0;) {
                    if (++candidate[k] != 0)
                        break;
                }
            }
        }
        if (found)
            break;
        {
            std::lock_guard<std::mutex> guard(lock);
            if (messageJobs[index].state != Slot::working || messageJobs[index].serial != serial) {
                totalHashes += tried;
                return; // dropped or replaced
            }
            /* Where it got to, so that a search interrupted for a shorter job goes on from there. */
            memcpy(messageJobs[index].candidate, candidate, sizeof(candidate));
        }
        if (shorterWorkWaiting()) {
            std::lock_guard<std::mutex> guard(lock);
            totalHashes += tried;
            if (messageJobs[index].state == Slot::working && messageJobs[index].serial == serial)
                messageJobs[index].state = Slot::queued;
            return;
        }
        breathe();
    }
    std::lock_guard<std::mutex> guard(lock);
    totalHashes += tried;
    if (!found || messageJobs[index].state != Slot::working || messageJobs[index].serial != serial)
        return;
    memcpy(messageJobs[index].candidate, candidate, sizeof(candidate));
    messageJobs[index].state = Slot::done;
}

/* One slice of the announce stamp. False: nothing to do there. */
bool workAnnounce(stamps::StampSearch &search, uint32_t &generation)
{
    uint16_t cost = 0;
    {
        std::lock_guard<std::mutex> guard(lock);
        if (!announceJob.active || !announceJob.state.working)
            return false;
        if (generation != announceJob.generation) {
            generation = announceJob.generation;
            search.start(announceJob.material, announceJob.length, announceJob.seed);
        }
        cost = announceJob.state.have ? announceJob.wantedCost : announceJob.minCost;
    }
    uint8_t found[NET_STAMP_LEN];
    const uint64_t before = search.attempts();
    const bool hit = search.step(cost, kHashSlice, found);
    const uint16_t worth = hit ? search.worth(found) : 0;
    std::lock_guard<std::mutex> guard(lock);
    totalHashes += search.attempts() - before;
    if (generation != announceJob.generation)
        return true; // other material by now: what was found is of no use
    announceJob.state.attempts = search.attempts();
    if (hit && (!announceJob.state.have || worth > announceJob.state.value)) {
        memcpy(announceJob.state.stamp, found, NET_STAMP_LEN);
        announceJob.state.value = worth;
        announceJob.state.have = true;
        announceJob.state.serial++;
        if (worth >= announceJob.wantedCost)
            announceJob.state.working = false;
    }
    return true;
}

void run()
{
    stamps::KeySearch keySearch;
    stamps::StampSearch announceSearch;
    uint32_t announceGeneration = 0;
    while (!quit) {
        int key = -1, path = -1, message = -1;
        {
            std::lock_guard<std::mutex> guard(lock);
            for (size_t i = 0; i < MESSAGE_STAMP_KINDS && message < 0; i++) {
                if (messageJobs[i].state == Slot::queued)
                    message = (int)i;
            }
            for (size_t i = 0; i < kKeySlots && key < 0; i++) {
                if (keyJobs[i].state == Slot::queued)
                    key = (int)i;
            }
            for (size_t i = 0; i < kPathSlots && path < 0; i++) {
                if (pathJobs[i].state == Slot::queued)
                    path = (int)i;
            }
        }
        if (key >= 0) {
            workKey((size_t)key, keySearch);
        } else if (path >= 0) {
            workPath((size_t)path);
        } else if (message >= 0) {
            workMessage((size_t)message);
        } else {
            /* The long job, for as long as nothing shorter comes in. */
            bool worked = false;
            while (!quit && workAnnounce(announceSearch, announceGeneration)) {
                worked = true;
                breathe();
                if (shorterWorkWaiting() || messageWaiting())
                    break;
            }
            if (!worked)
                rest(20);
        }
    }
}

#if defined(ESP32)
void taskEntry(void *)
{
    run();
    alive = false;
    vTaskDelete(nullptr);
}
#endif

} // namespace

void start()
{
    if (alive)
        return;
    quit = false;
    alive = true;
#if defined(ESP32)
    /* Idle priority: it only gets what nothing else wants. Not pinned, so it runs on whichever core is free. */
    if (xTaskCreate(taskEntry, "rns-stamp", 8192, nullptr, tskIDLE_PRIORITY, &task) != pdPASS)
        alive = false;
#else
    thread = std::thread([] {
        run();
        alive = false;
    });
#endif
}

void stop()
{
    quit = true;
#if defined(ESP32)
    for (int waited = 0; alive && waited < 100; waited++)
        vTaskDelay(pdMS_TO_TICKS(10) ? pdMS_TO_TICKS(10) : 1);
#else
    if (thread.joinable())
        thread.join();
#endif
}

void announceBegin(const uint8_t *material, size_t length, uint16_t minCost, uint16_t wantedCost, const uint8_t *known,
                   const uint8_t seed[NET_STAMP_LEN])
{
    if (material == nullptr || length == 0 || length > ANNOUNCE_MATERIAL_MAX)
        return;
    if (wantedCost < minCost)
        wantedCost = minCost;
    AnnounceState fresh = {};
    fresh.working = true;
    if (known != nullptr) {
        stamps::StampSearch check;
        check.start(material, length, seed);
        const uint16_t worth = check.worth(known);
        uint8_t digest[stamps::DIGEST_LEN], wanted[stamps::DIGEST_LEN];
        stamps::Hasher hasher;
        hasher.start(material, length);
        hasher.digest(known, NET_STAMP_LEN, digest);
        stamps::target(minCost, wanted);
        if (stamps::meets(digest, wanted)) {
            fresh.have = true;
            memcpy(fresh.stamp, known, NET_STAMP_LEN);
            fresh.value = worth;
            stamps::target(wantedCost, wanted);
            fresh.working = !stamps::meets(digest, wanted);
        }
    }
    std::lock_guard<std::mutex> guard(lock);
    fresh.serial = announceJob.state.serial + 1U;
    memcpy(announceJob.material, material, length);
    announceJob.length = length;
    announceJob.minCost = minCost;
    announceJob.wantedCost = wantedCost;
    memcpy(announceJob.seed, seed, NET_STAMP_LEN);
    announceJob.state = fresh;
    announceJob.generation++;
    announceJob.active = true;
}

void announceState(AnnounceState &out)
{
    std::lock_guard<std::mutex> guard(lock);
    out = announceJob.state;
}

Answer pathStamp(const uint8_t destination[HASH_LEN], const uint8_t tag[HASH_LEN], const uint8_t seed[NET_STAMP_LEN],
                 uint8_t out[NET_STAMP_LEN])
{
    std::lock_guard<std::mutex> guard(lock);
    PathJob *spare = nullptr;
    for (PathJob &job : pathJobs) {
        if (job.state == Slot::free) {
            if (spare == nullptr)
                spare = &job;
            continue;
        }
        if (memcmp(job.destination, destination, HASH_LEN) != 0 || memcmp(job.tag, tag, HASH_LEN) != 0)
            continue;
        if (job.state != Slot::done)
            return WORKING;
        memcpy(out, job.stamp, NET_STAMP_LEN);
        job.state = Slot::free;
        return READY;
    }
    if (spare == nullptr)
        return BUSY;
    memcpy(spare->destination, destination, HASH_LEN);
    memcpy(spare->tag, tag, HASH_LEN);
    memcpy(spare->seed, seed, NET_STAMP_LEN);
    spare->reported = false;
    spare->state = Slot::queued;
    return WORKING;
}

bool pathStampFinished(uint8_t destination[HASH_LEN], uint8_t tag[HASH_LEN])
{
    std::lock_guard<std::mutex> guard(lock);
    for (PathJob &job : pathJobs) {
        if (job.state == Slot::done && !job.reported) {
            job.reported = true;
            memcpy(destination, job.destination, HASH_LEN);
            memcpy(tag, job.tag, HASH_LEN);
            return true;
        }
    }
    return false;
}

Answer linkKey(const uint8_t destination[HASH_LEN], const uint8_t signingPublic[32], uint16_t cost, const uint8_t seed[32],
               uint8_t privateKey[32], uint8_t publicKey[32])
{
    std::lock_guard<std::mutex> guard(lock);
    KeyJob *spare = nullptr;
    for (KeyJob &job : keyJobs) {
        if (job.state == Slot::free) {
            if (spare == nullptr)
                spare = &job;
            continue;
        }
        if (memcmp(job.destination, destination, HASH_LEN) != 0)
            continue;
        if (memcmp(job.material + HASH_LEN, signingPublic, 32) != 0 || job.cost != cost) {
            /* For another signing key or cost: that search is of no use now. */
            job.state = Slot::free;
            spare = &job;
            break;
        }
        if (job.state != Slot::done)
            return WORKING;
        memcpy(privateKey, job.privateKey, 32);
        memcpy(publicKey, job.publicKey, 32);
        job.state = Slot::free;
        return READY;
    }
    if (spare == nullptr)
        return BUSY;
    memcpy(spare->destination, destination, HASH_LEN);
    memcpy(spare->material, destination, HASH_LEN);
    memcpy(spare->material + HASH_LEN, signingPublic, 32);
    memcpy(spare->seed, seed, 32);
    spare->cost = cost;
    spare->state = Slot::queued;
    return WORKING;
}

void linkKeyDrop(const uint8_t destination[HASH_LEN])
{
    std::lock_guard<std::mutex> guard(lock);
    for (KeyJob &job : keyJobs) {
        if (job.state != Slot::free && memcmp(job.destination, destination, HASH_LEN) == 0)
            job.state = Slot::free;
    }
}

Answer messageStamp(unsigned kind, uint32_t id, const Stamp &prepared, const uint8_t target[stamps::DIGEST_LEN],
                    const uint8_t seed[STAMP_SIZE], uint8_t out[STAMP_SIZE])
{
    if (kind >= MESSAGE_STAMP_KINDS)
        return BUSY;
    std::lock_guard<std::mutex> guard(lock);
    MessageJob &job = messageJobs[kind];
    if (job.state != Slot::free && job.id == id) {
        if (job.state != Slot::done)
            return WORKING;
        memcpy(out, job.candidate, STAMP_SIZE);
        job.state = Slot::free;
        return READY;
    }
    job.id = id;
    job.serial++;
    job.prepared = prepared;
    memcpy(job.target, target, sizeof(job.target));
    memcpy(job.candidate, seed, STAMP_SIZE);
    job.state = Slot::queued;
    return WORKING;
}

void messageStampDrop(unsigned kind)
{
    if (kind >= MESSAGE_STAMP_KINDS)
        return;
    std::lock_guard<std::mutex> guard(lock);
    messageJobs[kind].state = Slot::free;
    messageJobs[kind].serial++;
}

void totals(uint64_t &hashes, uint64_t &keys)
{
    std::lock_guard<std::mutex> guard(lock);
    hashes = totalHashes;
    keys = totalKeys;
}

} // namespace stamper
} // namespace jinxrns
