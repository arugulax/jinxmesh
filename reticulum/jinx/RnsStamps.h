#pragma once

/*
 * Reticulum's network stamps (RNS 1.6.x, RNS/Stamps.py): proof of work that a node on a current release asks
 * of every announce, path request and link request before it will handle one.
 *
 *  - A stamp is 14 bytes such that SHA-256(material || stamp), read as a number, is at most the target of the
 *    cost asked. Costs are fixed-point, in 1/256 of a bit (23.5 is 6016), and the target comes from a table
 *    that every implementation must share bit for bit.
 *  - A link request carries no stamp of its own: the X25519 key it opens with is the stamp, so keys are tried
 *    until SHA-256(material || public key) is low enough.
 *
 * Nothing here names a Reticulum type or starts a thread; RnsStamper runs it in the background.
 */

#include <SHA256.h>
#include <stddef.h>
#include <stdint.h>

namespace jinxrns
{
namespace stamps
{

constexpr size_t NET_STAMP_LEN = 14;
constexpr size_t DIGEST_LEN = 32;
/// One bit of cost in fixed point.
constexpr uint16_t COST_ONE = 256;
/// Reticulum's hard cap on any cost (Transport.STAMP_COST_CAP).
constexpr uint16_t COST_CAP = 100 * COST_ONE;
/// The defaults of RNS 1.6.2 (Transport.py): what an announce and a path request must be worth to be taken,
/// what the reference aims for when it makes an announce stamp, and what a link request must be worth to a
/// peer that announced no cost of its own.
constexpr uint16_t COST_DESTINATION = 23 * COST_ONE + COST_ONE / 2;
constexpr uint16_t VALUE_DESTINATION = 25 * COST_ONE;
constexpr uint16_t COST_PATH_REQUEST = 4045; // 15.8, rounded as cost_to_fp rounds it
constexpr uint16_t COST_LINK_REQUEST = 12 * COST_ONE + COST_ONE / 2;
constexpr uint16_t COST_LINK_CAP = 40 * COST_ONE;

/// A cost as Reticulum writes it (a float) in fixed point, rounded and capped as cost_to_fp does.
uint16_t costToFp(double cost);
/// The largest digest, big-endian, that is worth `cost`.
void target(uint16_t cost, uint8_t out[DIGEST_LEN]);
/// What a digest is worth (stamp_value), never more than it would be valid for.
uint16_t value(const uint8_t digest[DIGEST_LEN]);
inline bool meets(const uint8_t digest[DIGEST_LEN], const uint8_t wanted[DIGEST_LEN])
{
    for (size_t i = 0; i < DIGEST_LEN; i++) {
        if (digest[i] != wanted[i])
            return digest[i] < wanted[i];
    }
    return true;
}

/*
 * SHA-256(material || candidate) for many candidates: the material is hashed once as far as whole blocks go.
 */
class Hasher
{
  public:
    void start(const uint8_t *material, size_t length);
    void digest(const uint8_t *candidate, size_t length, uint8_t out[DIGEST_LEN]) const;

  private:
    SHA256 base_;
};

/*
 * The search for a 14-byte stamp, a slice at a time. Candidates count up from random bytes.
 */
class StampSearch
{
  public:
    void start(const uint8_t *material, size_t length, const uint8_t seed[NET_STAMP_LEN]);
    /// Tries up to maxAttempts candidates. True: `found` holds one worth at least `cost`.
    bool step(uint16_t cost, uint32_t maxAttempts, uint8_t found[NET_STAMP_LEN]);
    /// What a given stamp is worth for this material.
    uint16_t worth(const uint8_t stamp[NET_STAMP_LEN]) const;
    uint64_t attempts() const { return attempts_; }

  private:
    Hasher hasher_;
    uint8_t candidate_[NET_STAMP_LEN];
    uint8_t target_[DIGEST_LEN];
    uint16_t targetCost_ = 0xFFFF;
    uint64_t attempts_ = 0;
};

/*
 * The search for a link request key. Deriving a public key from scratch for every try is thousands of
 * scalar multiplications. Instead the private keys tried are k, k+8, k+16, ... (every one a properly clamped
 * X25519 key), whose public keys are P, P+8G, P+16G, ...: each follows from the two before by one
 * differential addition, and a batch of them is brought to the form that is hashed with a single inversion.
 * What comes out is an ordinary X25519 key pair; the caller checks it against the library's own derivation
 * before using it.
 */
class KeySearch
{
  public:
    static constexpr size_t BATCH = 32;

    KeySearch();
    ~KeySearch();
    KeySearch(const KeySearch &) = delete;
    KeySearch &operator=(const KeySearch &) = delete;

    /// seed: 32 random bytes, the private key the search counts up from. False: out of memory.
    bool start(const uint8_t *material, size_t length, const uint8_t seed[32]);
    /// Tries up to maxBatches batches of BATCH keys. True: a key worth at least `cost` is in
    /// privateKey()/publicKey().
    bool step(uint16_t cost, uint32_t maxBatches);
    /// The scalar ran out of room to count (in practice never): start again from a new seed.
    bool exhausted() const { return exhausted_; }
    const uint8_t *privateKey() const { return foundPrivate_; }
    const uint8_t *publicKey() const { return foundPublic_; }
    uint64_t attempts() const { return attempts_; }

  private:
    struct State;
    State *state_ = nullptr;
    Hasher hasher_;
    uint8_t scalar_[32];
    uint8_t foundPrivate_[32];
    uint8_t foundPublic_[32];
    uint64_t attempts_ = 0;
    bool exhausted_ = false;
};

/// The X25519 public key of a clamped private key, by this file's own arithmetic: for tests.
void publicKey(const uint8_t privateKey[32], uint8_t out[32]);

} // namespace stamps
} // namespace jinxrns
