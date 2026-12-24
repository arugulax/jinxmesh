#pragma once
#include <cstddef>
#include <cstdint>

/**
 * The root certificates that the servers of map downloads (lists, files, tiles) are checked against on the
 * device: Mozilla's root store in the format of ESP-IDF's certificate bundle, made by tools/gen_tls_roots.py
 * into TlsRootsData.cpp. Dates are not checked (the build has no MBEDTLS_HAVE_TIME_DATE), so a clock that is
 * not set yet does not stop a download. A server whose certificate does not lead to one of these roots, or
 * does not name the host asked for, is not talked to.
 *
 * The SDK refuses a bundle of more roots than CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_MAX_CERTS: the device's build
 * sets it to 200 (variants/esp32s3/ELECROW-ThinkNode-M9/platformio.ini of the firmware).
 */
namespace tlsroots
{
extern const uint8_t c_bundle[];
extern const size_t c_bundleSize;
extern const uint32_t c_bundleCount;

// what a download says when the server's certificate fails the check (or cannot be checked at all)
extern const char *const c_failed;

// a TLS or X.509 error (as NetworkClientSecure::lastError() gives it) that comes from checking the server's
// certificate
bool certificateError(int code);

// true when subject and key (both DER) are those of one of the roots
bool isRoot(const uint8_t *subject, size_t subjectLength, const uint8_t *key, size_t keyLength);
} // namespace tlsroots

#if defined(ARDUINO_ARCH_ESP32)
#include <NetworkClientSecure.h>

namespace tlsroots
{
// the SDK's attach of a bundle to a TLS configuration, with verify() in place of the SDK's check
int attachTo(void *sslConfig);

// the SDK's check (esp_crt_verify_callback), which takes only a root that signed the topmost certificate the
// server sent. Also taken here: a topmost certificate that is itself one of the roots (same name, same key)
// but signed by an older root that has left the store, as servers send for clients with old stores
int verify(void *context, mbedtls_x509_crt *crt, int depth, uint32_t *flags);

// a TLS client that checks servers against these roots
class Client : public NetworkClientSecure
{
  public:
    // false (nothing to connect with) when the SDK refuses the roots
    bool useRoots(void);
    // NetworkClientSecure keeps the last TLS error across connections: cleared before each, so that an old
    // certificate failure is not taken for the reason of a new one
    void clearError(void)
    {
        if (sslclient)
            sslclient->last_error = 0;
    }
};
} // namespace tlsroots
#endif
