#pragma once

/*
 * The background worker for Reticulum's network stamps (RnsStamps.h). An announce stamp at the default cost
 * is some ten million hashes and more, minutes on the device, so none of this may run in the firmware's
 * loop. One low-priority worker does the three kinds of work, shortest first:
 *
 *  - link request keys (about 5,800 keys tried at the default cost),
 *  - path request stamps (about 57,000 hashes at the default cost),
 *  - the announce stamp (about 12 million hashes for the cost asked, 34 million for the value the reference
 *    aims for), which is interrupted for the other two and resumed.
 *
 * Every call here returns at once; the caller asks again on a later pass of its loop. On the device the
 * worker is a FreeRTOS task at idle priority; in the simulator it is a thread.
 */

#include "LxmfStamp.h"
#include "RnsStamps.h"

namespace jinxrns
{
namespace stamper
{

constexpr size_t HASH_LEN = 16;
constexpr size_t ANNOUNCE_MATERIAL_MAX = 128;

enum Answer { READY, WORKING, BUSY };
constexpr unsigned MESSAGE_STAMP_KINDS = 2;

void start();
void stop();

/*
 * The announce stamp. minCost is what makes a stamp usable, wantedCost what the search goes on to afterwards.
 * known: a stamp kept from an earlier run (its worth is worked out again), or null. seed: random bytes.
 * Calling it again with other material starts over.
 */
void announceBegin(const uint8_t *material, size_t length, uint16_t minCost, uint16_t wantedCost,
                   const uint8_t *known, const uint8_t seed[stamps::NET_STAMP_LEN]);

struct AnnounceState {
    bool have;                            // a stamp worth at least minCost
    uint8_t stamp[stamps::NET_STAMP_LEN]; // the best so far
    uint16_t value;                       // what it is worth
    bool working;                         // still searching (for the first, or for a better one)
    uint64_t attempts;                    // hashes tried since announceBegin
    uint32_t serial;                      // changes whenever `stamp` does
};
void announceState(AnnounceState &out);

/*
 * The stamp of a path request for a destination with a tag. WORKING: asked for, or being worked on; BUSY: too
 * many are waiting, this one is not taken. READY hands the stamp over and forgets it.
 */
Answer pathStamp(const uint8_t destination[HASH_LEN], const uint8_t tag[HASH_LEN],
                 const uint8_t seed[stamps::NET_STAMP_LEN], uint8_t out[stamps::NET_STAMP_LEN]);
/// A stamp that is ready and has not been reported here before: the request it is for can go out now.
bool pathStampFinished(uint8_t destination[HASH_LEN], uint8_t tag[HASH_LEN]);

/*
 * The key of a link request to a destination: an X25519 private key whose public key is worth `cost` over
 * destination hash + signing public key. One search per destination at a time. READY hands the key over and
 * forgets it; the caller checks publicKey against its own derivation.
 */
Answer linkKey(const uint8_t destination[HASH_LEN], const uint8_t signingPublic[32], uint16_t cost, const uint8_t seed[32],
               uint8_t privateKey[32], uint8_t publicKey[32]);
/// Gives up a key that is no longer wanted.
void linkKeyDrop(const uint8_t destination[HASH_LEN]);

/*
 * A 32-byte LXMF stamp: the one a recipient asks of a message, or the one a propagation node asks. `prepared`
 * holds the workblock (built by the caller, which for the older format takes a while); `target` is the largest
 * digest that will do. One search per kind (0 or 1) at a time, known by an id of the caller's; another id
 * replaces it. READY hands the stamp over and forgets it.
 */
Answer messageStamp(unsigned kind, uint32_t id, const Stamp &prepared, const uint8_t target[stamps::DIGEST_LEN],
                    const uint8_t seed[STAMP_SIZE], uint8_t out[STAMP_SIZE]);
void messageStampDrop(unsigned kind);

/// Totals since start, for the log: hashes and keys tried.
void totals(uint64_t &hashes, uint64_t &keys);

} // namespace stamper
} // namespace jinxrns
