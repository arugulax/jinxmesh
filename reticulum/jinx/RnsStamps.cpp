#include "RnsStamps.h"

#include <math.h>
#include <new>
#include <string.h>

namespace jinxrns
{
namespace stamps
{

namespace
{

/*
 * The target mantissas, floor(2^33 * 2^(f/256)) for f = 0..255, copied from RNS/Stamps.py (TAB). They are
 * authoritative: a value computed here instead could differ in the last bit and with it the verdict on a
 * stamp at the edge.
 */
constexpr unsigned kMantissaBits = 33;
const uint64_t kTab[256] = {
    0x200000000ULL, 0x201635f4bULL, 0x202c7b53fULL, 0x2042d0287ULL, 0x2059347ceULL, 0x206fa85c2ULL,
    0x20862bd0dULL, 0x209cbee5eULL, 0x20b361a62ULL, 0x20ca141c7ULL, 0x20e0d653bULL, 0x20f7a856eULL,
    0x210e8a30eULL, 0x21257beccULL, 0x213c7d958ULL, 0x21538f363ULL, 0x216ab0d9fULL, 0x2181e28bcULL,
    0x21992456eULL, 0x21b076467ULL, 0x21c7d865aULL, 0x21df4abfbULL, 0x21f6cd5ffULL, 0x220e6051aULL,
    0x222603a02ULL, 0x223db756bULL, 0x22557b80dULL, 0x226d5029eULL, 0x2285355d5ULL, 0x229d2b269ULL,
    0x22b531914ULL, 0x22cd48a8eULL, 0x22e57078fULL, 0x22fda90d2ULL, 0x2315f2711ULL, 0x232e4cb06ULL,
    0x2346b7d6dULL, 0x235f33f02ULL, 0x2377c1080ULL, 0x23905f2a5ULL, 0x23a90e62dULL, 0x23c1cebd6ULL,
    0x23daa045fULL, 0x23f383087ULL, 0x240c7710cULL, 0x24257c6afULL, 0x243e9322fULL, 0x2457bb44fULL,
    0x2470f4dceULL, 0x248a3ff70ULL, 0x24a39c9f6ULL, 0x24bd0ae23ULL, 0x24d68acbcULL, 0x24f01c683ULL,
    0x2509bfc3eULL, 0x252374eb2ULL, 0x253d3bea3ULL, 0x255714cdaULL, 0x2570ffa1bULL, 0x258afc72eULL,
    0x25a50b4dcULL, 0x25bf2c3ecULL, 0x25d95f527ULL, 0x25f3a4957ULL, 0x260dfc146ULL, 0x262865dbdULL,
    0x2642e1f89ULL, 0x265d70775ULL, 0x26781164cULL, 0x2692c4cdcULL, 0x26ad8abf2ULL, 0x26c86345bULL,
    0x26e34e6e7ULL, 0x26fe4c463ULL, 0x27195cda0ULL, 0x27348036eULL, 0x274fb669cULL, 0x276aff7fdULL,
    0x27865b862ULL, 0x27a1ca89dULL, 0x27bd4c982ULL, 0x27d8e1be3ULL, 0x27f48a095ULL, 0x28104586cULL,
    0x282c1443eULL, 0x2847f64e1ULL, 0x2863ebb2aULL, 0x287ff47f0ULL, 0x289c10c0cULL, 0x28b840854ULL,
    0x28d483da3ULL, 0x28f0dacd1ULL, 0x290d456b8ULL, 0x2929c3c32ULL, 0x294655e1aULL, 0x2962fbd4dULL,
    0x297fb5aa6ULL, 0x299c83702ULL, 0x29b96533fULL, 0x29d65b03bULL, 0x29f364ed3ULL, 0x2a1082fe8ULL,
    0x2a2db5459ULL, 0x2a4afbd07ULL, 0x2a6856ad3ULL, 0x2a85c5e9eULL, 0x2aa34994bULL, 0x2ac0e1bbdULL,
    0x2ade8e6d6ULL, 0x2afc4fb7cULL, 0x2b1a25a92ULL, 0x2b38104ffULL, 0x2b560fba9ULL, 0x2b7423f75ULL,
    0x2b924d14bULL, 0x2bb08b213ULL, 0x2bcede2b5ULL, 0x2bed4641bULL, 0x2c0bc372eULL, 0x2c2a55cd9ULL,
    0x2c48fd607ULL, 0x2c67ba3a3ULL, 0x2c868c699ULL, 0x2ca573fd7ULL, 0x2cc47104aULL, 0x2ce3838e1ULL,
    0x2d02aba89ULL, 0x2d21e9633ULL, 0x2d413cccfULL, 0x2d60a5f4eULL, 0x2d8024ea1ULL, 0x2d9fb9bbaULL,
    0x2dbf6478cULL, 0x2ddf2530bULL, 0x2dfefbf2aULL, 0x2e1ee8cdeULL, 0x2e3eebd1dULL, 0x2e5f050ddULL,
    0x2e7f34914ULL, 0x2e9f7a6baULL, 0x2ebfd6ac8ULL, 0x2ee049635ULL, 0x2f00d29fbULL, 0x2f2172715ULL,
    0x2f4228e7dULL, 0x2f62f612eULL, 0x2f83da026ULL, 0x2fa4d4c5fULL, 0x2fc5e66d9ULL, 0x2fe70f092ULL,
    0x30084ea87ULL, 0x3029a55baULL, 0x304b13329ULL, 0x306c983d7ULL, 0x308e348c4ULL, 0x30afe82f3ULL,
    0x30d1b3368ULL, 0x30f395b26ULL, 0x31158fb31ULL, 0x3137a148fULL, 0x3159ca845ULL, 0x317c0b75aULL,
    0x319e642d6ULL, 0x31c0d4bc1ULL, 0x31e35d322ULL, 0x3205fda05ULL, 0x3228b6172ULL, 0x324b86a75ULL,
    0x326e6f619ULL, 0x32917056bULL, 0x32b489979ULL, 0x32d7bb34eULL, 0x32fb053fbULL, 0x331e67c8fULL,
    0x3341e2e19ULL, 0x3365769aaULL, 0x338923054ULL, 0x33ace8329ULL, 0x33d0c633cULL, 0x33f4bd1a0ULL,
    0x3418ccf6bULL, 0x343cf5db1ULL, 0x346137d89ULL, 0x348593008ULL, 0x34aa07647ULL, 0x34ce9515eULL,
    0x34f33c266ULL, 0x3517fca78ULL, 0x353cd6aafULL, 0x3561ca426ULL, 0x3586d77faULL, 0x35abfe747ULL,
    0x35d13f32bULL, 0x35f699cc4ULL, 0x361c0e531ULL, 0x36419cd93ULL, 0x366745709ULL, 0x368d082b6ULL,
    0x36b2e51bcULL, 0x36d8dc53eULL, 0x36feede5fULL, 0x372519e44ULL, 0x374b60614ULL, 0x3771c16f3ULL,
    0x37983d209ULL, 0x37bed387eULL, 0x37e584b7aULL, 0x380c50c28ULL, 0x383337bb0ULL, 0x385a39b3fULL,
    0x388156bffULL, 0x38a88ef1fULL, 0x38cfe25caULL, 0x38f751131ULL, 0x391edb280ULL, 0x394680aeaULL,
    0x396e41b9dULL, 0x39961e5cdULL, 0x39be16aabULL, 0x39e62ab6bULL, 0x3a0e5a940ULL, 0x3a36a6561ULL,
    0x3a5f0e101ULL, 0x3a8791d59ULL, 0x3ab031b9fULL, 0x3ad8edd0cULL, 0x3b01c62d9ULL, 0x3b2abae3fULL,
    0x3b53cc07bULL, 0x3b7cf9ac7ULL, 0x3ba643e60ULL, 0x3bcfaac83ULL, 0x3bf92e66fULL, 0x3c22ced63ULL,
    0x3c4c8c29eULL, 0x3c7666762ULL, 0x3ca05dcf1ULL, 0x3cca7248cULL, 0x3cf4a3f78ULL, 0x3d1ef2ef9ULL,
    0x3d495f454ULL, 0x3d73e90cfULL, 0x3d9e905b1ULL, 0x3dc955443ULL, 0x3df437dccULL, 0x3e1f38396ULL,
    0x3e4a566edULL, 0x3e759291bULL, 0x3ea0ecb6dULL, 0x3ecc64f31ULL, 0x3ef7fb5b3ULL, 0x3f23b0044ULL,
    0x3f4f83033ULL, 0x3f7b746d2ULL, 0x3fa784571ULL, 0x3fd3b2d65ULL,
};

// ---------------------------------------------------------------------------------------------------------
// Arithmetic modulo 2^255 - 19, in sixteen limbs of sixteen bits, after TweetNaCl (public domain). Limbs are
// held in 32 bits, which the sums and differences of two reduced numbers fit, so a product of two limbs is a
// single 32 x 32 -> 64 bit multiplication on a 32-bit processor.
// ---------------------------------------------------------------------------------------------------------

typedef int32_t Fe[16];

void feCopy(Fe out, const Fe in)
{
    memcpy(out, in, sizeof(Fe));
}

void feSet(Fe out, int32_t value)
{
    memset(out, 0, sizeof(Fe));
    out[0] = value;
}

void feAdd(Fe out, const Fe a, const Fe b)
{
    for (int i = 0; i < 16; i++)
        out[i] = a[i] + b[i];
}

void feSub(Fe out, const Fe a, const Fe b)
{
    for (int i = 0; i < 16; i++)
        out[i] = a[i] - b[i];
}

void carry(int64_t o[16])
{
    for (int i = 0; i < 16; i++) {
        o[i] += (1LL << 16);
        const int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * 65536;
    }
}

void feMul(Fe out, const Fe a, const Fe b)
{
    int64_t t[31];
    for (int i = 0; i < 31; i++)
        t[i] = 0;
    for (int i = 0; i < 16; i++) {
        const int64_t ai = a[i];
        for (int j = 0; j < 16; j++)
            t[i + j] += ai * b[j];
    }
    for (int i = 0; i < 15; i++)
        t[i] += 38 * t[i + 16];
    carry(t);
    carry(t);
    for (int i = 0; i < 16; i++)
        out[i] = (int32_t)t[i];
}

void feSquare(Fe out, const Fe a)
{
    feMul(out, a, a);
}

void feInvert(Fe out, const Fe in)
{
    Fe c;
    feCopy(c, in);
    for (int a = 253; a >= 0; a--) {
        feSquare(c, c);
        if (a != 2 && a != 4)
            feMul(c, c, in);
    }
    feCopy(out, c);
}

void feUnpack(Fe out, const uint8_t in[32])
{
    for (int i = 0; i < 16; i++)
        out[i] = in[2 * i] + ((int32_t)in[2 * i + 1] << 8);
    out[15] &= 0x7fff;
}

/* The one representative below 2^255 - 19, little-endian. */
void fePack(uint8_t out[32], const Fe in)
{
    int64_t t[16], m[16];
    for (int i = 0; i < 16; i++)
        t[i] = in[i];
    carry(t);
    carry(t);
    carry(t);
    for (int pass = 0; pass < 2; pass++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        const int64_t borrow = (m[15] >> 16) & 1;
        m[14] &= 0xffff;
        if (!borrow)
            memcpy(t, m, sizeof(t));
    }
    for (int i = 0; i < 16; i++) {
        out[2 * i] = (uint8_t)(t[i] & 0xff);
        out[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

/* The Montgomery ladder: scalar times the point with u-coordinate `base`, as X/Z. The scalar is used as it
 * is given, not clamped. */
void ladder(Fe outX, Fe outZ, const uint8_t scalar[32], const Fe base)
{
    static const Fe k121665 = {0xDB41, 1};
    Fe a, b, c, d, e, f;
    feSet(a, 1);
    feCopy(b, base);
    feSet(c, 0);
    feSet(d, 1);
    auto swap = [](Fe p, Fe q, int bit) {
        const int32_t mask = -(int32_t)bit;
        for (int i = 0; i < 16; i++) {
            const int32_t t = mask & (p[i] ^ q[i]);
            p[i] ^= t;
            q[i] ^= t;
        }
    };
    for (int i = 254; i >= 0; i--) {
        const int bit = (scalar[i >> 3] >> (i & 7)) & 1;
        swap(a, b, bit);
        swap(c, d, bit);
        feAdd(e, a, c);
        feSub(a, a, c);
        feAdd(c, b, d);
        feSub(b, b, d);
        feSquare(d, e);
        feSquare(f, a);
        feMul(a, c, a);
        feMul(c, b, e);
        feAdd(e, a, c);
        feSub(a, a, c);
        feSquare(b, a);
        feSub(c, d, f);
        feMul(a, c, k121665);
        feAdd(a, a, d);
        feMul(c, c, a);
        feMul(a, d, f);
        feMul(d, b, base);
        feSquare(b, e);
        swap(a, b, bit);
        swap(c, d, bit);
    }
    feCopy(outX, a);
    feCopy(outZ, c);
}

void clamp(uint8_t scalar[32])
{
    scalar[0] &= 248;
    scalar[31] &= 127;
    scalar[31] |= 64;
}

/* Adds a small number to a little-endian scalar. False: it no longer is a clamped X25519 key. */
bool scalarAdd(uint8_t scalar[32], uint32_t amount)
{
    uint64_t carryOver = amount;
    for (int i = 0; i < 32 && carryOver; i++) {
        carryOver += scalar[i];
        scalar[i] = (uint8_t)carryOver;
        carryOver >>= 8;
    }
    return carryOver == 0 && (scalar[31] & 0xC0) == 0x40;
}

} // namespace

uint16_t costToFp(double cost)
{
    if (!(cost > 0.0))
        return 0;
    const double fp = floor(cost * (double)COST_ONE + 0.5);
    return fp >= (double)COST_CAP ? COST_CAP : (uint16_t)fp;
}

void target(uint16_t cost, uint8_t out[DIGEST_LEN])
{
    if (cost > COST_CAP)
        cost = COST_CAP;
    if (cost == 0) {
        memset(out, 0xFF, DIGEST_LEN); // every digest is worth nothing at least
        return;
    }
    /* (TAB[f] << i) >> 33 with i, f = divmod(256 * 256 - cost, 256): bit b of the mantissa lands on bit
     * b + i - 33 of the target. */
    const uint32_t rest = 256U * COST_ONE - cost;
    const int shift = (int)(rest >> 8) - (int)kMantissaBits;
    const uint64_t mantissa = kTab[rest & 0xFFU];
    memset(out, 0, DIGEST_LEN);
    for (int bit = 0; bit <= (int)kMantissaBits; bit++) {
        const int position = bit + shift;
        if (((mantissa >> bit) & 1U) && position >= 0 && position < 256)
            out[DIGEST_LEN - 1 - (position >> 3)] |= (uint8_t)(1U << (position & 7));
    }
}

uint16_t value(const uint8_t digest[DIGEST_LEN])
{
    int leading = 0;
    while (leading < 256 && !((digest[leading >> 3] >> (7 - (leading & 7))) & 1))
        leading++;
    if (leading == 256)
        return 0xFFFF;
    /* The 34 bits from the first one on, with zeros where the digest ends. */
    uint64_t mantissa = 0;
    for (int i = 0; i <= (int)kMantissaBits; i++) {
        const int position = leading + i;
        const unsigned bit = position < 256 ? (digest[position >> 3] >> (7 - (position & 7))) & 1U : 0U;
        mantissa = (mantissa << 1) | bit;
    }
    /* How many table entries are at or below it: how far the digest has climbed from the next whole bit. */
    unsigned low = 0, high = 256;
    while (low < high) {
        const unsigned middle = (low + high) / 2;
        if (kTab[middle] <= mantissa)
            low = middle + 1;
        else
            high = middle;
    }
    const uint32_t worth = (((uint32_t)leading + 1U) << 8) - low;
    return worth > 0xFFFFU ? 0xFFFF : (uint16_t)worth;
}

void Hasher::start(const uint8_t *material, size_t length)
{
    base_.reset();
    if (length)
        base_.update(material, length);
}

void Hasher::digest(const uint8_t *candidate, size_t length, uint8_t out[DIGEST_LEN]) const
{
    SHA256 sha(base_);
    sha.update(candidate, length);
    sha.finalize(out, DIGEST_LEN);
}

void StampSearch::start(const uint8_t *material, size_t length, const uint8_t seed[NET_STAMP_LEN])
{
    hasher_.start(material, length);
    memcpy(candidate_, seed, NET_STAMP_LEN);
    targetCost_ = 0xFFFF;
    attempts_ = 0;
}

bool StampSearch::step(uint16_t cost, uint32_t maxAttempts, uint8_t found[NET_STAMP_LEN])
{
    if (cost != targetCost_) {
        target(cost, target_);
        targetCost_ = cost;
    }
    uint8_t digest[DIGEST_LEN];
    for (uint32_t tried = 0; tried < maxAttempts; tried++) {
        hasher_.digest(candidate_, NET_STAMP_LEN, digest);
        attempts_++;
        const bool hit = meets(digest, target_);
        if (hit)
            memcpy(found, candidate_, NET_STAMP_LEN);
        for (size_t i = NET_STAMP_LEN; i-- > 0;) {
            if (++candidate_[i] != 0)
                break;
        }
        if (hit)
            return true;
    }
    return false;
}

uint16_t StampSearch::worth(const uint8_t stamp[NET_STAMP_LEN]) const
{
    uint8_t digest[DIGEST_LEN];
    hasher_.digest(stamp, NET_STAMP_LEN, digest);
    return value(digest);
}

struct KeySearch::State {
    Fe previousX, previousZ; // the point of scalar - 8
    Fe currentX, currentZ;   // the point of scalar
    Fe stepPlus, stepMinus;  // u(8G) + 1 and u(8G) - 1
    Fe x[BATCH], z[BATCH], product[BATCH];
};

KeySearch::KeySearch() {}

KeySearch::~KeySearch()
{
    delete state_;
}

bool KeySearch::start(const uint8_t *material, size_t length, const uint8_t seed[32])
{
    if (state_ == nullptr)
        state_ = new (std::nothrow) State;
    if (state_ == nullptr)
        return false;
    hasher_.start(material, length);
    attempts_ = 0;
    exhausted_ = false;

    Fe base, one, x, z;
    feSet(base, 9);
    feSet(one, 1);
    /* The step between keys: 8 times the base point, since a clamped key is a multiple of 8. */
    uint8_t eight[32] = {8};
    ladder(x, z, eight, base);
    feInvert(z, z);
    feMul(x, x, z);
    feAdd(state_->stepPlus, x, one);
    feSub(state_->stepMinus, x, one);

    memcpy(scalar_, seed, 32);
    clamp(scalar_);
    /* Keep well away from the top, so that counting never leaves the clamped form. */
    scalar_[30] &= 0x7F;
    ladder(state_->previousX, state_->previousZ, scalar_, base);
    if (!scalarAdd(scalar_, 8)) {
        exhausted_ = true;
        return true;
    }
    ladder(state_->currentX, state_->currentZ, scalar_, base);
    return true;
}

bool KeySearch::step(uint16_t cost, uint32_t maxBatches)
{
    if (state_ == nullptr || exhausted_)
        return false;
    State &s = *state_;
    uint8_t wanted[DIGEST_LEN], digest[DIGEST_LEN], packed[32];
    target(cost, wanted);
    for (uint32_t batch = 0; batch < maxBatches; batch++) {
        uint8_t last[32];
        memcpy(last, scalar_, 32);
        if (!scalarAdd(last, 8U * BATCH)) {
            exhausted_ = true;
            return false;
        }
        /* The next BATCH points: with A = X + Z and B = X - Z of the current point, the one after it is
         * X' = Zp * (stepMinus * A + stepPlus * B)^2, Z' = Xp * (stepMinus * A - stepPlus * B)^2, where
         * (Xp, Zp) is the point before the current one. */
        for (size_t j = 0; j < BATCH; j++) {
            Fe a, b, da, cb, sum, difference;
            feAdd(a, s.currentX, s.currentZ);
            feSub(b, s.currentX, s.currentZ);
            feMul(da, s.stepMinus, a);
            feMul(cb, s.stepPlus, b);
            feAdd(sum, da, cb);
            feSub(difference, da, cb);
            feSquare(sum, sum);
            feSquare(difference, difference);
            feMul(s.x[j], s.previousZ, sum);
            feMul(s.z[j], s.previousX, difference);
            feCopy(s.previousX, s.currentX);
            feCopy(s.previousZ, s.currentZ);
            feCopy(s.currentX, s.x[j]);
            feCopy(s.currentZ, s.z[j]);
        }
        /* One inversion for the whole batch: invert the product of all Z, then peel one off at a time. */
        feCopy(s.product[0], s.z[0]);
        for (size_t j = 1; j < BATCH; j++)
            feMul(s.product[j], s.product[j - 1], s.z[j]);
        Fe inverse, single;
        feInvert(inverse, s.product[BATCH - 1]);
        bool found = false;
        for (size_t j = BATCH; j-- > 0;) {
            if (j > 0) {
                feMul(single, inverse, s.product[j - 1]);
                feMul(inverse, inverse, s.z[j]);
            } else {
                feCopy(single, inverse);
            }
            feMul(single, single, s.x[j]);
            fePack(packed, single);
            hasher_.digest(packed, sizeof(packed), digest);
            attempts_++;
            if (!found && meets(digest, wanted)) {
                found = true;
                memcpy(foundPublic_, packed, 32);
                memcpy(foundPrivate_, scalar_, 32);
                (void)scalarAdd(foundPrivate_, 8U * (uint32_t)(j + 1U));
            }
        }
        memcpy(scalar_, last, 32);
        if (found)
            return true;
    }
    return false;
}

void publicKey(const uint8_t privateKey[32], uint8_t out[32])
{
    Fe base, x, z;
    uint8_t scalar[32];
    memcpy(scalar, privateKey, 32);
    clamp(scalar);
    feSet(base, 9);
    ladder(x, z, scalar, base);
    feInvert(z, z);
    feMul(x, x, z);
    fePack(out, x);
}

} // namespace stamps
} // namespace jinxrns
