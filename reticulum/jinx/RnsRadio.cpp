/*
 * The LoRa radio for Reticulum (RnsPort.h). In a build without one (the simulator) every call says so, and
 * Reticulum runs on its TCP interface alone.
 */

#include "configuration.h"

#include "RnsPort.h"

#if !defined(JINX_RNS_LR1110)

extern "C" bool jinx_radio_start(const jinx_radio_config_t *)
{
    return false;
}

extern "C" void jinx_radio_stop(void) {}

extern "C" int jinx_radio_receive(uint8_t *, size_t, int16_t *, int8_t *)
{
    return -2;
}

extern "C" bool jinx_radio_send(const uint8_t *, size_t, uint32_t)
{
    return false;
}

#endif
