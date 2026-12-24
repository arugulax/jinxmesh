/*
 * JinxMesh on Reticulum: the firmware's side. See JinxRns.h for what is turned into what.
 *
 * This file sees the firmware's headers and none of Reticulum's; RnsCore.cpp is the other way round.
 */

#include "configuration.h"
#ifdef JINX_UNIFIED
// the Unified Edition carries every backend: src/jinx/JinxUnified.cpp calls the one this start runs
#define jinxBackendSetup jinxRnsBackendSetup
#define jinxBackendQueueFree jinxRnsBackendQueueFree
#define jinxBackendRouterSend jinxRnsBackendRouterSend
#endif

#include "FSCommon.h"
#include "JinxRns.h"
#include "RnsClock.h"
#include "RnsCore.h"
#include "RnsPort.h"
#include "SPILock.h"
#include "concurrency/OSThread.h"
#include "gps/RTC.h"
#include "memGet.h"
#include "mesh/HardwareRNG.h"
#include "mesh/MeshModule.h"
#include "mesh/MeshRadio.h"
#include "mesh/MeshService.h"
#include "mesh/NodeDB.h"
#include "mesh/Router.h"
#include "mesh/mesh-pb-constants.h"

#include <string>
#include <vector>

#ifdef ARCH_PORTDUINO
#include "PortduinoFS.h"
#endif
#if defined(ARCH_ESP32) && defined(HAS_SDCARD)
#include <SD.h>
#endif
#if defined(ARCH_ESP32)
#include <esp_heap_caps.h>
#endif

namespace
{

constexpr const char *kConfigFile = "/prefs/rns.cfg";
constexpr const char *kIdentityFile = "/prefs/rns-identity";
constexpr const char *kPeersFile = "/prefs/rns-peers";
constexpr const char *kClockFile = "/prefs/rns-clock";
constexpr uint32_t kPeersMagic = 0x3150524a; // "JRP1"
constexpr size_t kPeersMax = 150;
/* A known peer is told to the view again this often at most: announces repeat. */
constexpr uint32_t kRetellSeconds = 10 * 60;
constexpr uint32_t kPeersSaveMs = 5 * 60 * 1000;
/* A new peer is stored sooner: until it is, a restart forgets whom its node number stands for. */
constexpr uint32_t kNewPeerSaveMs = 5 * 1000;
constexpr uint32_t kClockSaveMs = 30 * 60 * 1000;
constexpr uint32_t kClockEmittedSaveMs = 60 * 1000;
/* Paths and what else Reticulum keeps in memory are written this often, not only at an orderly stop: the
 * device is switched off, not shut down. */
constexpr uint32_t kPersistMs = 10 * 60 * 1000;
/* No time of day before the build; without a build time, 2025-01-01. */
#ifdef BUILD_EPOCH
constexpr uint64_t kBuildMs = (uint64_t)BUILD_EPOCH * 1000ULL;
#else
constexpr uint64_t kBuildMs = 1735689600000ULL;
#endif
/* What of a long message goes into one of the view's messages. */
constexpr size_t kChunk = 200;
/* Attachments kept within an hour, in files and in bytes. */
constexpr uint32_t kAttachmentsHourMs = 60 * 60 * 1000;
constexpr uint32_t kAttachmentsPerHour = 100;
constexpr size_t kAttachmentBytesPerHour = 16U * 1024U * 1024U;

struct Peer {
    uint8_t hash[jinxrns::HASH_LEN];
    uint32_t num;
    char name[jinxrns::NAME_LIMIT + 1];
    uint32_t heard; // seconds since 1970, 0 when the time was not known
    uint32_t told;  // uptime seconds when the view last got it; not stored
    uint8_t toldHops; // the hops the view was last told; not stored
};

struct InFlight {
    uint32_t id;
    uint32_t to;
};

jinxrns::Config rnsConfig = {};
std::string storagePath;
std::vector<Peer> peers;
std::vector<InFlight> inFlight;
bool peersDirty = false;
bool peersNew = false;
uint32_t peersSavedMs = 0;
uint32_t clockSavedMs = 0;
uint32_t persistedMs = 0;
/* The view learns how far a peer is with the peer's announce. Paths are also there right after a start (they
 * are kept) and change without an announce, so the peers are gone through, one every two seconds, and the
 * view is told where the hops differ from what it has. */
uint32_t hopsCheckedMs = 0;
size_t hopsCursor = 0;
uint32_t announcesSeen = 0;
/* What /prefs/rns-clock held at the start: the last real time of day apart from an estimate. */
jinxrns::clock::Stored storedClock = {};
/* The clock Reticulum runs on (jinx_rns_time_ms): the time of day as an offset to the time since start. */
int64_t clockOffset = 0;
bool clockSynced = false;    // from the firmware's own clock (GPS, network time, a phone)
bool clockEstimated = false; // from the last time stored, or from what announces said
/* Announcers' votes on the time of day (RnsClock.h); made at the first start, null when there was no room. */
jinxrns::clock::Votes *clockVotes = nullptr;
/* The emission time of the last own announce, in seconds, and what of it is on flash. */
uint64_t emittedS = 0;
uint64_t emittedSavedS = 0;

/* Ends a text at a whole UTF-8 character within `limit` bytes. A name cut inside a character does not decode,
 * and LXMF programs then show no name at all. */
void copyName(char *out, const char *in, size_t limit)
{
    size_t length = strlen(in);
    if (length > limit) {
        length = limit;
        while (length > 0 && ((unsigned char)in[length] & 0xC0) == 0x80)
            length--;
    }
    memcpy(out, in, length);
    out[length] = '\0';
}
bool started = false;

// ---------------------------------------------------------------------------------------------------------
// Small files
// ---------------------------------------------------------------------------------------------------------

size_t readFile(const char *path, uint8_t *out, size_t capacity)
{
#ifdef FSCom
    concurrency::LockGuard guard(spiLock);
    auto file = FSCom.open(path, FILE_O_READ);
    if (!file)
        return 0;
    const size_t got = file.read(out, capacity);
    file.close();
    return got;
#else
    return 0;
#endif
}

bool writeFile(const char *path, const uint8_t *data, size_t length)
{
#ifdef FSCom
    concurrency::LockGuard guard(spiLock);
    FSCom.mkdir("/prefs");
    std::string temporary = std::string(path) + ".tmp";
    auto file = FSCom.open(temporary.c_str(), FILE_O_WRITE);
    if (!file)
        return false;
    const size_t put = file.write(data, length);
    file.flush();
    file.close();
    if (put != length) {
        FSCom.remove(temporary.c_str());
        return false;
    }
    FSCom.remove(path);
    return FSCom.rename(temporary.c_str(), path);
#else
    return false;
#endif
}

// ---------------------------------------------------------------------------------------------------------
// Settings: /prefs/rns.cfg, lines of key=value
// ---------------------------------------------------------------------------------------------------------

/* The airtime limit as set: a percentage, or this for "what the region allows". */
constexpr uint8_t kAirtimeAuto = 255;
uint8_t airtimeSetting = kAirtimeAuto;

/* The entry of Meshtastic's region table for the region the device is set to; null for none. Reticulum has no
 * regions of its own, and this table already says where each one's band is and how much of the time it may
 * be used. */
const RegionInfo *regionInfo()
{
    if (config.lora.region == meshtastic_Config_LoRaConfig_RegionCode_UNSET)
        return nullptr;
    const RegionInfo *r = regions;
    for (; r->code != meshtastic_Config_LoRaConfig_RegionCode_UNSET && r->code != config.lora.region; r++)
        ;
    return r->code == config.lora.region ? r : nullptr;
}

/* The share of an hour the radio may send for: what was set, or the region's duty cycle where it has one. */
uint8_t airtimeLimit()
{
    if (airtimeSetting != kAirtimeAuto)
        return airtimeSetting;
    const RegionInfo *region = regionInfo();
    if (region && region->dutyCycle > 0.0f && region->dutyCycle < 100.0f)
        return region->dutyCycle < 1.0f ? 1 : (uint8_t)region->dutyCycle;
    return 0;
}

void defaults()
{
    rnsConfig = {};
    airtimeSetting = kAirtimeAuto;
    copyName(rnsConfig.name, owner.long_name, jinxrns::NAME_LIMIT);
    rnsConfig.tcpPort = 4242;
    rnsConfig.lora = true;
    /* The profile SolarOS calls reticulum-us915, which the first M9 was proven on. Elsewhere the frequency
     * is the middle of the region's band (869.525 MHz for EU_868) and the power no more than the region
     * allows: a default that is legal where the device says it is. Every device of a network still has to
     * be set to the same five values by hand; Reticulum has no presets. */
    rnsConfig.profile.frequencyHz = 915000000;
    rnsConfig.profile.bandwidthHz = 125000;
    rnsConfig.profile.spreadingFactor = 8;
    rnsConfig.profile.codingRate = 5;
    rnsConfig.profile.powerDbm = 14;
    rnsConfig.profile.preamble = 18;
    if (const RegionInfo *region = regionInfo()) {
        if (region->code != meshtastic_Config_LoRaConfig_RegionCode_US && region->freqEnd > region->freqStart &&
            !region->wideLora) {
            /* To the nearest 25 kHz. */
            const double middle = ((double)region->freqStart + (double)region->freqEnd) / 2.0;
            rnsConfig.profile.frequencyHz = (uint32_t)(middle * 40.0 + 0.5) * 25000U;
        }
        if (region->powerLimit && region->powerLimit < rnsConfig.profile.powerDbm)
            rnsConfig.profile.powerDbm = (int8_t)region->powerLimit;
    }
    rnsConfig.announceSeconds = 30 * 60;
    /* The nearest propagation node heard holds messages for whoever is away; what it holds for this device is
     * collected only when asked, until a node is set by hand. */
    rnsConfig.autoNode = true;
    rnsConfig.syncSeconds = 30 * 60;
}

bool applySetting(const std::string &key, const std::string &value)
{
    const long number = strtol(value.c_str(), nullptr, 10);
    if (key == "name") {
        copyName(rnsConfig.name, value.empty() ? owner.long_name : value.c_str(), jinxrns::NAME_LIMIT);
    } else if (key == "tcp_host") {
        if (value.size() >= sizeof(rnsConfig.tcpHost))
            return false;
        strcpy(rnsConfig.tcpHost, value.c_str());
    } else if (key == "tcp_port") {
        if (number < 1 || number > 65535)
            return false;
        rnsConfig.tcpPort = (uint16_t)number;
    } else if (key == "lora") {
        rnsConfig.lora = number != 0;
    } else if (key == "frequency_hz") {
        if (number < 137000000 || number > 1020000000)
            return false;
        rnsConfig.profile.frequencyHz = (uint32_t)number;
    } else if (key == "bandwidth_hz") {
        if (number < 7800 || number > 500000)
            return false;
        rnsConfig.profile.bandwidthHz = (uint32_t)number;
    } else if (key == "spreading_factor") {
        if (number < 5 || number > 12)
            return false;
        rnsConfig.profile.spreadingFactor = (uint8_t)number;
    } else if (key == "coding_rate") {
        if (number < 5 || number > 8)
            return false;
        rnsConfig.profile.codingRate = (uint8_t)number;
    } else if (key == "power_dbm") {
        if (number < -9 || number > 22)
            return false;
        rnsConfig.profile.powerDbm = (int8_t)number;
    } else if (key == "airtime_percent") {
        if (value == "auto" || value.empty())
            airtimeSetting = kAirtimeAuto;
        else if (number < 0 || number > 100)
            return false;
        else
            airtimeSetting = (uint8_t)number;
    } else if (key == "pnode") {
        /* "auto": the nearest heard; "none" or empty with auto off: none; otherwise an address */
        std::string hex;
        for (char c : value) {
            if (c != ' ' && c != '<' && c != '>')
                hex += (char)tolower((unsigned char)c);
        }
        if (hex.empty() || hex == "auto") {
            rnsConfig.propagationNode[0] = '\0';
            rnsConfig.autoNode = true;
        } else if (hex == "none") {
            rnsConfig.propagationNode[0] = '\0';
            rnsConfig.autoNode = false;
        } else {
            if (hex.size() != 32 || hex.find_first_not_of("0123456789abcdef") != std::string::npos)
                return false;
            strcpy(rnsConfig.propagationNode, hex.c_str());
            rnsConfig.autoNode = false;
        }
    } else if (key == "sync_s") {
        if (number < 0 || (number > 0 && number < 60))
            return false;
        rnsConfig.syncSeconds = (uint32_t)number;
    } else if (key == "lora_network" || key == "tcp_network") {
        if (value.size() > 32)
            return false;
        strcpy(key[0] == 'l' ? rnsConfig.loraNetwork : rnsConfig.tcpNetwork, value.c_str());
    } else if (key == "lora_passphrase" || key == "tcp_passphrase") {
        if (value.size() > 64)
            return false;
        strcpy(key[0] == 'l' ? rnsConfig.loraPassphrase : rnsConfig.tcpPassphrase, value.c_str());
    } else if (key == "share_position") {
        rnsConfig.sharePosition = number != 0;
    } else if (key == "transport") {
        rnsConfig.transport = number != 0;
    } else if (key == "announce_s") {
        if (number < 0 || (number > 0 && number < 60))
            return false;
        rnsConfig.announceSeconds = (uint32_t)number;
    } else {
        return false;
    }
    return true;
}

void loadSettings()
{
    defaults();
    // made on the first load (in PSRAM on the M9), so a start on another network does not keep it
    constexpr size_t kTextSize = 1536;
    static uint8_t *text = new uint8_t[kTextSize];
    const size_t length = readFile(kConfigFile, text, kTextSize - 1);
    text[length] = '\0';
    char *line = (char *)text;
    while (line && *line) {
        char *end = strchr(line, '\n');
        if (end)
            *end = '\0';
        char *equals = strchr(line, '=');
        if (equals && line[0] != '#') {
            std::string key(line, equals - line);
            std::string value(equals + 1);
            while (!value.empty() && (value.back() == '\r' || value.back() == ' '))
                value.pop_back();
            if (!applySetting(key, value))
                LOG_WARN("Reticulum: setting not taken: %s", line);
        }
        line = end ? end + 1 : nullptr;
    }
}

bool saveSettings()
{
    char text[1024];
    char deviceName[jinxrns::NAME_LIMIT + 1];
    copyName(deviceName, owner.long_name, jinxrns::NAME_LIMIT);
    const bool ownName = strcmp(rnsConfig.name, deviceName) == 0;
    char airtime[8] = "auto";
    if (airtimeSetting != kAirtimeAuto)
        snprintf(airtime, sizeof(airtime), "%u", (unsigned)airtimeSetting);
    const int length = snprintf(text, sizeof(text),
                                "airtime_percent=%s\nname=%s\ntcp_host=%s\ntcp_port=%u\nlora=%d\nfrequency_hz=%u\nbandwidth_hz=%u\n"
                                "spreading_factor=%u\ncoding_rate=%u\npower_dbm=%d\nannounce_s=%u\ntransport=%d\npnode=%s\nsync_s=%u\nshare_position=%d\nlora_network=%s\nlora_passphrase=%s\ntcp_network=%s\ntcp_passphrase=%s\n",
                                airtime, ownName ? "" : rnsConfig.name, rnsConfig.tcpHost, (unsigned)rnsConfig.tcpPort,
                                rnsConfig.lora ? 1 : 0, (unsigned)rnsConfig.profile.frequencyHz,
                                (unsigned)rnsConfig.profile.bandwidthHz, (unsigned)rnsConfig.profile.spreadingFactor,
                                (unsigned)rnsConfig.profile.codingRate, (int)rnsConfig.profile.powerDbm,
                                (unsigned)rnsConfig.announceSeconds, rnsConfig.transport ? 1 : 0,
                                rnsConfig.propagationNode[0] ? rnsConfig.propagationNode : rnsConfig.autoNode ? "auto" : "none",
                                (unsigned)rnsConfig.syncSeconds, rnsConfig.sharePosition ? 1 : 0, rnsConfig.loraNetwork,
                                rnsConfig.loraPassphrase, rnsConfig.tcpNetwork, rnsConfig.tcpPassphrase);
    return length > 0 && (size_t)length < sizeof(text) && writeFile(kConfigFile, (const uint8_t *)text, (size_t)length);
}

// ---------------------------------------------------------------------------------------------------------
// Peers: which node number stands for which LXMF address
// ---------------------------------------------------------------------------------------------------------

void hexOf(const uint8_t *bytes, size_t length, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < length; i++) {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 0x0f];
    }
    out[2 * length] = '\0';
}

Peer *peerByHash(const uint8_t *hash)
{
    for (Peer &peer : peers) {
        if (memcmp(peer.hash, hash, jinxrns::HASH_LEN) == 0)
            return &peer;
    }
    return nullptr;
}

Peer *peerByNum(uint32_t num)
{
    for (Peer &peer : peers) {
        if (peer.num == num)
            return &peer;
    }
    return nullptr;
}

bool numberFree(uint32_t num)
{
    return num >= 4 && num != NODENUM_BROADCAST && num != nodeDB->getNodeNum() && peerByNum(num) == nullptr;
}

/* Four bytes of the address, the first four unless they are taken: so the same peer has the same number on
 * every JinxMesh device, as long as nothing collides. */
uint32_t numberFor(const uint8_t *hash)
{
    for (size_t offset = 0; offset + 4 <= jinxrns::HASH_LEN; offset += 4) {
        const uint32_t num = ((uint32_t)hash[offset] << 24) | ((uint32_t)hash[offset + 1] << 16) |
                             ((uint32_t)hash[offset + 2] << 8) | hash[offset + 3];
        if (numberFree(num))
            return num;
    }
    for (;;) {
        uint32_t num = 0;
        HardwareRNG::fill((uint8_t *)&num, sizeof(num));
        if (numberFree(num))
            return num;
    }
}

void loadPeers()
{
    peers.clear();
#ifdef FSCom
    concurrency::LockGuard guard(spiLock);
    auto file = FSCom.open(kPeersFile, FILE_O_READ);
    if (!file)
        return;
    uint32_t header[2] = {};
    if (file.read((uint8_t *)header, sizeof(header)) == sizeof(header) && header[0] == kPeersMagic && header[1] <= kPeersMax) {
        for (uint32_t i = 0; i < header[1]; i++) {
            Peer peer = {};
            if (file.read(peer.hash, sizeof(peer.hash)) != sizeof(peer.hash) ||
                file.read((uint8_t *)&peer.num, 4) != 4 || file.read((uint8_t *)peer.name, sizeof(peer.name)) != sizeof(peer.name) ||
                file.read((uint8_t *)&peer.heard, 4) != 4)
                break;
            peer.name[jinxrns::NAME_LIMIT] = '\0';
            peers.push_back(peer);
        }
    }
    file.close();
#endif
}

void savePeers()
{
    std::vector<uint8_t> data;
    data.reserve(8 + peers.size() * 57);
    auto put = [&data](const void *bytes, size_t length) {
        data.insert(data.end(), (const uint8_t *)bytes, (const uint8_t *)bytes + length);
    };
    const uint32_t header[2] = {kPeersMagic, (uint32_t)peers.size()};
    put(header, sizeof(header));
    for (const Peer &peer : peers) {
        put(peer.hash, sizeof(peer.hash));
        put(&peer.num, 4);
        put(peer.name, sizeof(peer.name));
        put(&peer.heard, 4);
    }
    if (writeFile(kPeersFile, data.data(), data.size()))
        peersDirty = peersNew = false;
    peersSavedMs = millis();
}

/* Room for one more: the one heard longest ago goes, unless it is a contact (a favorite in the node list). */
void makeRoom()
{
    while (peers.size() >= kPeersMax) {
        size_t oldest = peers.size();
        for (size_t i = 0; i < peers.size(); i++) {
            if (nodeDB->isFavorite(peers[i].num))
                continue;
            if (oldest == peers.size() || peers[i].heard < peers[oldest].heard)
                oldest = i;
        }
        if (oldest == peers.size())
            oldest = 0;
        peers.erase(peers.begin() + oldest);
    }
}

Peer *addPeer(const uint8_t *hash, const char *name)
{
    makeRoom();
    Peer peer = {};
    memcpy(peer.hash, hash, sizeof(peer.hash));
    peer.num = numberFor(hash);
    strncpy(peer.name, name ? name : "", jinxrns::NAME_LIMIT);
    peers.push_back(peer);
    peersDirty = true;
    peersNew = true;
    return &peers.back();
}

/* The view's short name: the first four letters and digits of the name. */
void shortNameOf(const char *name, char out[5])
{
    size_t used = 0;
    for (const char *c = name; *c && used < 4; c++) {
        if (isalnum((unsigned char)*c))
            out[used++] = *c;
    }
    out[used] = '\0';
}

void userOf(const Peer &peer, meshtastic_User &user)
{
    user = meshtastic_User_init_default;
    snprintf(user.id, sizeof(user.id), "!%08x", (unsigned)peer.num);
    if (peer.name[0]) {
        strncpy(user.long_name, peer.name, sizeof(user.long_name) - 1);
    } else {
        /* Nameless: the start of its address, as Reticulum's own tools show one. */
        char hex[33];
        hexOf(peer.hash, jinxrns::HASH_LEN, hex);
        snprintf(user.long_name, sizeof(user.long_name), "<%.8s>", hex);
    }
    shortNameOf(peer.name[0] ? peer.name : user.long_name, user.short_name);
    user.hw_model = meshtastic_HardwareModel_PRIVATE_HW;
    user.role = meshtastic_Config_DeviceConfig_Role_CLIENT;
}

uint32_t nowSeconds()
{
    return getValidTime(RTCQualityDevice);
}

/* Puts the peer into the node list and hands the view its node information, as an announce heard from it. */
void tellPeer(Peer &peer, uint8_t hops)
{
    meshtastic_User user;
    userOf(peer, user);
    /* "Signed": a Reticulum announce is, and was checked before it got here. */
    nodeDB->updateUser(peer.num, user, 0, true);

    meshtastic_MeshPacket *p = packetPool.allocZeroed();
    if (!p)
        return;
    p->from = peer.num;
    p->to = NODENUM_BROADCAST;
    p->id = generatePacketId();
    /* Reticulum's own count, as its tools show it: 1 for a peer with no one in between. 0: not known. */
    p->hop_start = hops;
    p->hop_limit = 0;
    peer.toldHops = hops;
    p->rx_time = nowSeconds();
    p->which_payload_variant = meshtastic_MeshPacket_decoded_tag;
    p->decoded.portnum = meshtastic_PortNum_NODEINFO_APP;
    p->decoded.payload.size =
        pb_encode_to_bytes(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), &meshtastic_User_msg, &user);
    nodeDB->updateFrom(*p); // when it was last heard
    service->sendToPhone(p); // takes it
    peer.told = millis() / 1000 + 1;
}

// ---------------------------------------------------------------------------------------------------------
// What Reticulum reports
// ---------------------------------------------------------------------------------------------------------

void onLog(int level, const char *text)
{
    switch (level) {
    case 0:
        LOG_ERROR("%s", text);
        break;
    case 1:
        LOG_WARN("%s", text);
        break;
    case 2:
        LOG_INFO("%s", text);
        break;
    default:
        LOG_DEBUG("%s", text);
        break;
    }
}

void onAnnounce(const uint8_t hash[jinxrns::HASH_LEN], const char *name, uint8_t hops)
{
    Peer *peer = peerByHash(hash);
    bool changed = false;
    if (!peer) {
        peer = addPeer(hash, name);
        changed = true;
        char hex[33];
        hexOf(hash, jinxrns::HASH_LEN, hex);
        LOG_INFO("Reticulum: new peer <%s> \"%s\" is node 0x%08x, %u hops", hex, name, (unsigned)peer->num, (unsigned)hops);
    } else if (name[0] && strcmp(peer->name, name) != 0) {
        copyName(peer->name, name, jinxrns::NAME_LIMIT);
        changed = true;
        peersDirty = true;
    }
    peer->heard = nowSeconds();
    const uint32_t uptime = millis() / 1000 + 1;
    if (changed || peer->told == 0 || uptime - peer->told > kRetellSeconds || !nodeDB->getMeshNode(peer->num))
        tellPeer(*peer, hops);
}

/* Where to cut a text of UTF-8 so that no character is split: at most `limit` bytes. */
size_t cutAt(const char *text, size_t length, size_t limit)
{
    if (length <= limit)
        return length;
    size_t cut = limit;
    while (cut > 0 && ((unsigned char)text[cut] & 0xC0) == 0x80)
        cut--;
    /* Rather at a space, when there is one in the last quarter. */
    for (size_t back = cut; back > limit - limit / 4; back--) {
        if (text[back] == ' ' || text[back] == '\n')
            return back + 1;
    }
    return cut ? cut : limit;
}

void onMessage(const uint8_t from[jinxrns::HASH_LEN], const char *text, bool truncated, uint64_t timestampMs, bool verified)
{
    Peer *peer = peerByHash(from);
    if (!peer)
        peer = addPeer(from, "");
    uint8_t hops = 0;
    const bool hasPath = jinxrns::pathTo(from, &hops);
    if (peer->told == 0 || !nodeDB->getMeshNode(peer->num))
        tellPeer(*peer, hops);
    peer->heard = nowSeconds();

    /* From a sender whose announce has not been heard: nothing vouches for who wrote it. LXMF programs show
     * such a message as unverified; here the text says so. */
    /* The mark goes on every part of a long text: each part is a message of its own in the view, and a
     * part without it would read as one the sender is vouched for. */
    const std::string mark(verified ? "" : "[Unverified sender] ");
    std::string whole(text);
    if (truncated)
        whole += " [...]";
    size_t offset = 0;
    do {
        const size_t take = cutAt(whole.c_str() + offset, whole.size() - offset, kChunk - mark.size());
        meshtastic_MeshPacket *p = packetPool.allocZeroed();
        if (!p)
            return;
        p->from = peer->num;
        p->to = nodeDB->getNodeNum();
        p->id = generatePacketId();
        p->channel = 0;
        p->hop_start = hasPath ? hops : 0;
        p->hop_limit = 0;
        p->want_ack = false;
        p->pki_encrypted = true; // end to end, to this device's key: what the view's lock stands for
        p->rx_time = nowSeconds();
        (void)timestampMs; // the view orders by arrival; the sender's clock is not trusted for that
        p->which_payload_variant = meshtastic_MeshPacket_decoded_tag;
        p->decoded.portnum = meshtastic_PortNum_TEXT_MESSAGE_APP;
        memcpy(p->decoded.payload.bytes, mark.data(), mark.size());
        memcpy(p->decoded.payload.bytes + mark.size(), whole.c_str() + offset, take);
        p->decoded.payload.size = (pb_size_t)(mark.size() + take);
        MeshModule::callModules(*p, RX_SRC_RADIO);
        packetPool.release(p);
        offset += take;
    } while (offset < whole.size());
}

/* A position that came with a message, in Sideband's telemetry: the node's position, as one heard on a
 * Meshtastic mesh would be, so the map and the node list show it. */
void onPosition(const uint8_t from[jinxrns::HASH_LEN], int32_t latitudeE7, int32_t longitudeE7, int32_t altitudeM, uint32_t time)
{
    Peer *peer = peerByHash(from);
    if (!peer)
        return;
    meshtastic_Position position = meshtastic_Position_init_default;
    position.has_latitude_i = position.has_longitude_i = true;
    position.latitude_i = latitudeE7;
    position.longitude_i = longitudeE7;
    position.has_altitude = true;
    position.altitude = altitudeM;
    position.time = time ? time : nowSeconds();
    position.timestamp = position.time;
    position.location_source = meshtastic_Position_LocSource_LOC_EXTERNAL;
    position.precision_bits = 32;
    nodeDB->updatePosition(peer->num, position, RX_SRC_RADIO);

    meshtastic_MeshPacket *p = packetPool.allocZeroed();
    if (!p)
        return;
    p->from = peer->num;
    p->to = nodeDB->getNodeNum();
    p->id = generatePacketId();
    p->rx_time = nowSeconds();
    p->which_payload_variant = meshtastic_MeshPacket_decoded_tag;
    p->decoded.portnum = meshtastic_PortNum_POSITION_APP;
    p->decoded.payload.size =
        pb_encode_to_bytes(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), &meshtastic_Position_msg, &position);
    service->sendToPhone(p); // takes it
}

/* A file, picture or voice recording that came with a message goes to /attachments/<sender>/ on the card
 * (in the simulator: of its file system). The message's text says where. */
void onAttachment(const uint8_t from[jinxrns::HASH_LEN], const char *name, const uint8_t *data, size_t length, char stored[96])
{
    stored[0] = '\0';
    /* Anyone can send a message with files: no more than this is kept in an hour, whoever it is from. The
     * card is also where the maps are. */
    static uint32_t hourStartMs = 0, hourFiles = 0;
    static size_t hourBytes = 0;
    const uint32_t nowMs = millis();
    if (nowMs - hourStartMs > kAttachmentsHourMs) {
        hourStartMs = nowMs;
        hourFiles = 0;
        hourBytes = 0;
    }
    if (hourFiles >= kAttachmentsPerHour || length > kAttachmentBytesPerHour - hourBytes) {
        LOG_WARN("Reticulum: attachment %s not kept: too many within the hour", name);
        return;
    }
    char sender[9];
    hexOf(from, 4, sender);
    const std::string folder = std::string("/attachments/") + sender;
    std::string path = folder + "/" + name;
    /* Never over a file that is there: a second "photo.jpg" gets the time it came at and a count in front.
     * One more look at the card, not a search for a free number under the SPI lock. */
    static uint32_t sameNames = 0;
    const std::string other =
        folder + "/" + std::to_string(jinx_rns_time_ms() / 1000ULL) + "-" + std::to_string(++sameNames) + "-" + name;
    concurrency::LockGuard guard(spiLock);
#if defined(ARCH_ESP32) && defined(HAS_SDCARD)
    if (SD.cardType() == CARD_NONE)
        return;
    SD.mkdir("/attachments");
    SD.mkdir(folder.c_str());
    if (SD.exists(path.c_str()))
        path = other;
    /* Taken as well: not kept, since opening it would write over it. */
    if (path == other && SD.exists(path.c_str()))
        return;
    File file = SD.open(path.c_str(), FILE_WRITE);
#elif defined(FSCom)
    FSCom.mkdir("/attachments");
    FSCom.mkdir(folder.c_str());
    if (FSCom.exists(path.c_str()))
        path = other;
    if (path == other && FSCom.exists(path.c_str()))
        return;
    auto file = FSCom.open(path.c_str(), FILE_O_WRITE);
#endif
    if (!file)
        return;
    hourFiles++;
    hourBytes += length;
    const size_t put = file.write(data, length);
    file.close();
    if (put == length && path.size() < 96)
        strcpy(stored, path.c_str());
    LOG_INFO("Reticulum: attachment %s, %u bytes, %s", path.c_str(), (unsigned)length, put == length ? "stored" : "not stored whole");
}

void routingToView(uint32_t from, uint32_t requestId, meshtastic_Routing_Error error)
{
    meshtastic_MeshPacket *p = packetPool.allocZeroed();
    if (!p)
        return;
    p->from = from;
    p->to = nodeDB->getNodeNum();
    p->id = generatePacketId();
    p->rx_time = nowSeconds();
    p->which_payload_variant = meshtastic_MeshPacket_decoded_tag;
    p->decoded.portnum = meshtastic_PortNum_ROUTING_APP;
    p->decoded.request_id = requestId;
    meshtastic_Routing routing = meshtastic_Routing_init_default;
    routing.which_variant = meshtastic_Routing_error_reason_tag;
    routing.error_reason = error;
    p->decoded.payload.size =
        pb_encode_to_bytes(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), &meshtastic_Routing_msg, &routing);
    service->sendToPhone(p); // takes it
}

void onDelivery(uint32_t id, jinxrns::Delivery state, const char *reason)
{
    uint32_t to = 0;
    for (size_t i = 0; i < inFlight.size(); i++) {
        if (inFlight[i].id == id) {
            to = inFlight[i].to;
            if (state != jinxrns::SENT)
                inFlight.erase(inFlight.begin() + i);
            break;
        }
    }
    switch (state) {
    case jinxrns::SENT:
        /* From this device itself: "it went out", as Meshtastic's first rebroadcast heard is. */
        routingToView(nodeDB->getNodeNum(), id, meshtastic_Routing_Error_NONE);
        break;
    case jinxrns::DELIVERED:
        LOG_INFO("Reticulum: message 0x%08x delivered", (unsigned)id);
        routingToView(to ? to : nodeDB->getNodeNum(), id, meshtastic_Routing_Error_NONE);
        break;
    case jinxrns::HELD:
        /* A propagation node keeps it for the recipient. The view already shows it as gone out, which is
         * all that is known: whether it is ever collected is not reported back. */
        LOG_INFO("Reticulum: message 0x%08x is held by the propagation node", (unsigned)id);
        break;
    case jinxrns::FAILED:
        LOG_WARN("Reticulum: message 0x%08x failed: %s", (unsigned)id, reason ? reason : "");
        routingToView(nodeDB->getNodeNum(), id, meshtastic_Routing_Error_MAX_RETRANSMIT);
        break;
    }
}

// ---------------------------------------------------------------------------------------------------------
// The thread
// ---------------------------------------------------------------------------------------------------------

/* The clock as Reticulum has it, whether it is a time of day or not: a device without one still has to go
 * on from where it was, or the announces after a restart would carry an earlier time than those before it,
 * and transport nodes keep the path of the newer-looking announce. */
void saveClock()
{
    const uint64_t ms = jinx_rns_time_ms();
    jinxrns::clock::Stored keep = storedClock;
    /* An estimate is kept apart from a real time, so that it never passes for one at the next start. */
    if (clockSynced) {
        keep.syncedMs = ms;
        keep.estimateMs = 0;
    } else {
        keep.estimateMs = clockEstimated ? ms : 0;
    }
    keep.emittedS = emittedS;
    uint8_t data[jinxrns::clock::STORED_BYTES];
    jinxrns::clock::serialize(keep, data);
    if (writeFile(kClockFile, data, sizeof(data)))
        storedClock = keep;
    emittedSavedS = emittedS; // also when it failed: not tried again at every turn of the loop
    clockSavedMs = millis();
}

bool startReticulum()
{
    loadSettings();
    loadPeers();
    uint8_t clockData[jinxrns::clock::STORED_BYTES];
    const size_t clockLength = readFile(kClockFile, clockData, sizeof(clockData));
    if (jinxrns::clock::parse(clockData, clockLength, kBuildMs, &storedClock)) {
        if (storedClock.emittedS > emittedS)
            emittedS = storedClock.emittedS;
        emittedSavedS = emittedS;
        /* The real time of day may have come before the file was read: the same cap as at the first sync. */
        if (clockSynced && jinxrns::clock::capLead(jinx_rns_time_ms() / 1000ULL, &emittedS))
            emittedSavedS = 0;
    }
    if (!clockVotes) {
        /* Kept out of internal RAM, which is nearly full: a small calloc would land there. */
#if defined(ARCH_ESP32)
        clockVotes = (jinxrns::clock::Votes *)heap_caps_calloc(1, sizeof(jinxrns::clock::Votes),
                                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
        if (!clockVotes)
            clockVotes = (jinxrns::clock::Votes *)calloc(1, sizeof(jinxrns::clock::Votes));
    }
    /* Goes on from where it was; the firmware's own time of day, when it comes, replaces it. */
    jinx_rns_time_ms();
    const int64_t restored = jinxrns::clock::restoredOffset(storedClock, kBuildMs);
    if (!clockSynced && restored > clockOffset) {
        clockOffset = restored;
        clockEstimated = true;
    }

#if defined(ARCH_PORTDUINO)
    storagePath = std::string(portduinoVFS->mountpoint()) + "/rns";
#else
    storagePath = "/littlefs/rns";
#endif
    rnsConfig.storage = storagePath.c_str();
    rnsConfig.profile.airtimePercent = airtimeLimit();

    uint8_t key[jinxrns::IDENTITY_LEN];
    const bool have = readFile(kIdentityFile, key, sizeof(key)) == sizeof(key);
    uint8_t inUse[jinxrns::IDENTITY_LEN];
    bool created = false;
    jinxrns::Events events = {onAnnounce, onMessage, onPosition, onAttachment, onDelivery, onLog};
    const bool ok = jinxrns::start(rnsConfig, events, have ? key : nullptr, inUse, &created);
    if (ok && (created || !have)) {
        if (!writeFile(kIdentityFile, inUse, sizeof(inUse)))
            LOG_ERROR("Reticulum: the new identity could not be stored; the address will change at the next start");
    }
    memset(key, 0, sizeof(key));
    memset(inUse, 0, sizeof(inUse));
    if (!ok) {
        LOG_ERROR("Reticulum: not started");
        return false;
    }
    jinxrns::Status status = {};
    jinxrns::status(status);
    char address[33];
    hexOf(status.address, jinxrns::HASH_LEN, address);
    LOG_INFO("Reticulum: started as \"%s\", LXMF address <%s>, %u known peers, server %s:%u, LoRa %s", rnsConfig.name, address,
             (unsigned)peers.size(), rnsConfig.tcpHost[0] ? rnsConfig.tcpHost : "-", (unsigned)rnsConfig.tcpPort,
             rnsConfig.lora ? (status.loraOnline ? "on" : "not answering") : "off");
    return true;
}

class RnsThread : public concurrency::OSThread
{
  public:
    RnsThread() : concurrency::OSThread("Reticulum") {}

  protected:
    int32_t runOnce() override
    {
        if (!started) {
            started = true;
            if (!startReticulum())
                return disable();
            peersSavedMs = clockSavedMs = persistedMs = millis();
        }
        jinxrns::loop();
        const uint32_t now = millis();
        if (peersDirty && now - peersSavedMs > (peersNew ? kNewPeerSaveMs : kPeersSaveMs))
            savePeers();
        /* After every announce, so that the next start's announce is later than this one whatever happens. */
        const uint32_t announces = jinxrns::announcesSent();
        /* Answers to path requests carry an emission time too, and anyone can ask for them: those are written
         * at most once a minute. */
        if (now - clockSavedMs > kClockSaveMs || announces != announcesSeen ||
            (emittedS != emittedSavedS && now - clockSavedMs > kClockEmittedSaveMs)) {
            announcesSeen = announces;
            saveClock();
        }
        if (now - hopsCheckedMs > 2000 && !peers.empty()) {
            hopsCheckedMs = now;
            hopsCursor = (hopsCursor + 1) % peers.size();
            Peer &peer = peers[hopsCursor];
            uint8_t hops = 0;
            if (jinxrns::pathTo(peer.hash, &hops) && hops != 0 && hops != peer.toldHops && nodeDB->getMeshNode(peer.num))
                tellPeer(peer, hops);
        }
        if (now - persistedMs > kPersistMs) {
            persistedMs = now;
            jinxrns::persist();
        }
        return 20;
    }
};

RnsThread *rnsThread = nullptr;

} // namespace

void jinxBackendSetup()
{
    /* Meshtastic's region decides nothing here (the radio profile is Reticulum's own), but without one the
     * firmware keeps the GPS off and the view asks for it. */
#ifndef JINX_UNIFIED
    // (not in the Unified Edition: Meshtastic's settings are shared there, and a region set here would be saved
    // into them; the view and the firmware leave Meshtastic's region aside while a backend runs instead)
    if (config.lora.region == meshtastic_Config_LoRaConfig_RegionCode_UNSET)
        config.lora.region = meshtastic_Config_LoRaConfig_RegionCode_US;
#endif
    if (!rnsThread)
        rnsThread = new RnsThread();
}

uint8_t jinxBackendQueueFree()
{
    jinxrns::Status status = {};
    jinxrns::status(status);
    return status.queued >= 8 ? 0 : (uint8_t)(8 - status.queued);
}

bool jinxBackendRouterSend(const meshtastic_MeshPacket *p, bool fromUser)
{
    if (p->which_payload_variant != meshtastic_MeshPacket_decoded_tag)
        return true;
    const bool text = p->decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP;
    if (!text || isBroadcast(p->to)) {
        /* Positions, telemetry, node information, channel messages: Reticulum has no place for them. Whoever
         * waits for an answer is told there will be none; the rest goes quietly. */
        return !(fromUser && (text || p->want_ack));
    }
    Peer *peer = peerByNum(p->to);
    if (!peer || !jinxrns::running())
        return false;
    char body[sizeof(p->decoded.payload.bytes) + 1];
    memcpy(body, p->decoded.payload.bytes, p->decoded.payload.size);
    body[p->decoded.payload.size] = '\0';
    if (!jinxrns::send(peer->hash, body, p->id))
        return false;
    if (inFlight.size() >= 16)
        inFlight.erase(inFlight.begin());
    inFlight.push_back({p->id, p->to});
    return true;
}

// ---------------------------------------------------------------------------------------------------------
// What the Reticulum sources ask of the firmware (RnsPort.h)
// ---------------------------------------------------------------------------------------------------------

extern "C" uint64_t jinx_rns_uptime_ms(void)
{
    static uint32_t low = 0, high = 0;
    const uint32_t now = millis();
    if (now < low)
        high++;
    low = now;
    return ((uint64_t)high << 32) | now;
}

extern "C" uint64_t jinx_rns_time_ms(void)
{
    const uint64_t up = jinx_rns_uptime_ms();
    const uint32_t valid = getValidTime(RTCQualityDevice);
    if (valid) {
        const bool was = clockSynced;
        jinxrns::clock::sync((int64_t)valid * 1000 - (int64_t)up, &clockSynced, &clockOffset);
        if (!was) {
            clockEstimated = false;
            /* An emission time more than an hour past the first real time came from a wrong estimate; going
             * back costs a path refresh, keeping it would make every own announce a far-future vote. */
            if (jinxrns::clock::capLead((up + (uint64_t)clockOffset) / 1000ULL, &emittedS))
                emittedSavedS = 0; // saved at the next turn of the loop
        }
    }
    return up + (uint64_t)clockOffset;
}

extern "C" void jinx_rns_time_hint(const uint8_t *destination, const uint8_t *identity, uint64_t seconds)
{
    /* Someone's announce says what time it is. Good enough for a device that has no clock at all (its
     * messages would be dated 1970), but the sender alone signs it: only a kept peer sets the clock, anyone
     * else is one vote (RnsClock.h). Never against the device's own time of day, and never backwards. */
    if (!destination || !identity || seconds > jinxrns::clock::HINT_MAX_SECONDS)
        return;
    jinx_rns_time_ms(); // takes the firmware's time of day first, when there is one
    if (clockSynced)
        return;
    const Peer *peer = peerByHash(destination);
    const bool kept = peer && nodeDB && nodeDB->isFavorite(peer->num);
    if (jinxrns::clock::hint(clockVotes, identity, kept, seconds * 1000ULL, jinx_rns_uptime_ms(), kBuildMs, storedClock.syncedMs,
                             clockSynced, &clockOffset)) {
        clockEstimated = true;
        LOG_INFO("Reticulum: time of day estimated from %s as %lu", kept ? "a kept peer" : "several announcers",
                 (unsigned long)(jinx_rns_time_ms() / 1000ULL));
    }
}

extern "C" uint64_t jinx_rns_announce_seconds(void)
{
    /* Transport nodes keep the path of the newer-looking announce: after a wrong estimate gave way to the real
     * time of day, the own announces go on from the last one until the clock passes it. */
    return jinxrns::clock::emission(jinx_rns_time_ms() / 1000ULL, &emittedS);
}

extern "C" bool jinx_rns_own_position(int32_t *latitude_e7, int32_t *longitude_e7, int32_t *altitude_m, uint32_t *fixed)
{
    if (!localPosition.has_latitude_i || !localPosition.has_longitude_i || (localPosition.latitude_i == 0 && localPosition.longitude_i == 0))
        return false;
    *latitude_e7 = localPosition.latitude_i;
    *longitude_e7 = localPosition.longitude_i;
    *altitude_m = localPosition.altitude;
    *fixed = localPosition.timestamp ? localPosition.timestamp : localPosition.time;
    return true;
}

extern "C" bool jinx_rns_random(uint8_t *out, size_t length)
{
    return HardwareRNG::fill(out, length);
}

extern "C" size_t jinx_rns_heap_size(void)
{
    return memGet.getHeapSize();
}

extern "C" size_t jinx_rns_heap_free(void)
{
    return memGet.getFreeHeap();
}

// ---------------------------------------------------------------------------------------------------------
// For the view
// ---------------------------------------------------------------------------------------------------------

extern "C" int jinxmesh_rns_status(jinxmesh_rns_status_t *out)
{
    if (!out)
        return 0;
    memset(out, 0, sizeof(*out));
    jinxrns::Status status = {};
    jinxrns::status(status);
    out->running = status.running;
    out->tcp_online = status.tcpOnline;
    out->lora_online = status.loraOnline;
    out->lora_heard = status.loraHeard;
    if (status.running) {
        hexOf(status.address, jinxrns::HASH_LEN, out->address);
        hexOf(status.identityHash, jinxrns::HASH_LEN, out->identity);
    }
    strncpy(out->name, rnsConfig.name, sizeof(out->name) - 1);
    strncpy(out->tcp_host, rnsConfig.tcpHost, sizeof(out->tcp_host) - 1);
    out->tcp_port = rnsConfig.tcpPort;
    out->frequency_hz = rnsConfig.profile.frequencyHz;
    out->bandwidth_hz = rnsConfig.profile.bandwidthHz;
    out->spreading_factor = rnsConfig.profile.spreadingFactor;
    out->coding_rate = rnsConfig.profile.codingRate;
    out->power_dbm = rnsConfig.profile.powerDbm;
    out->paths = status.paths;
    out->peers = (uint32_t)peers.size();
    out->announces_sent = status.announcesSent;
    out->announces_received = status.announcesReceived;
    out->sent = status.sent;
    out->delivered = status.delivered;
    out->failed = status.failed;
    out->received = status.received;
    out->rejected = status.rejected;
    out->lora_rssi = status.loraRssi;
    out->lora_snr = status.loraSnr;
    out->queued = status.queued;
    out->lora_enabled = rnsConfig.lora;
    out->announce_s = rnsConfig.announceSeconds;
    out->transport = rnsConfig.transport;
    strncpy(out->pnode, status.propagationNode, sizeof(out->pnode) - 1);
    out->pnode_hops = status.propagationHops;
    out->pnode_cost = (uint8_t)status.propagationCost;
    out->pnode_mode = rnsConfig.propagationNode[0] ? 2 : rnsConfig.autoNode ? 1 : 0;
    out->sync_s = rnsConfig.syncSeconds;
    out->share_position = rnsConfig.sharePosition;
    /* The names, and only whether a passphrase is set: a passphrase is never handed out again. */
    strncpy(out->lora_network, rnsConfig.loraNetwork, sizeof(out->lora_network) - 1);
    strncpy(out->tcp_network, rnsConfig.tcpNetwork, sizeof(out->tcp_network) - 1);
    out->lora_closed = rnsConfig.loraNetwork[0] || rnsConfig.loraPassphrase[0];
    out->tcp_closed = rnsConfig.tcpNetwork[0] || rnsConfig.tcpPassphrase[0];
    out->lora_has_passphrase = rnsConfig.loraPassphrase[0] != 0;
    out->tcp_has_passphrase = rnsConfig.tcpPassphrase[0] != 0;
    out->held = status.held;
    out->collected = status.collected;
    strncpy(out->sync_result, status.syncResult ? status.syncResult : "", sizeof(out->sync_result) - 1);
    out->stamp_value = status.stampValue;
    out->stamp_working = status.stampWorking;
    out->stamp_tries_k = (uint32_t)(status.stampTries / 1000ULL);
    out->pnode_proven = status.propagationProven;
    out->airtime_limit = rnsConfig.profile.airtimePercent;
    out->airtime_used = status.loraAirtimeUsed;
    out->airtime_held = status.loraAirtimeHeld;
    out->link_requests_dropped = status.linkRequestsDropped;
    return 1;
}

extern "C" int jinxmesh_rns_announce(void)
{
    if (!jinxrns::running())
        return 0;
    jinxrns::announce();
    return 1;
}

extern "C" int jinxmesh_rns_peer_address(uint32_t node, char out[33])
{
    const Peer *peer = peerByNum(node);
    if (!peer || !out)
        return 0;
    hexOf(peer->hash, jinxrns::HASH_LEN, out);
    return 1;
}

extern "C" int jinxmesh_rns_paper(uint32_t node, const char *text, char *out, unsigned capacity)
{
    const Peer *peer = peerByNum(node);
    if (!peer || !text || !out)
        return 0;
    const int length = (int)jinxrns::paper(peer->hash, text, out, capacity);
#ifdef ARCH_PORTDUINO
    /* The simulator's screen cannot be scanned: its log has the address, to hand to an LXMF program by hand. */
    if (length > 0)
        LOG_INFO("Reticulum: paper message %s", out);
#endif
    return length;
}

extern "C" int jinxmesh_rns_collect(void)
{
    if (!jinxrns::running())
        return 0;
    jinxrns::collect();
    return 1;
}

extern "C" int jinxmesh_rns_path(uint32_t node, uint8_t *hops)
{
    const Peer *peer = peerByNum(node);
    return peer && jinxrns::pathTo(peer->hash, hops) ? 1 : 0;
}

extern "C" int jinxmesh_rns_find_path(uint32_t node)
{
    const Peer *peer = peerByNum(node);
    if (!peer || !jinxrns::running())
        return 0;
    jinxrns::requestPath(peer->hash);
    return 1;
}

extern "C" int jinxmesh_rns_add_peer(const char *address, const char *name, uint32_t *node)
{
    if (!address || !started)
        return 0;
    std::string hex(address);
    if (hex.size() == 34 && hex.front() == '<' && hex.back() == '>')
        hex = hex.substr(1, 32);
    if (hex.size() != 32)
        return 0;
    uint8_t hash[jinxrns::HASH_LEN];
    for (size_t i = 0; i < jinxrns::HASH_LEN; i++) {
        if (!isxdigit((unsigned char)hex[2 * i]) || !isxdigit((unsigned char)hex[2 * i + 1]))
            return 0;
        hash[i] = (uint8_t)strtoul(hex.substr(2 * i, 2).c_str(), nullptr, 16);
    }
    Peer *peer = peerByHash(hash);
    if (!peer)
        peer = addPeer(hash, name);
    else if (name && name[0] && !peer->name[0]) {
        strncpy(peer->name, name, jinxrns::NAME_LIMIT);
        peersDirty = true;
    }
    tellPeer(*peer, 0);
    if (node)
        *node = peer->num;
    savePeers();
    return 1;
}

extern "C" int jinxmesh_rns_set(const char *key, const char *value)
{
    if (!key || !value || !applySetting(key, value))
        return 0;
    if (strcmp(key, "name") == 0)
        jinxrns::setName(rnsConfig.name);
    if (strcmp(key, "share_position") == 0)
        jinxrns::setSharePosition(rnsConfig.sharePosition);
    return saveSettings() ? 1 : 0;
}
