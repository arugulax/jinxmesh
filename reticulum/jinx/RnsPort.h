#pragma once

/*
 * What the Reticulum sources need from the firmware, as plain C: the clock, random bytes, heap figures and
 * the LoRa radio. Implemented in JinxRnsPort.cpp and RnsRadio.cpp, which see the firmware's headers; called
 * from the Reticulum library and RnsCore.cpp, which do not.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Milliseconds since 1970 once the time of day is known; before that the last time known plus the time
/// since start. Steps forward when the time of day arrives, never back.
uint64_t jinx_rns_time_ms(void);
/// Milliseconds since start; never steps.
uint64_t jinx_rns_uptime_ms(void);
/// The time of day as someone else on the network has it (the time an announce says it was made at), in
/// seconds since 1970, with the announcing destination and identity (16-byte hashes). Taken only while this
/// device has no time of day of its own, only forward, and from anyone but a kept peer only as one vote.
void jinx_rns_time_hint(const uint8_t *destination, const uint8_t *identity, uint64_t seconds);
/// The emission time for an own announce, in seconds: the clock, but never at or before the last one.
uint64_t jinx_rns_announce_seconds(void);
bool jinx_rns_random(uint8_t *out, size_t length);
size_t jinx_rns_heap_size(void);
size_t jinx_rns_heap_free(void);
/// The own position, when one is known: degrees times 1e7, meters above sea level, when it was fixed.
bool jinx_rns_own_position(int32_t *latitude_e7, int32_t *longitude_e7, int32_t *altitude_m, uint32_t *fixed);

typedef struct {
    uint32_t frequency_hz;
    uint32_t bandwidth_hz;
    uint8_t spreading_factor;
    uint8_t coding_rate; /* denominator: 5 for 4/5 */
    int8_t power_dbm;
    uint16_t preamble;
    bool low_data_rate;
} jinx_radio_config_t;

/// Sets the radio up and leaves it listening. False: no radio in this build, or it refused.
bool jinx_radio_start(const jinx_radio_config_t *config);
void jinx_radio_stop(void);
/// One received frame: its length, 0 for none, -1 for a frame with a bad checksum, -2 when the radio no longer
/// listens (start it again).
int jinx_radio_receive(uint8_t *out, size_t capacity, int16_t *rssi_dbm, int8_t *snr_db);
/// Sends one frame and goes back to listening. Blocks for the frame's time on the air.
bool jinx_radio_send(const uint8_t *frame, size_t length, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
