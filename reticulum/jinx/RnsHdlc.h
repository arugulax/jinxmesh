#pragma once

/*
 * From SolarOS (https://github.com/zerokelvin-dev/solar_os, Apache-2.0, see ../LICENSE.solaros.txt),
 * renamed for JinxMesh.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define JINX_HDLC_FLAG 0x7EU
#define JINX_HDLC_ESC 0x7DU
#define JINX_HDLC_ESC_MASK 0x20U
#define JINX_HDLC_MIN_FRAME 19U

/* Worst case: every byte escaped, plus the two delimiting flags. */
#define JINX_HDLC_ENCODED_MAX(payload) (2U * (payload) + 2U)

typedef struct {
    uint8_t *buffer;
    size_t capacity;
    size_t length;
    bool in_frame;
    bool escaped;
    bool overflow;
} RnsHdlc_decoder_t;

typedef void (*RnsHdlc_frame_fn)(const uint8_t *frame,
                                                 size_t length,
                                                 void *context);

/* Returns the encoded length, or 0 when capacity is too small. */
size_t RnsHdlc_encode(const uint8_t *payload,
                                      size_t payload_len,
                                      uint8_t *out,
                                      size_t out_capacity);

void RnsHdlc_decoder_init(
    RnsHdlc_decoder_t *decoder,
    uint8_t *buffer,
    size_t capacity);

/* Calls frame_fn for every complete frame of at least MIN_FRAME bytes.
 * Frames that overflow the buffer are dropped whole. */
void RnsHdlc_decoder_feed(
    RnsHdlc_decoder_t *decoder,
    const uint8_t *data,
    size_t length,
    RnsHdlc_frame_fn frame_fn,
    void *context);

#ifdef __cplusplus
}
#endif
