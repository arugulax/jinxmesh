/*
 * The LoRa radio for MeshCore (McPort.h). The simulator has none: there a UDP multicast group on the local
 * machine stands in for the air, so that several simulators and test programs hear each other.
 */

#include "configuration.h"

#include "McPort.h"

#if defined(JINX_MC_LR1110)

/*
 * The M9's LR1110, driven through RadioLib directly: the pins, the oscillator voltage and the antenna switch
 * are the ones the Meshtastic build of this firmware uses (variant.h, rfswitch.h); the modem settings are
 * MeshCore's. Sync word 0x12, explicit header, checksum on, as MeshCore's own firmware has them.
 */

#include "SPILock.h"
#include "mesh/RadioLibInterface.h"
#include "rfswitch.h"
#include <RadioLib.h>
#include <SPI.h>

// as main.cpp defines it: with the SD card on the same bus it is a second name for that bus's one object
#if defined(HW_SPI1_DEVICE)
#if defined(HAS_SDCARD) && defined(SDCARD_USE_SPI1)
extern SPIClass &SPI1;
#else
extern SPIClass SPI1;
#endif
#endif

namespace
{

LockingArduinoHal *hal = nullptr;
Module *module = nullptr;
LR1110 *lora = nullptr;
bool listening = false;

bool listen()
{
    listening = lora && lora->startReceive() == RADIOLIB_ERR_NONE;
    return listening;
}

} // namespace

extern "C" bool jinx_mc_radio_start(const jinx_mc_radio_config_t *config)
{
    if (!config)
        return false;
    if (!lora) {
        // the bus the firmware has set up for the radio (main.cpp): the second one on the M9
#if defined(HW_SPI1_DEVICE)
        hal = new LockingArduinoHal(SPI1, SPISettings(4000000, MSBFIRST, SPI_MODE0));
#else
        hal = new LockingArduinoHal(SPI, SPISettings(4000000, MSBFIRST, SPI_MODE0));
#endif
        module = new Module(hal, LR1110_SPI_NSS_PIN, LR1110_IRQ_PIN, LR1110_NRESET_PIN, LR1110_BUSY_PIN);
        lora = new LR1110(module);
    }
    listening = false;
#ifdef LR11X0_DIO3_TCXO_VOLTAGE
    const float tcxo = LR11X0_DIO3_TCXO_VOLTAGE;
#else
    const float tcxo = 1.6;
#endif
    int16_t result = lora->begin((float)config->frequency_hz / 1e6f, (float)config->bandwidth_hz / 1e3f, config->spreading_factor,
                                 config->coding_rate, RADIOLIB_LR11X0_LORA_SYNC_WORD_PRIVATE, config->power_dbm, config->preamble,
                                 tcxo);
    if (result != RADIOLIB_ERR_NONE) {
        LOG_ERROR("MeshCore radio: LR1110 did not start (%d)", result);
        return false;
    }
    LR11x0VersionInfo_t version = {};
    if (lora->getVersionInfo(&version) == RADIOLIB_ERR_NONE)
        LOG_INFO("MeshCore radio: LR1110 firmware %d.%d", version.fwMajor, version.fwMinor);
    /* Each step is reported by itself: a refusal names the step, and the ones after it are still tried. */
    bool refused = false;
    auto step = [&refused](const char *what, int16_t outcome) {
        if (outcome != RADIOLIB_ERR_NONE) {
            LOG_ERROR("MeshCore radio: %s refused (%d)", what, (int)outcome);
            refused = true;
        }
    };
    if (tcxo > 0)
        step("oscillator kept on in standby", lora->setStandbyXOSC(true));
    step("checksum", lora->setCRC(2));
    step("DC-DC regulator", lora->setRegulatorDCDC());
#ifdef LR11X0_DIO_AS_RF_SWITCH
    lora->setRfSwitchTable(rfswitch_dio_pins, rfswitch_table);
#endif
    if (refused)
        return false;
    /* The boosted receiver gain is worth a few dB and nothing depends on it: a refusal is reported, asked once
     * more, and then lived with. */
    int16_t gain = lora->setRxBoostedGainMode(true);
    if (gain != RADIOLIB_ERR_NONE) {
        delay(5);
        const int16_t again = lora->setRxBoostedGainMode(true);
        LOG_WARN("MeshCore radio: boosted receiver gain refused (%d), second try %d", (int)gain, (int)again);
    }
    LOG_INFO("MeshCore radio: %.3f MHz, %.1f kHz, SF%u, 4/%u, %d dBm, preamble %u", (double)config->frequency_hz / 1e6,
             (double)config->bandwidth_hz / 1e3, (unsigned)config->spreading_factor, (unsigned)config->coding_rate,
             (int)config->power_dbm, (unsigned)config->preamble);
    return listen();
}

extern "C" void jinx_mc_radio_stop(void)
{
    listening = false;
    if (lora)
        lora->standby();
}

extern "C" int jinx_mc_radio_receive(uint8_t *out, size_t capacity, int16_t *rssi_dbm, int8_t *snr_db)
{
    if (!lora || !listening)
        return -2;
    /* The interrupt line stays up until the flags are cleared, so it is read rather than counted: nothing is
     * missed across a light sleep, which wakes on this line. */
    if (digitalRead(LR1110_IRQ_PIN) == LOW)
        return 0;
    const uint32_t flags = lora->getIrqFlags();
    int outcome = 0;
    if (flags & RADIOLIB_LR11X0_IRQ_RX_DONE) {
        const size_t length = lora->getPacketLength();
        if (length == 0 || length > capacity) {
            lora->clearIrqFlags(RADIOLIB_LR11X0_IRQ_ALL);
            outcome = -1;
        } else {
            const int16_t result = lora->readData(out, length);
            if (result == RADIOLIB_ERR_NONE) {
                if (rssi_dbm)
                    *rssi_dbm = (int16_t)lora->getRSSI();
                if (snr_db)
                    *snr_db = (int8_t)lora->getSNR();
                outcome = (int)length;
            } else {
                outcome = -1; // a bad checksum, mostly
            }
        }
    } else {
        lora->clearIrqFlags(RADIOLIB_LR11X0_IRQ_ALL);
    }
    if (!listen())
        return outcome > 0 ? outcome : -2;
    return outcome;
}

extern "C" bool jinx_mc_radio_send(const uint8_t *frame, size_t length)
{
    if (!lora)
        return false;
    /* Listen before talking: wait for a quiet channel a few times, a random while apart, then send anyway. */
    for (int tries = 0; tries < 6; tries++) {
        if (lora->scanChannel() != RADIOLIB_LORA_DETECTED)
            break;
        delay(40 + (uint32_t)random(120));
    }
    const int16_t result = lora->transmit(frame, length);
    const bool back = listen();
    if (result != RADIOLIB_ERR_NONE)
        LOG_WARN("MeshCore radio: not sent (%d)", result);
    return result == RADIOLIB_ERR_NONE && back;
}

#endif


#if !defined(JINX_MC_LR1110) && defined(ARCH_PORTDUINO)

/*
 * The simulator's air: every frame goes to a UDP multicast group on the loopback interface and every frame
 * of the group is heard, the own ones excepted. Group and port: 239.77.67.1:47671, or what the environment
 * variable JINX_MC_AIR says ("group:port"); JINX_MC_AIR=off switches it off.
 */

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

namespace
{

int air = -1;
sockaddr_in group = {};
uint32_t station = 0; // tells the own frames from those of others

} // namespace

extern "C" bool jinx_mc_radio_start(const jinx_mc_radio_config_t *)
{
    if (air >= 0)
        return true;
    std::string where = getenv("JINX_MC_AIR") ? getenv("JINX_MC_AIR") : "239.77.67.1:47671";
    if (where == "off")
        return false;
    const size_t colon = where.find(':');
    const std::string host = where.substr(0, colon);
    const int port = colon == std::string::npos ? 47671 : atoi(where.c_str() + colon + 1);
    air = socket(AF_INET, SOCK_DGRAM, 0);
    if (air < 0)
        return false;
    int yes = 1;
    setsockopt(air, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#ifdef SO_REUSEPORT
    setsockopt(air, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof(yes));
#endif
    sockaddr_in local = {};
    local.sin_family = AF_INET;
    local.sin_port = htons((uint16_t)port);
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    ip_mreq membership = {};
    membership.imr_multiaddr.s_addr = inet_addr(host.c_str());
    membership.imr_interface.s_addr = htonl(INADDR_LOOPBACK);
    in_addr loopback = {};
    loopback.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(air, (sockaddr *)&local, sizeof(local)) != 0 ||
        setsockopt(air, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership)) != 0 ||
        setsockopt(air, IPPROTO_IP, IP_MULTICAST_IF, &loopback, sizeof(loopback)) != 0) {
        LOG_ERROR("MeshCore radio: the simulated air at %s could not be joined", where.c_str());
        close(air);
        air = -1;
        return false;
    }
    setsockopt(air, IPPROTO_IP, IP_MULTICAST_LOOP, &yes, sizeof(yes));
    fcntl(air, F_SETFL, fcntl(air, F_GETFL, 0) | O_NONBLOCK);
    group.sin_family = AF_INET;
    group.sin_port = htons((uint16_t)port);
    group.sin_addr.s_addr = inet_addr(host.c_str());
    station = ((uint32_t)getpid() << 16) ^ (uint32_t)random();
    LOG_INFO("MeshCore radio: simulated air at %s", where.c_str());
    return true;
}

extern "C" void jinx_mc_radio_stop(void)
{
    if (air >= 0)
        close(air);
    air = -1;
}

extern "C" int jinx_mc_radio_receive(uint8_t *out, size_t capacity, int16_t *rssi_dbm, int8_t *snr_db)
{
    if (air < 0)
        return -2;
    uint8_t frame[4 + 256];
    for (;;) {
        const ssize_t got = recv(air, frame, sizeof(frame), 0);
        if (got <= 4)
            return 0;
        uint32_t from;
        memcpy(&from, frame, 4);
        if (from == station)
            continue;
        if ((size_t)got - 4 > capacity)
            return -1;
        memcpy(out, frame + 4, (size_t)got - 4);
        if (rssi_dbm)
            *rssi_dbm = -60;
        if (snr_db)
            *snr_db = 10;
        return (int)got - 4;
    }
}

extern "C" bool jinx_mc_radio_send(const uint8_t *frame, size_t length)
{
    if (air < 0 || length > 256)
        return false;
    uint8_t out[4 + 256];
    memcpy(out, &station, 4);
    memcpy(out + 4, frame, length);
    return sendto(air, out, length + 4, 0, (sockaddr *)&group, sizeof(group)) == (ssize_t)(length + 4);
}

#elif !defined(JINX_MC_LR1110)

extern "C" bool jinx_mc_radio_start(const jinx_mc_radio_config_t *)
{
    return false;
}

extern "C" void jinx_mc_radio_stop(void) {}

extern "C" int jinx_mc_radio_receive(uint8_t *, size_t, int16_t *, int8_t *)
{
    return -2;
}

extern "C" bool jinx_mc_radio_send(const uint8_t *, size_t)
{
    return false;
}

#endif
