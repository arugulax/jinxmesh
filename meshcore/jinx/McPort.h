#pragma once
/*
 * What the MeshCore side of JinxMesh for MeshCore needs from the firmware, as plain C: the clock, random bytes,
 * the own position and the LoRa radio. Implemented in JinxMc.cpp and McRadio.cpp, which see the firmware's
 * headers; called from McCore.cpp, which sees MeshCore's.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Seconds since 1970 once the time of day is known; before that the last time known plus the time since
/// start. Steps forward when the time of day arrives, never back.
uint32_t jinx_mc_time(void);
bool jinx_mc_random(uint8_t *out, size_t length);
/// The own position, when one is known: degrees times 1e7.
bool jinx_mc_own_position(int32_t *latitude_e7, int32_t *longitude_e7);

typedef struct {
    uint32_t frequency_hz;
    uint32_t bandwidth_hz;
    uint8_t spreading_factor;
    uint8_t coding_rate; /* denominator: 5 for 4/5 */
    int8_t power_dbm;
    uint16_t preamble;
} jinx_mc_radio_config_t;

/// Sets the radio up and leaves it listening. False: no radio in this build, or it refused.
bool jinx_mc_radio_start(const jinx_mc_radio_config_t *config);
void jinx_mc_radio_stop(void);
/// One received frame: its length, 0 for none, -1 for a frame with a bad checksum, -2 when the radio no longer
/// listens (start it again).
int jinx_mc_radio_receive(uint8_t *out, size_t capacity, int16_t *rssi_dbm, int8_t *snr_db);
/// Starts sending one frame and returns at once: jinx_mc_radio_sent() says when it is out, and
/// jinx_mc_radio_listen() is called after it. False: not started, and the radio listens again.
bool jinx_mc_radio_send(const uint8_t *frame, size_t length);
/// True once the frame started last is out, or the radio gave up on it.
bool jinx_mc_radio_sent(void);
/// Back to listening after a frame was sent (or was given up). False: the radio does not listen.
bool jinx_mc_radio_listen(void);
/// True while a frame is coming in (its preamble or header was seen): not the time to start sending.
bool jinx_mc_radio_receiving(void);

#ifdef __cplusplus
}
#endif
