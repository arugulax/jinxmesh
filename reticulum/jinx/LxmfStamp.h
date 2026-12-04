#pragma once

/*
 * LXMF proof-of-work stamps, after SolarOS's solar_os_lxmf_stamp (https://github.com/zerokelvin-dev/solar_os,
 * Apache-2.0, see ../LICENSE.solaros.txt), on the firmware's own SHA-256.
 *
 * A stamp is 32 bytes such that SHA-256(workblock || stamp) starts with at least `cost` zero bits, where the
 * workblock is `rounds` HKDF-SHA256 outputs of 256 bytes derived from the stamped material: a message ID, or
 * a propagation transient ID. The workblock is the same for every candidate and a whole number of SHA-256
 * blocks, so it is hashed once and each candidate costs one block; nothing of it is kept but that hash state.
 */

#include <SHA256.h>
#include <stddef.h>
#include <stdint.h>

namespace jinxrns
{

constexpr size_t STAMP_SIZE = 32;
constexpr uint32_t STAMP_ROUNDS_PROPAGATION = 1000;

class Stamp
{
  public:
    /// Material is at most 32 bytes. rounds 0: the workblock is the material itself, as LXMF 1.3.2 and
    /// later make and check stamps.
    bool start(const uint8_t *material, size_t length, uint32_t rounds);
    /// SHA-256(workblock || candidate), for a search against a fractional cost (RnsStamps.h).
    void digest(const uint8_t candidate[STAMP_SIZE], uint8_t out[32]) const;
    /// Building the workblock takes a while (well under a millisecond a round), so it is done in slices.
    /// True when it is whole.
    bool build(uint32_t maxRounds);
    /// The number of leading zero bits a candidate scores; it is valid for any cost up to that.
    uint32_t value(const uint8_t candidate[STAMP_SIZE]) const;
    /// Tries up to maxAttempts candidates, counting up from `candidate`. True: it holds a stamp worth at
    /// least `cost`. False: it holds the next one to try. Start from random bytes.
    bool search(uint32_t cost, uint8_t candidate[STAMP_SIZE], uint32_t maxAttempts) const;

  private:
    SHA256 workblock_;
    uint8_t material_[32];
    size_t materialLen_ = 0;
    uint32_t rounds_ = 0;
    uint32_t built_ = 0;
};

} // namespace jinxrns
