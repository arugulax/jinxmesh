#include "LxmfStamp.h"

#include <string.h>

namespace jinxrns
{

namespace
{

constexpr size_t kHash = 32;
constexpr size_t kBlock = 64;
constexpr size_t kRound = 256;

void sha256Parts(const uint8_t *a, size_t aLen, const uint8_t *b, size_t bLen, uint8_t digest[kHash])
{
    SHA256 sha;
    if (aLen)
        sha.update(a, aLen);
    if (bLen)
        sha.update(b, bLen);
    sha.finalize(digest, kHash);
}

/* HMAC-SHA256 with a key no longer than a block, as every key here is. */
void hmacSha256(const uint8_t *key, size_t keyLen, const uint8_t *a, size_t aLen, const uint8_t *b, size_t bLen,
                uint8_t mac[kHash])
{
    uint8_t pad[kBlock];
    uint8_t inner[kHash];
    memset(pad, 0x36, sizeof(pad));
    for (size_t i = 0; i < keyLen; i++)
        pad[i] ^= key[i];
    SHA256 sha;
    sha.update(pad, sizeof(pad));
    if (aLen)
        sha.update(a, aLen);
    if (bLen)
        sha.update(b, bLen);
    sha.finalize(inner, kHash);
    memset(pad, 0x5c, sizeof(pad));
    for (size_t i = 0; i < keyLen; i++)
        pad[i] ^= key[i];
    sha256Parts(pad, sizeof(pad), inner, sizeof(inner), mac);
}

/* The workblock round index, as msgpack packs an unsigned integer. */
size_t packRound(uint32_t n, uint8_t out[5])
{
    if (n < 0x80U) {
        out[0] = (uint8_t)n;
        return 1;
    }
    if (n <= 0xFFU) {
        out[0] = 0xCCU;
        out[1] = (uint8_t)n;
        return 2;
    }
    if (n <= 0xFFFFU) {
        out[0] = 0xCDU;
        out[1] = (uint8_t)(n >> 8);
        out[2] = (uint8_t)n;
        return 3;
    }
    out[0] = 0xCEU;
    out[1] = (uint8_t)(n >> 24);
    out[2] = (uint8_t)(n >> 16);
    out[3] = (uint8_t)(n >> 8);
    out[4] = (uint8_t)n;
    return 5;
}

/* One round of the workblock: HKDF-SHA256 of the material, salted with SHA-256(material || packed round
 * index), expanded to 256 bytes with no context. */
void workblockRound(const uint8_t *material, size_t materialLen, uint32_t n, uint8_t out[kRound])
{
    uint8_t index[5];
    uint8_t salt[kHash];
    uint8_t prk[kHash];
    sha256Parts(material, materialLen, index, packRound(n, index), salt);
    hmacSha256(salt, sizeof(salt), material, materialLen, nullptr, 0, prk);
    for (uint32_t i = 0; i < kRound / kHash; i++) {
        const uint8_t counter = (uint8_t)(i + 1U);
        const uint8_t *previous = i == 0 ? nullptr : out + (i - 1U) * kHash;
        hmacSha256(prk, sizeof(prk), previous, i == 0 ? 0 : kHash, &counter, 1, out + i * kHash);
    }
}

uint32_t leadingZeroBits(const uint8_t digest[kHash])
{
    uint32_t bits = 0;
    for (size_t i = 0; i < kHash; i++) {
        if (digest[i] == 0) {
            bits += 8;
            continue;
        }
        for (uint8_t mask = 0x80U; (digest[i] & mask) == 0; mask >>= 1)
            bits++;
        break;
    }
    return bits;
}

} // namespace

bool Stamp::start(const uint8_t *material, size_t length, uint32_t rounds)
{
    if (material == nullptr || length == 0 || length > sizeof(material_))
        return false;
    memcpy(material_, material, length);
    materialLen_ = length;
    rounds_ = rounds;
    built_ = 0;
    workblock_.reset();
    if (rounds == 0)
        workblock_.update(material_, materialLen_);
    return true;
}

void Stamp::digest(const uint8_t candidate[STAMP_SIZE], uint8_t out[32]) const
{
    SHA256 sha(workblock_);
    sha.update(candidate, STAMP_SIZE);
    sha.finalize(out, kHash);
}

bool Stamp::build(uint32_t maxRounds)
{
    uint8_t round[kRound];
    for (uint32_t i = 0; i < maxRounds && built_ < rounds_; i++) {
        workblockRound(material_, materialLen_, built_, round);
        workblock_.update(round, sizeof(round));
        built_++;
    }
    return built_ == rounds_;
}

uint32_t Stamp::value(const uint8_t candidate[STAMP_SIZE]) const
{
    uint8_t digest[kHash];
    SHA256 sha(workblock_); // the state after the workblock; the candidate is one more block
    sha.update(candidate, STAMP_SIZE);
    sha.finalize(digest, kHash);
    return leadingZeroBits(digest);
}

bool Stamp::search(uint32_t cost, uint8_t candidate[STAMP_SIZE], uint32_t maxAttempts) const
{
    for (uint32_t tried = 0; tried < maxAttempts; tried++) {
        if (value(candidate) >= cost)
            return true;
        for (size_t i = STAMP_SIZE; i-- > 0;) {
            if (++candidate[i] != 0)
                break;
        }
    }
    return false;
}

} // namespace jinxrns
