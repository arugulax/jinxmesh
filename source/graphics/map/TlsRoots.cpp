#include "graphics/map/TlsRoots.h"
#include <cstring>

namespace tlsroots
{
const char *const c_failed = "The server's certificate could not be checked";

bool certificateError(int code)
{
    // X.509 (-0x2080 to -0x3000), public keys of certificates (-0x3880 to -0x3F80), and the TLS layer's own
    // certificate answers: no CA chain (-0x7680), a bad certificate (-0x7A00). Out of memory while parsing
    // (X509_ALLOC_FAILED -0x2880, PK_ALLOC_FAILED -0x3F80) lies in those ranges but says nothing of the server
    if (code == -0x2880 || code == -0x3F80)
        return false;
    return (code <= -0x2080 && code >= -0x3000) || (code <= -0x3880 && code >= -0x3F80) || code == -0x7680 || code == -0x7A00;
}

#if defined(ARDUINO_ARCH_ESP32)
bool isRoot(const uint8_t *subject, size_t subjectLength, const uint8_t *key, size_t keyLength)
{
    // the bundle: count x u32 offsets, then per root u16 subject length, u16 key length, subject, key (all
    // little-endian, read a byte at a time: the entries are not aligned)
    auto u32 = [](const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; };
    auto u16 = [](const uint8_t *p) { return (size_t)(p[0] | p[1] << 8); };
    if (!subject || !key || c_bundleSize < 4)
        return false;
    const uint32_t count = u32(c_bundle) / 4;
    for (uint32_t i = 0; i < count && 4 * i + 4 <= c_bundleSize; i++) {
        const size_t at = u32(c_bundle + 4 * i);
        if (at + 4 > c_bundleSize)
            return false;
        const size_t nameLength = u16(c_bundle + at), rootKeyLength = u16(c_bundle + at + 2);
        if (at + 4 + nameLength + rootKeyLength > c_bundleSize)
            return false;
        const uint8_t *name = c_bundle + at + 4;
        if (nameLength == subjectLength && rootKeyLength == keyLength && memcmp(name, subject, nameLength) == 0 &&
            memcmp(name + nameLength, key, keyLength) == 0)
            return true;
    }
    return false;
}
#else
bool isRoot(const uint8_t *, size_t, const uint8_t *, size_t)
{
    return false;
}
#endif
} // namespace tlsroots

#if defined(ARDUINO_ARCH_ESP32)
#include "esp_crt_bundle.h"
#include "util/ILog.h"

// in the SDK (esp_crt_bundle.c), not in its header
extern "C" int esp_crt_verify_callback(void *buf, mbedtls_x509_crt *const crt, const int depth, uint32_t *const flags);

namespace tlsroots
{
int verify(void *context, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    // nothing else wrong with it but that no root was found above it (a weak hash in its own signature does
    // not count: that signature is not what makes it trusted), and it is one of the roots
    if (crt && (*flags & ~MBEDTLS_X509_BADCERT_BAD_MD) == MBEDTLS_X509_BADCERT_NOT_TRUSTED &&
        isRoot(crt->subject_raw.p, crt->subject_raw.len, crt->pk_raw.p, crt->pk_raw.len)) {
        *flags = 0;
        return 0;
    }
    return esp_crt_verify_callback(context, crt, depth, flags);
}

int attachTo(void *sslConfig)
{
    if (esp_crt_bundle_attach(sslConfig) != ESP_OK)
        return MBEDTLS_ERR_X509_FATAL_ERROR; // negative, so that the connection stops here
    mbedtls_ssl_conf_verify((mbedtls_ssl_config *)sslConfig, verify, nullptr);
    return 0;
}

bool Client::useRoots(void)
{
    // setCACertBundle() does not tell when the SDK refuses the bundle (more roots than the build allows); the
    // connection would then be checked against the SDK's own small set, or fail. Refused here instead, so the
    // download says why. Set again each time: it is one global of the SDK, which other code may have changed
    if (esp_crt_bundle_set(c_bundle, c_bundleSize) != ESP_OK) {
        ILOG_ERROR("TLS roots refused by the SDK (%u roots; CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_MAX_CERTS too small?)",
                   (unsigned)c_bundleCount);
        return false;
    }
    setCACertBundle(c_bundle, c_bundleSize);
    if (!sslclient)
        return false;
    sslclient->bundle_attach_cb = attachTo;
    return true;
}
} // namespace tlsroots
#endif
