/*
 * JinxMesh on MeshCore: the firmware's side. See JinxMc.h for what is turned into what.
 *
 * This file sees the firmware's headers and none of MeshCore's; McCore.cpp is the other way round.
 */

#include "configuration.h"
#ifdef JINX_UNIFIED
// the Unified Edition carries every backend: src/jinx/JinxUnified.cpp calls the one this start runs
#define jinxBackendSetup jinxMcBackendSetup
#define jinxBackendQueueFree jinxMcBackendQueueFree
#define jinxBackendRouterSend jinxMcBackendRouterSend
#endif

#include "FSCommon.h"
#include "JinxMc.h"
#include "McCore.h"
#include "McGuard.h"
#include "McPort.h"
#include "SPILock.h"
#include "concurrency/OSThread.h"
#include "gps/RTC.h"
#include "jinx/JinxBackend.h"
#include "mesh/Channels.h"
#include "mesh/HardwareRNG.h"
#include "mesh/MeshModule.h"
#include "mesh/MeshService.h"
#include "mesh/NodeDB.h"
#include "mesh/Router.h"
#include "mesh/mesh-pb-constants.h"
#include "sleep.h"

#include <SHA256.h>
#include <mutex>
#include <string>
#include <vector>

namespace
{

constexpr const char *kConfigFile = "/prefs/mc.cfg";
constexpr const char *kIdentityFile = "/prefs/mc-identity";
constexpr const char *kContactsFile = "/prefs/mc-contacts";
constexpr const char *kClockFile = "/prefs/mc-clock";
/* What was accepted from whom (McGuard.h): a file of its own, so that the contacts file stays as it is. */
constexpr const char *kSeenFile = "/prefs/mc-seen";
constexpr uint32_t kSeenSaveMs = 5 * 60 * 1000;
constexpr uint32_t kContactsMagicOld = 0x31434d4a; // "JMC1": the node number and the contact
constexpr uint32_t kContactsMagic = 0x32434d4a;    // "JMC2": the node number, the marks and the contact
constexpr size_t kContactsMax = 200;
/* A known contact is told to the view again this often at most: adverts repeat. */
constexpr uint32_t kRetellSeconds = 10 * 60;
constexpr uint32_t kContactsSaveMs = 60 * 1000;
/* A new contact is stored sooner: until it is, a restart forgets whom its node number stands for. */
constexpr uint32_t kNewContactSaveMs = 5 * 1000;
constexpr uint32_t kClockSaveMs = 30 * 60 * 1000;
constexpr uint32_t kChannelCheckMs = 3 * 1000;
/* Written into settings that this version stored: older ones had a flooded advert every 12 hours as the
 * default, which nobody had chosen. */
constexpr int kSettingsVersion = 2;
constexpr uint32_t kOldDefaultAdvertSeconds = 12 * 3600;

/* What is remembered about a contact besides what MeshCore keeps. */
constexpr uint8_t kMarkJinx = 0x01;   // it runs this firmware: it sent a datagram of its kind, or answered one
constexpr uint8_t kMarkTalked = 0x02; // there is a conversation with it: it is kept when the list is full

/* Those known by a name alone (channel senders, and members of a private channel whose advert was not heard)
 * are many on a busy channel and anyone can make more: so many are remembered, the longest silent gives way,
 * and so many new ones a minute get a node of their own. */
constexpr size_t kNameOnlyMax = 40;
constexpr uint32_t kNewNamesBurst = 20;
constexpr uint32_t kNewNameEveryMs = 10 * 1000;
constexpr const char *kOthersName = "Others on the channel";
constexpr const char *kMemberPrefix = "Member ";

/* The key of MeshCore's public channel, which every MeshCore device has. */
constexpr uint8_t kPublicKey[16] = {0x8b, 0x33, 0x87, 0xe9, 0xc5, 0xcd, 0xea, 0x6a, 0xc9, 0xe5, 0xed, 0xba, 0xa1, 0x15, 0xcd, 0x72};

/* What a datagram carries before the payload. On a channel: who (four bytes of the sender's key), which port
 * (two bytes, the low one first), the packet's number. To one contact: the port alone; who it is from is known. */
constexpr size_t kChannelHeader = 4 + 2 + 4;
constexpr size_t kDirectHeader = 2;

struct Peer {
    uint8_t key[jinxmc::KEY_LEN]; // all zero: known by name only, from a channel
    uint32_t num;
    char name[jinxmc::NAME_LIMIT + 1];
    uint8_t type;
    uint8_t marks;                   // kMark...
    uint32_t used;                   // uptime seconds when it last sent something; not stored
    uint32_t told;                   // uptime seconds when the view last got it; not stored
    int32_t latitudeE6, longitudeE6; // the position the view last got; not stored
};

/* A message of the view that is on its way: a long text goes as several parts under the one number. */
struct InFlight {
    uint32_t id;
    uint32_t to;
    uint8_t parts;   // not confirmed yet
    bool datagram;   // of this firmware's kind: an answer says that the other side runs it
    bool sentTold;   // the view knows that it went out
    bool failedTold; // the view knows that a part found no answer
};

/* A message that was shown: the same one sent again by its sender is not shown again. */
struct Shown {
    uint32_t from;
    uint32_t senderTime;
    uint32_t textHash;
    uint32_t at; // uptime seconds
};
constexpr size_t kShownMax = 24;
constexpr uint32_t kShownSeconds = 5 * 60;

jinxmc::Config mcConfig = {};
bool ownName = true; // the name is the device's long name, and follows it
bool regionChosen = false; // the user said where the device is, or gave radio settings: until then the radio is off
std::vector<Peer> peers;
std::vector<InFlight> inFlight;
Shown shown[kShownMax] = {};
size_t shownNext = 0;
uint32_t contactsSavedMs = 0;
bool contactsDirty = false;
bool contactsNew = false;
uint32_t clockSavedMs = 0;
uint32_t storedClock = 0;
uint32_t channelCheckedMs = 0;
uint32_t channelDigest = 0;
bool channelPrivate[jinxmc::CHANNELS] = {};
bool channelUsed[jinxmc::CHANNELS] = {};
/* The whole name of a channel whose name is longer than the firmware's channel record holds (11 bytes). */
std::string channelNames[jinxmc::CHANNELS];
bool started = false;
uint32_t newNameTokens = kNewNamesBurst;
uint32_t newNameRefillMs = 0;
uint32_t advertsSeen = 0;
uint32_t newContactsSavedMs = 0;
jinxmc::ReplayGuard replay;
uint32_t seenSavedMs = 0;
/* The view runs in a task of its own and calls in here (the jinxmesh_mc_* functions) while the firmware's loop
 * runs MeshCore: whoever is in holds this. The same task may take it again: a packet handed to the firmware can
 * come back as one to send. Taken before the bus's lock, never after it. */
std::recursive_mutex mcLock;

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
    /* Over the old file in one step where the file system can do that: then the power may go at any moment and
     * either the old file or the new one is there. Where it cannot, the old one is taken away first. */
    if (FSCom.rename(temporary.c_str(), path))
        return true;
    FSCom.remove(path);
    return FSCom.rename(temporary.c_str(), path);
#else
    return false;
#endif
}

// ---------------------------------------------------------------------------------------------------------
// Settings: /prefs/mc.cfg, lines of key=value
// ---------------------------------------------------------------------------------------------------------

void defaults()
{
    mcConfig = {};
    strncpy(mcConfig.name, owner.long_name, jinxmc::NAME_LIMIT);
    ownName = true;
    /* MeshCore's setting for the USA and Canada. */
    mcConfig.radio.frequencyHz = 910525000;
    mcConfig.radio.bandwidthHz = 62500;
    mcConfig.radio.spreadingFactor = 7;
    mcConfig.radio.codingRate = 5;
    mcConfig.radio.powerDbm = 22;
    /* As MeshCore's companions: an advert through the mesh when the user asks for one. */
    mcConfig.advertSeconds = 0;
    mcConfig.sharePosition = false;
    mcConfig.pathHashSize = 1;
    mcConfig.scope[0] = '\0';
    for (std::string &name : channelNames)
        name.clear();
}

/* A region's name as MeshCore's repeaters take it: letters, digits, "-" and what lies above "A"; the "#" in
 * front is not part of it. */
bool scopeName(const std::string &value, std::string &out)
{
    out = value;
    while (!out.empty() && (out[0] == '#' || out[0] == ' '))
        out.erase(0, 1);
    if (out.size() > 30)
        return false;
    for (unsigned char c : out) {
        if (!(c == '-' || (c >= '0' && c <= '9') || c >= 'A'))
            return false;
    }
    return true;
}

bool applySetting(const std::string &key, const std::string &value)
{
    const long number = strtol(value.c_str(), nullptr, 10);
    if (key == "name") {
        ownName = value.empty();
        strncpy(mcConfig.name, ownName ? owner.long_name : value.c_str(), jinxmc::NAME_LIMIT);
        mcConfig.name[jinxmc::NAME_LIMIT] = '\0';
    } else if (key == "frequency_hz") {
        if (number < 137000000 || number > 1020000000)
            return false;
        mcConfig.radio.frequencyHz = (uint32_t)number;
    } else if (key == "bandwidth_hz") {
        if (number < 7800 || number > 500000)
            return false;
        mcConfig.radio.bandwidthHz = (uint32_t)number;
    } else if (key == "spreading_factor") {
        if (number < 5 || number > 12)
            return false;
        mcConfig.radio.spreadingFactor = (uint8_t)number;
    } else if (key == "coding_rate") {
        if (number < 5 || number > 8)
            return false;
        mcConfig.radio.codingRate = (uint8_t)number;
    } else if (key == "power_dbm") {
        if (number < -9 || number > 22)
            return false;
        mcConfig.radio.powerDbm = (int8_t)number;
    } else if (key == "advert_s") {
        if (number < 0 || (number > 0 && number < 600))
            return false;
        mcConfig.advertSeconds = (uint32_t)number;
    } else if (key == "share_position") {
        mcConfig.sharePosition = number != 0;
    } else if (key == "path_hash_size") {
        if (number < 1 || number > 3)
            return false;
        mcConfig.pathHashSize = (uint8_t)number;
    } else if (key == "scope") {
        std::string name;
        if (!scopeName(value, name))
            return false;
        strncpy(mcConfig.scope, name.c_str(), jinxmc::NAME_LIMIT);
        mcConfig.scope[jinxmc::NAME_LIMIT] = '\0';
    } else if (key.compare(0, 13, "channel_name_") == 0 && key.size() == 14 && key[13] >= '0' && key[13] < '0' + (int)jinxmc::CHANNELS) {
        if (value.size() > jinxmc::NAME_LIMIT)
            return false;
        channelNames[key[13] - '0'] = value;
    } else if (key == "settings_version") {
        // read by loadSettings()
    } else if (key == "region_chosen") {
        regionChosen = number != 0;
    } else {
        return false;
    }
    return true;
}

void loadSettings()
{
    defaults();
    regionChosen = false;
    bool sawFrequency = false, sawChoice = false, sawVersion = false;
    // made for the load only (in PSRAM on the M9), so a start on another network does not keep it
    constexpr size_t kTextSize = 1536;
    uint8_t *text = (uint8_t *)malloc(kTextSize);
    if (!text) {
        LOG_ERROR("MeshCore: no memory to read the settings, the defaults are used");
        return;
    }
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
                LOG_WARN("MeshCore: setting not taken: %s", line);
            sawFrequency = sawFrequency || key == "frequency_hz";
            sawChoice = sawChoice || key == "region_chosen";
            sawVersion = sawVersion || key == "settings_version";
        }
        line = end ? end + 1 : nullptr;
    }
    free(text);
    // settings stored before the choice was asked for were a choice
    if (sawFrequency && !sawChoice)
        regionChosen = true;
    // the old default was stored like a choice; it is not kept as one
    if (!sawVersion && mcConfig.advertSeconds == kOldDefaultAdvertSeconds)
        mcConfig.advertSeconds = 0;
}

bool saveSettings()
{
    char text[512];
    const int length =
        snprintf(text, sizeof(text),
                 "settings_version=%d\nname=%s\nfrequency_hz=%u\nbandwidth_hz=%u\nspreading_factor=%u\ncoding_rate=%u\npower_dbm=%d\n"
                 "advert_s=%u\nshare_position=%d\nregion_chosen=%d\npath_hash_size=%u\nscope=%s\n",
                 kSettingsVersion, ownName ? "" : mcConfig.name, (unsigned)mcConfig.radio.frequencyHz,
                 (unsigned)mcConfig.radio.bandwidthHz, (unsigned)mcConfig.radio.spreadingFactor, (unsigned)mcConfig.radio.codingRate,
                 (int)mcConfig.radio.powerDbm, (unsigned)mcConfig.advertSeconds, mcConfig.sharePosition ? 1 : 0, regionChosen ? 1 : 0,
                 (unsigned)mcConfig.pathHashSize, mcConfig.scope);
    if (length <= 0 || (size_t)length >= sizeof(text))
        return false;
    std::string all(text, (size_t)length);
    for (size_t i = 0; i < jinxmc::CHANNELS; i++) {
        if (!channelNames[i].empty())
            all += "channel_name_" + std::to_string(i) + "=" + channelNames[i] + "\n";
    }
    return writeFile(kConfigFile, (const uint8_t *)all.data(), all.size());
}

// ---------------------------------------------------------------------------------------------------------
// Peers: which node number stands for which contact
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

bool hasKey(const Peer &peer)
{
    for (uint8_t byte : peer.key) {
        if (byte)
            return true;
    }
    return false;
}

bool anyByte(const uint8_t *bytes, size_t length)
{
    for (size_t i = 0; i < length; i++) {
        if (bytes[i])
            return true;
    }
    return false;
}

Peer *peerByKey(const uint8_t *key)
{
    /* The all-zero key is nobody's: here it stands for "known by name only", and a message that claims to
     * come from it was not written by any of those. */
    if (!anyByte(key, jinxmc::KEY_LEN))
        return nullptr;
    for (Peer &peer : peers) {
        if (memcmp(peer.key, key, jinxmc::KEY_LEN) == 0)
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

/* Four bytes of the key, the first four unless they are taken: so the same contact has the same number on
 * every JinxMesh device, as long as nothing collides. */
uint32_t numberFor(const uint8_t *key)
{
    for (size_t offset = 0; offset + 4 <= jinxmc::KEY_LEN; offset += 4) {
        const uint32_t num = ((uint32_t)key[offset] << 24) | ((uint32_t)key[offset + 1] << 16) | ((uint32_t)key[offset + 2] << 8) |
                             key[offset + 3];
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

/* For someone known by name only: a number made from the name, the same after every restart. */
uint32_t numberForName(const char *name)
{
    uint32_t hash = 2166136261u;
    for (const char *c = name; *c; c++)
        hash = (hash ^ (uint8_t)*c) * 16777619u;
    while (!numberFree(hash))
        hash = hash * 16777619u + 1;
    return hash;
}

/* Makes room among those known by name only: the one that was silent longest goes, from the node list too. */
void thinNameOnly()
{
    size_t count = 0, oldest = peers.size();
    for (size_t i = 0; i < peers.size(); i++) {
        if (hasKey(peers[i]))
            continue;
        count++;
        if (oldest == peers.size() || peers[i].used < peers[oldest].used)
            oldest = i;
    }
    if (count < kNameOnlyMax || oldest == peers.size())
        return;
    LOG_INFO("MeshCore: \"%s\", known by name only, was silent longest and gives way", peers[oldest].name);
    nodeDB->removeNodeByNum(peers[oldest].num);
    peers.erase(peers.begin() + oldest);
}

/* True when one more name may get a node of its own now. */
bool newNameAllowed()
{
    const uint32_t now = millis();
    const uint32_t earned = (now - newNameRefillMs) / kNewNameEveryMs;
    if (earned) {
        newNameTokens = std::min(kNewNamesBurst, newNameTokens + earned);
        newNameRefillMs += earned * kNewNameEveryMs;
    }
    if (!newNameTokens)
        return false;
    newNameTokens--;
    return true;
}

Peer *addPeer(const uint8_t *key, const char *name, uint8_t type)
{
    if (!key)
        thinNameOnly();
    Peer peer = {};
    if (key) {
        memcpy(peer.key, key, sizeof(peer.key));
        peer.num = numberFor(key);
    } else {
        peer.num = numberForName(name);
    }
    strncpy(peer.name, name ? name : "", jinxmc::NAME_LIMIT);
    peer.type = type;
    peer.used = millis() / 1000 + 1;
    peers.push_back(peer);
    return &peers.back();
}

/* Whoever is known by that name on a channel; a new name gets a node of its own unless too many came up
 * lately, and then null: the caller shows the message under the one node that stands for all others. Never a
 * contact with a key, whatever its name: a channel proves no sender. */
Peer *nameOnlyPeer(const char *name)
{
    for (Peer &peer : peers) {
        if (!hasKey(peer) && strcmp(peer.name, name) == 0)
            return &peer;
    }
    if (strcmp(name, kOthersName) != 0 && !newNameAllowed())
        return nullptr;
    return addPeer(nullptr, name, jinxmc::CHAT);
}

void loadContacts()
{
    peers.clear();
#ifdef FSCom
    concurrency::LockGuard guard(spiLock);
    auto file = FSCom.open(kContactsFile, FILE_O_READ);
    if (!file)
        return;
    uint32_t header[3] = {};
    if (file.read((uint8_t *)header, sizeof(header)) == sizeof(header) && (header[0] == kContactsMagic || header[0] == kContactsMagicOld) &&
        header[1] <= kContactsMax && header[2] == sizeof(jinxmc::Contact)) {
        const bool withMarks = header[0] == kContactsMagic;
        for (uint32_t i = 0; i < header[1]; i++) {
            uint32_t num = 0;
            uint8_t marks = 0;
            jinxmc::Contact contact = {};
            if (file.read((uint8_t *)&num, 4) != 4 || (withMarks && file.read(&marks, 1) != 1) ||
                file.read((uint8_t *)&contact, sizeof(contact)) != sizeof(contact))
                break;
            contact.name[jinxmc::NAME_LIMIT] = '\0';
            /* A file that was cut or changed: a record without a key, the same key a second time, or a node
             * number that is this device's, nobody's or taken is left out. The contact is back with its next
             * advert. */
            if (!anyByte(contact.key, jinxmc::KEY_LEN) || peerByKey(contact.key) || !numberFree(num))
                continue;
            if (!jinxmc::addContact(contact))
                continue;
            Peer peer = {};
            memcpy(peer.key, contact.key, sizeof(peer.key));
            peer.num = num;
            strncpy(peer.name, contact.name, jinxmc::NAME_LIMIT);
            peer.type = contact.type;
            peer.marks = marks;
            peers.push_back(peer);
        }
    }
    file.close();
#endif
}

void saveContacts()
{
    std::vector<jinxmc::Contact> all(kContactsMax);
    const size_t count = std::min(jinxmc::contacts(all.data(), kContactsMax), kContactsMax);
    std::vector<uint8_t> data;
    data.reserve(12 + count * (5 + sizeof(jinxmc::Contact)));
    auto put = [&data](const void *bytes, size_t length) {
        data.insert(data.end(), (const uint8_t *)bytes, (const uint8_t *)bytes + length);
    };
    uint32_t header[3] = {kContactsMagic, 0, (uint32_t)sizeof(jinxmc::Contact)};
    put(header, sizeof(header));
    uint32_t stored = 0;
    for (size_t i = 0; i < count; i++) {
        const Peer *peer = peerByKey(all[i].key);
        if (!peer)
            continue;
        put(&peer->num, 4);
        put(&peer->marks, 1);
        put(&all[i], sizeof(jinxmc::Contact));
        stored++;
    }
    memcpy(data.data() + 4, &stored, 4);
    if (writeFile(kContactsFile, data.data(), data.size()))
        contactsDirty = contactsNew = false;
    contactsSavedMs = millis();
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
        char hex[9];
        hexOf(peer.key, 4, hex);
        snprintf(user.long_name, sizeof(user.long_name), "<%s>", hex);
    }
    shortNameOf(peer.name[0] ? peer.name : user.long_name, user.short_name);
    user.hw_model = meshtastic_HardwareModel_PRIVATE_HW;
    /* A repeater and a room server are infrastructure; the view marks routers as such. */
    user.role = peer.type == jinxmc::REPEATER || peer.type == jinxmc::ROOM ? meshtastic_Config_DeviceConfig_Role_ROUTER
                                                                            : meshtastic_Config_DeviceConfig_Role_CLIENT;
    if (hasKey(peer)) {
        /* What the view takes as "can be written to privately": every MeshCore contact can. */
        user.public_key.size = 32;
        memcpy(user.public_key.bytes, peer.key, 32);
    }
}

uint32_t nowSeconds()
{
    return getValidTime(RTCQualityDevice);
}

/* Puts the peer into the node list and hands the view its node information, as if heard from it. */
void tellPeer(Peer &peer, uint8_t hops)
{
    meshtastic_User user;
    userOf(peer, user);
    nodeDB->updateUser(peer.num, user, 0, hasKey(peer));

    meshtastic_MeshPacket *p = packetPool.allocZeroed();
    if (!p)
        return;
    p->from = peer.num;
    p->to = NODENUM_BROADCAST;
    p->id = generatePacketId();
    // the view takes the hops as what is left of what it started with; one more on both sides, so that
    // "none" (heard directly) is not taken for "not known"
    p->hop_start = hops == 0xFF ? 0 : hops + 1;
    p->hop_limit = hops == 0xFF ? 0 : 1;
    p->rx_time = nowSeconds();
    p->which_payload_variant = meshtastic_MeshPacket_decoded_tag;
    p->decoded.portnum = meshtastic_PortNum_NODEINFO_APP;
    p->decoded.payload.size =
        pb_encode_to_bytes(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), &meshtastic_User_msg, &user);
    nodeDB->updateFrom(*p);  // when it was last heard
    service->sendToPhone(p); // takes it
    peer.told = millis() / 1000 + 1;
}

void tellPosition(Peer &peer, int32_t latitudeE6, int32_t longitudeE6)
{
    peer.latitudeE6 = latitudeE6;
    peer.longitudeE6 = longitudeE6;
    meshtastic_Position position = meshtastic_Position_init_default;
    position.has_latitude_i = position.has_longitude_i = true;
    position.latitude_i = latitudeE6 * 10;
    position.longitude_i = longitudeE6 * 10;
    position.time = nowSeconds();
    position.timestamp = position.time;
    position.location_source = meshtastic_Position_LocSource_LOC_EXTERNAL;
    position.precision_bits = 32;
    nodeDB->updatePosition(peer.num, position, RX_SRC_RADIO);

    meshtastic_MeshPacket *p = packetPool.allocZeroed();
    if (!p)
        return;
    p->from = peer.num;
    p->to = NODENUM_BROADCAST;
    p->id = generatePacketId();
    p->rx_time = nowSeconds();
    p->which_payload_variant = meshtastic_MeshPacket_decoded_tag;
    p->decoded.portnum = meshtastic_PortNum_POSITION_APP;
    p->decoded.payload.size =
        pb_encode_to_bytes(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), &meshtastic_Position_msg, &position);
    service->sendToPhone(p); // takes it
}

/* The contacts that do not give way when the list is full and someone new is heard: the view's favorites and
 * everyone there is a conversation with. MeshCore keeps what has its "favourite" mark. */
void syncKept()
{
    for (const Peer &peer : peers) {
        if (!hasKey(peer))
            continue;
        const meshtastic_NodeInfoLite *node = nodeDB->getMeshNode(peer.num);
        jinxmc::keepContact(peer.key, (peer.marks & kMarkTalked) || (node && nodeInfoLiteIsFavorite(node)));
    }
}

void mark(Peer &peer, uint8_t what)
{
    if ((peer.marks & what) == what)
        return;
    peer.marks |= what;
    contactsDirty = true;
    if (what & kMarkTalked)
        jinxmc::keepContact(peer.key, true);
}

// ---------------------------------------------------------------------------------------------------------
// Channels: the firmware's eight slots, each with MeshCore's key made from the slot's
// ---------------------------------------------------------------------------------------------------------

/* The name of a channel: the whole one when the firmware's record holds only its start (the view cuts a long
 * name at a character, at 11 bytes or a few less, and gives the whole of it to channel_name_<slot>). */
std::string channelName(uint8_t index, const char *recorded)
{
    const std::string start = recorded;
    const std::string &whole = channelNames[index];
    if (start.size() >= 8 && whole.size() > start.size() && whole.compare(0, start.size(), start) == 0)
        return whole;
    return start;
}

/*
 * A slot with a key of its own (16 or 32 bytes) is a MeshCore channel with that key: private. The first slot
 * without one is MeshCore's public channel. Any other slot without one is the "hashtag" channel of its name:
 * a key made from the name, which anyone who knows the name has.
 */
void channelOf(uint8_t index, jinxmc::Channel &out, bool &isPrivate)
{
    out = {};
    isPrivate = false;
    const meshtastic_Channel &channel = channels.getByIndex(index);
    if (channel.role == meshtastic_Channel_Role_DISABLED)
        return;
    out.used = true;
    const meshtastic_ChannelSettings &settings = channel.settings;
    if (settings.psk.size == 16 || settings.psk.size == 32) {
        /* MeshCore's own programs share keys of 16 bytes and take no others: one of 32 works between devices
         * with this firmware only. */
        memcpy(out.secret, settings.psk.bytes, settings.psk.size);
        out.secretLen = (uint8_t)settings.psk.size;
        isPrivate = true;
        return;
    }
    out.secretLen = 16;
    std::string name = channelName(index, settings.name);
    if (channel.role == meshtastic_Channel_Role_PRIMARY && (name.empty() || name[0] != '#')) {
        memcpy(out.secret, kPublicKey, 16);
        return;
    }
    if (name.empty())
        name = "channel" + std::to_string(index);
    if (name[0] != '#')
        name = "#" + name;
    /* The name as it was typed: MeshCore's own programs hash it unchanged, so "#Vermont" and "#vermont" are
     * two channels there and here. */
    uint8_t hash[32];
    SHA256 sha;
    sha.update(name.data(), name.size());
    sha.finalize(hash, sizeof(hash));
    memcpy(out.secret, hash, 16);
}

void syncChannels(bool force)
{
    uint32_t digest = 2166136261u;
    jinxmc::Channel made[jinxmc::CHANNELS];
    bool isPrivate[jinxmc::CHANNELS];
    for (uint8_t i = 0; i < jinxmc::CHANNELS; i++) {
        channelOf(i, made[i], isPrivate[i]);
        digest = (digest ^ (made[i].used ? 1u : 0u)) * 16777619u;
        for (uint8_t byte : made[i].secret)
            digest = (digest ^ byte) * 16777619u;
    }
    if (!force && digest == channelDigest)
        return;
    channelDigest = digest;
    for (uint8_t i = 0; i < jinxmc::CHANNELS; i++) {
        jinxmc::setChannel(i, made[i]);
        channelPrivate[i] = isPrivate[i];
        channelUsed[i] = made[i].used;
    }
}

// ---------------------------------------------------------------------------------------------------------
// What MeshCore reports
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

void onContact(const jinxmc::Contact &contact, bool isNew, uint8_t hops)
{
    Peer *peer = peerByKey(contact.key);
    bool changed = false;
    if (!peer) {
        /* A node of its own, also when someone was heard on a channel under the same name or the same start of
         * a key: what came on a channel proves no sender and stays with the one known by name only. */
        peer = addPeer(contact.key, contact.name, contact.type);
        changed = true;
        contactsNew = true;
        char hex[17];
        hexOf(contact.key, 8, hex);
        LOG_INFO("MeshCore: new contact <%s> \"%s\" is node 0x%08x, type %u, %u hops", hex, contact.name, (unsigned)peer->num,
                 (unsigned)contact.type, (unsigned)hops);
    } else if (strcmp(peer->name, contact.name) != 0 || peer->type != contact.type) {
        strncpy(peer->name, contact.name, jinxmc::NAME_LIMIT);
        peer->name[jinxmc::NAME_LIMIT] = '\0';
        peer->type = contact.type;
        changed = true;
    }
    (void)isNew;
    contactsDirty = true;
    const uint32_t uptime = millis() / 1000 + 1;
    const bool hasPosition = contact.latitudeE6 || contact.longitudeE6;
    if (changed || peer->told == 0 || uptime - peer->told > kRetellSeconds || !nodeDB->getMeshNode(peer->num)) {
        tellPeer(*peer, hops);
        if (hasPosition)
            tellPosition(*peer, contact.latitudeE6, contact.longitudeE6);
    } else if (hasPosition && (contact.latitudeE6 != peer->latitudeE6 || contact.longitudeE6 != peer->longitudeE6)) {
        /* Adverts repeat and are not told each time, but a contact that moved is shown where it is now. */
        tellPosition(*peer, contact.latitudeE6, contact.longitudeE6);
    }
}

void onForgotten(const uint8_t key[jinxmc::KEY_LEN])
{
    for (size_t i = 0; i < peers.size(); i++) {
        if (memcmp(peers[i].key, key, jinxmc::KEY_LEN) == 0) {
            peers.erase(peers.begin() + i);
            break;
        }
    }
    contactsDirty = true;
}

/* Hands the firmware a packet as if it had come over the radio. */
void deliver(uint32_t from, uint32_t to, uint8_t channel, meshtastic_PortNum port, const uint8_t *payload, size_t length, uint8_t hops,
             bool endToEnd, uint32_t id)
{
    meshtastic_MeshPacket *p = packetPool.allocZeroed();
    if (!p)
        return;
    p->from = from;
    p->to = to;
    p->id = id ? id : generatePacketId();
    p->channel = channel;
    // the view takes the hops as what is left of what it started with; one more on both sides, so that
    // "none" (heard directly) is not taken for "not known"
    p->hop_start = hops == 0xFF ? 0 : hops + 1;
    p->hop_limit = hops == 0xFF ? 0 : 1;
    p->want_ack = false;
    p->pki_encrypted = endToEnd; // to this device's key alone: what the view's lock stands for
    p->rx_time = nowSeconds();
    p->which_payload_variant = meshtastic_MeshPacket_decoded_tag;
    p->decoded.portnum = port;
    if (length > sizeof(p->decoded.payload.bytes))
        length = sizeof(p->decoded.payload.bytes);
    memcpy(p->decoded.payload.bytes, payload, length);
    p->decoded.payload.size = (pb_size_t)length;
    MeshModule::callModules(*p, RX_SRC_RADIO);
    packetPool.release(p);
}

/* True when this message of that sender was shown within the last minutes: a sender that saw no answer sends
 * the same message again, under the same time of its own clock. */
bool shownBefore(uint32_t from, uint32_t senderTime, const char *text)
{
    uint32_t hash = 2166136261u;
    for (const char *c = text; *c; c++)
        hash = (hash ^ (uint8_t)*c) * 16777619u;
    const uint32_t uptime = millis() / 1000 + 1;
    for (const Shown &one : shown) {
        if (one.at && uptime - one.at <= kShownSeconds && one.from == from && one.senderTime == senderTime && one.textHash == hash)
            return true;
    }
    shown[shownNext] = {from, senderTime, hash, uptime};
    shownNext = (shownNext + 1) % kShownMax;
    return false;
}

/* What the ring of accepted ones holds for a message ('M') or a datagram ('D'): a hash over the sender's key,
 * its time and what it sent. */
void seenHash(uint8_t kind, const uint8_t *key, uint32_t senderTime, const uint8_t *a, size_t aLength, const uint8_t *b,
              size_t bLength, uint8_t out[jinxmc::ReplayGuard::HASH_LEN])
{
    SHA256 sha;
    sha.update(&kind, 1);
    sha.update(key, jinxmc::KEY_LEN);
    const uint8_t time[4] = {(uint8_t)senderTime, (uint8_t)(senderTime >> 8), (uint8_t)(senderTime >> 16), (uint8_t)(senderTime >> 24)};
    sha.update(time, sizeof(time));
    const uint8_t lengths[2] = {(uint8_t)aLength, (uint8_t)bLength};
    sha.update(lengths, sizeof(lengths));
    if (aLength)
        sha.update(a, aLength);
    if (bLength)
        sha.update(b, bLength);
    sha.finalize(out, jinxmc::ReplayGuard::HASH_LEN);
    jinxmc::ReplayGuard::fixHash(out);
}

void saveSeen()
{
    if (replay.ready() && writeFile(kSeenFile, replay.image(), jinxmc::ReplayGuard::imageSize()))
        replay.clean();
    seenSavedMs = millis();
}

void onMessage(const uint8_t from[jinxmc::KEY_LEN], const char *text, uint32_t senderTime, uint8_t hops, const uint8_t *author)
{
    if (!anyByte(from, jinxmc::KEY_LEN))
        return;
    Peer *peer = peerByKey(from);
    if (!peer)
        peer = addPeer(from, "", jinxmc::CHAT);
    if (shownBefore(peer->num, senderTime, text))
        return;
    /* One that was accepted before, also long ago or before a restart: MeshCore answers it as before (the
     * sender may have missed the answer), it is not shown again. One dated more than a week before the latest
     * from this sender is shown with its date: a recording sent again looks old. */
    uint8_t hash[jinxmc::ReplayGuard::HASH_LEN];
    seenHash('M', from, senderTime, author, author ? 4 : 0, (const uint8_t *)text, strlen(text), hash);
    if (replay.seen(hash))
        return;
    const bool dated = replay.dated(from, senderTime);
    replay.accept(from, senderTime, hash, jinx_mc_time());
    if (hops == 0xFF) {
        /* It came along a known path: as many hops as the path back has. */
        jinxmc::Contact contact;
        if (jinxmc::contact(from, contact) && contact.pathLen != jinxmc::PATH_UNKNOWN)
            hops = contact.pathLen & 63;
    }
    if (peer->told == 0 || !nodeDB->getMeshNode(peer->num))
        tellPeer(*peer, hops);
    mark(*peer, kMarkTalked);
    std::string shownText = text;
    if (author) {
        /* A room server passed it on: who wrote it goes in front, by name when the key's start is a contact's. */
        char hex[9];
        hexOf(author, 4, hex);
        std::string who = std::string("<") + hex + ">";
        for (const Peer &one : peers) {
            if (hasKey(one) && memcmp(one.key, author, 4) == 0 && one.name[0])
                who = one.name;
        }
        shownText = who + ": " + shownText;
    }
    if (dated) {
        char prefix[40];
        jinxmc::ReplayGuard::datedPrefix(senderTime, prefix, sizeof(prefix));
        shownText = prefix + shownText;
    }
    const uint32_t num = peer->num; // the list of peers may have moved
    deliver(num, nodeDB->getNodeNum(), 0, meshtastic_PortNum_TEXT_MESSAGE_APP, (const uint8_t *)shownText.data(), shownText.size(), hops,
            true, 0);
}

/* "name: text": the name is all there is to say who wrote it, and it proves nothing. So the text is shown under
 * the one known by that name on channels, never under a contact with a key of the same name (the view tells
 * them apart: one known by name only has no key). */
void onChannelMessage(uint8_t channel, const char *text, uint32_t, uint8_t hops)
{
    const char *colon = strstr(text, ": ");
    std::string name = colon ? std::string(text, colon - text) : std::string("?");
    const char *body = colon ? colon + 2 : text;
    if (name.size() > jinxmc::NAME_LIMIT) {
        /* Cut at a character, not inside one (MeshCore checked the text as UTF-8). */
        size_t cut = jinxmc::NAME_LIMIT;
        while (cut > 0 && ((unsigned char)name[cut] & 0xC0) == 0x80)
            cut--;
        name.resize(cut);
    }
    if (name.empty())
        name = "?";
    /* Someone else may use the name this device has: its own messages do not come back here, MeshCore
     * drops what it sent itself. */
    std::string shownText = body;
    Peer *peer = nameOnlyPeer(name.c_str());
    if (!peer) {
        /* Too many new names at once: nothing is lost, but the name is in the text and not a node. */
        peer = nameOnlyPeer(kOthersName);
        shownText = name + ": " + shownText;
    }
    if (!peer)
        return;
    peer->used = millis() / 1000 + 1;
    if (peer->told == 0 || !nodeDB->getMeshNode(peer->num))
        tellPeer(*peer, hops);
    deliver(peer->num, NODENUM_BROADCAST, channel, meshtastic_PortNum_TEXT_MESSAGE_APP, (const uint8_t *)shownText.data(), shownText.size(),
            hops, false, 0);
}

bool datagramPort(meshtastic_PortNum port);

void onChannelData(uint8_t channel, const uint8_t *data, size_t length, uint8_t hops)
{
    if (length <= kChannelHeader || !channelPrivate[channel])
        return;
    /* Only the ports this firmware sends datagrams on: who sent it is not proven, and nothing that claims
     * another port (admin, node information, routing) is to reach the firmware's modules under someone's name. */
    const meshtastic_PortNum port = (meshtastic_PortNum)(data[4] | (data[5] << 8));
    if (!datagramPort(port))
        return;
    jinxmc::Status status = {};
    jinxmc::status(status);
    if (memcmp(status.key, data, 4) == 0)
        return; // claims to be this device
    /* Who: four bytes of a key, which anyone with the channel's key can claim. So the sender is a "Member"
     * known by them alone, kept like those known by name only, and never the contact whose key starts so:
     * what it carries (a waypoint, a team position) is not shown as coming from that contact, and the contact
     * is not taken to run this firmware because of it. */
    char member[jinxmc::NAME_LIMIT + 1];
    char hex[9];
    hexOf(data, 4, hex);
    snprintf(member, sizeof(member), "%s%s", kMemberPrefix, hex);
    Peer *sender = nameOnlyPeer(member);
    if (!sender)
        return; // too many new ones at once
    sender->used = millis() / 1000 + 1;
    if (sender->told == 0 || !nodeDB->getMeshNode(sender->num))
        tellPeer(*sender, hops);
    const uint32_t from = sender->num;
    uint32_t id;
    memcpy(&id, data + 6, 4);
    deliver(from, NODENUM_BROADCAST, channel, port, data + kChannelHeader, length - kChannelHeader, hops, false, id);
}

void onData(const uint8_t from[jinxmc::KEY_LEN], const uint8_t *data, size_t length, uint32_t senderTime, uint8_t hops)
{
    Peer *peer = peerByKey(from);
    if (!peer || length <= kDirectHeader)
        return;
    mark(*peer, kMarkJinx);
    /* Only the ports this firmware sends datagrams on: any contact can send one, and no other port is to reach
     * the firmware's modules this way. */
    const meshtastic_PortNum port = (meshtastic_PortNum)(data[0] | (data[1] << 8));
    if (!datagramPort(port))
        return;
    /* One that was handed on before, also long ago or before a restart: it was answered, it is not handed on
     * again. */
    uint8_t hash[jinxmc::ReplayGuard::HASH_LEN];
    seenHash('D', from, senderTime, nullptr, 0, data, length, hash);
    if (replay.seen(hash))
        return;
    replay.accept(from, senderTime, hash, jinx_mc_time());
    deliver(peer->num, nodeDB->getNodeNum(), 0, port, data + kDirectHeader, length - kDirectHeader, hops, true, 0);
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

void onDelivery(uint32_t id, jinxmc::Delivery state, const char *reason)
{
    if (!id)
        return;
    InFlight *flight = nullptr;
    for (InFlight &one : inFlight) {
        if (one.id == id)
            flight = &one;
    }
    if (!flight)
        return;
    switch (state) {
    case jinxmc::SENT:
        /* From this device itself: "it went out". Once, however many parts there are. */
        if (!flight->sentTold)
            routingToView(nodeDB->getNodeNum(), id, meshtastic_Routing_Error_NONE);
        flight->sentTold = true;
        break;
    case jinxmc::DELIVERED:
        /* Delivered is all parts confirmed. A part may be confirmed after it was given up: an answer that
         * took long still counts. */
        if (flight->parts)
            flight->parts--;
        if (flight->parts == 0) {
            if (flight->datagram) {
                if (Peer *peer = peerByNum(flight->to))
                    mark(*peer, kMarkJinx);
            }
            LOG_INFO("MeshCore: message 0x%08x delivered%s", (unsigned)id, flight->failedTold ? ", late" : "");
            routingToView(flight->to, id, meshtastic_Routing_Error_NONE);
        }
        break;
    case jinxmc::FAILED:
        LOG_WARN("MeshCore: message 0x%08x failed: %s", (unsigned)id, reason ? reason : "");
        if (!flight->failedTold)
            routingToView(nodeDB->getNodeNum(), id, meshtastic_Routing_Error_MAX_RETRANSMIT);
        flight->failedTold = true;
        break;
    }
}

// ---------------------------------------------------------------------------------------------------------
// The thread
// ---------------------------------------------------------------------------------------------------------

/* The time MeshCore goes by is kept: after a restart without the time of day the clock goes on from here, so
 * that an advert never carries an older time than the last one did (others would take it for a replay). */
void saveClock()
{
    const uint32_t now = jinx_mc_time();
    if (now > storedClock) {
        storedClock = now;
        writeFile(kClockFile, (const uint8_t *)&now, sizeof(now));
    }
    clockSavedMs = millis();
}

bool startMeshCore()
{
    loadSettings();
    loadContacts();
    if (replay.begin()) {
        const size_t got = readFile(kSeenFile, replay.buffer(), jinxmc::ReplayGuard::imageSize());
        if (got && !replay.load(replay.image(), got))
            LOG_WARN("MeshCore: %s is not of this version or cut, it starts empty", kSeenFile);
    } else {
        LOG_ERROR("MeshCore: no memory for the list of messages accepted; only the last few are told from repeats");
    }
    uint32_t clock = 0;
    if (readFile(kClockFile, (uint8_t *)&clock, sizeof(clock)) == sizeof(clock))
        storedClock = clock;

    uint8_t key[jinxmc::IDENTITY_LEN];
    const bool have = readFile(kIdentityFile, key, sizeof(key)) == sizeof(key);
    uint8_t inUse[jinxmc::IDENTITY_LEN];
    bool created = false;
#ifdef BUILD_EPOCH
    /* Without anything kept (a first start without GPS): not before this firmware was built. */
    if (storedClock < (uint32_t)BUILD_EPOCH)
        storedClock = (uint32_t)BUILD_EPOCH;
#endif
    jinxmc::Events events = {onContact, onForgotten, onMessage, onChannelMessage, onChannelData, onData, onDelivery, onLog};
    jinxmc::holdRadio(!regionChosen);
    if (!regionChosen)
        LOG_WARN("MeshCore: no region chosen yet, the radio stays off until one is");
    const bool ok = jinxmc::start(mcConfig, events, have ? key : nullptr, inUse, &created);
    if (ok && (created || !have)) {
        /* Never over an identity that is there after all (the read a moment ago failed, the file did not):
         * the new one is for this start only. */
        if (readFile(kIdentityFile, key, sizeof(key)) == sizeof(key))
            LOG_ERROR("MeshCore: the kept identity was not read at first and is not replaced; it is in use from the next start");
        else if (!writeFile(kIdentityFile, inUse, sizeof(inUse)))
            LOG_ERROR("MeshCore: the new identity could not be stored; the device will be someone else at the next start");
    }
    memset(key, 0, sizeof(key));
    memset(inUse, 0, sizeof(inUse));
    if (!ok) {
        LOG_ERROR("MeshCore: not started");
        return false;
    }
    syncChannels(true);
    syncKept();
    /* The contacts that were kept are nodes again. */
    for (Peer &peer : peers) {
        if (!nodeDB->getMeshNode(peer.num))
            tellPeer(peer, 0xFF);
    }
    jinxmc::Status status = {};
    jinxmc::status(status);
    char hex[17];
    hexOf(status.key, 8, hex);
    LOG_INFO("MeshCore: started as \"%s\", key <%s...>, %u contacts, radio %s, %.3f MHz, %.1f kHz, SF%u, 4/%u", mcConfig.name, hex,
             (unsigned)peers.size(), status.radioOnline ? "on" : "not answering", mcConfig.radio.frequencyHz / 1e6,
             mcConfig.radio.bandwidthHz / 1e3, (unsigned)mcConfig.radio.spreadingFactor, (unsigned)mcConfig.radio.codingRate);
    return true;
}

class McThread : public concurrency::OSThread
{
  public:
    McThread() : concurrency::OSThread("MeshCore")
    {
        rebootObserver.observe(&notifyReboot);
        sleepObserver.observe(&notifyDeepSleep);
    }

  protected:
    /* Before the power goes: the clock and the contacts as they are now. */
    int beforeStop(void *)
    {
        std::lock_guard<std::recursive_mutex> guard(mcLock);
        if (started && jinxmc::running()) {
            saveClock();
            if (contactsDirty || jinxmc::contactsChanged())
                saveContacts();
            if (replay.dirty())
                saveSeen();
        }
        return 0;
    }
    CallbackObserver<McThread, void *> rebootObserver = CallbackObserver<McThread, void *>(this, &McThread::beforeStop);
    CallbackObserver<McThread, void *> sleepObserver = CallbackObserver<McThread, void *>(this, &McThread::beforeStop);

    int32_t runOnce() override
    {
        std::lock_guard<std::recursive_mutex> guard(mcLock);
        if (!started) {
            started = true;
            if (!startMeshCore())
                return disable();
            contactsSavedMs = clockSavedMs = channelCheckedMs = seenSavedMs = millis();
            newContactsSavedMs = contactsSavedMs - kContactsSaveMs - 1;
        }
        jinxmc::loop();
        const uint32_t now = millis();
        if (now - channelCheckedMs > kChannelCheckMs) {
            channelCheckedMs = now;
            syncChannels(false);
            /* The name follows the device's long name unless one was set for MeshCore. */
            if (ownName && strncmp(mcConfig.name, owner.long_name, jinxmc::NAME_LIMIT) != 0) {
                strncpy(mcConfig.name, owner.long_name, jinxmc::NAME_LIMIT);
                mcConfig.name[jinxmc::NAME_LIMIT] = '\0';
                jinxmc::setName(mcConfig.name);
            }
            syncKept();
            if (jinxmc::contactsChanged())
                contactsDirty = true;
            /* An advert went out: its time is the one no later advert may be older than. */
            jinxmc::Status status = {};
            jinxmc::status(status);
            if (status.advertsSent != advertsSeen) {
                advertsSeen = status.advertsSent;
                saveClock();
            }
        }
        /* A new contact is stored soon, but while new ones keep coming (a flood of adverts) once a minute at most. */
        const bool soon = contactsNew && now - newContactsSavedMs > kContactsSaveMs;
        if (contactsDirty && now - contactsSavedMs > (soon ? kNewContactSaveMs : kContactsSaveMs)) {
            const bool wasNew = contactsNew;
            saveContacts();
            if (wasNew)
                newContactsSavedMs = millis();
        }
        if (replay.dirty() && now - seenSavedMs > kSeenSaveMs)
            saveSeen();
        if (now - clockSavedMs > kClockSaveMs)
            saveClock();
        return 20;
    }
};

McThread *mcThread = nullptr;

/* Where to cut a text of UTF-8 so that no character is split: at most `limit` bytes. */
size_t cutAt(const char *text, size_t length, size_t limit)
{
    if (length <= limit)
        return length;
    size_t cut = limit;
    while (cut > 0 && ((unsigned char)text[cut] & 0xC0) == 0x80)
        cut--;
    /* After a space or a line break when one is near, and never beyond the limit: the byte at `cut` is the
     * first of the next part, so the look is at the bytes before it. */
    for (size_t back = cut; back > limit - limit / 4; back--) {
        if (text[back - 1] == ' ' || text[back - 1] == '\n')
            return back;
    }
    return cut ? cut : limit;
}

/* The ports that go out as datagrams: what the view and its apps send besides text. Positions, telemetry and
 * node information do not: MeshCore has adverts for who and where, and its air is not to be filled. */
bool datagramPort(meshtastic_PortNum port)
{
    switch (port) {
    case meshtastic_PortNum_ATAK_PLUGIN:
    case meshtastic_PortNum_ATAK_PLUGIN_V2:
    case meshtastic_PortNum_ATAK_FORWARDER:
    case meshtastic_PortNum_WAYPOINT_APP:
    case meshtastic_PortNum_PRIVATE_APP:
        return true;
    default:
        return false;
    }
}

} // namespace

void jinxBackendSetup()
{
    /* Meshtastic's region decides nothing here (the radio settings are MeshCore's own), but without one the
     * firmware keeps the GPS off and the view asks for it. */
#ifndef JINX_UNIFIED
    // (not in the Unified Edition: Meshtastic's settings are shared there, and a region set here would be saved
    // into them; the view and the firmware leave Meshtastic's region aside while a backend runs instead)
    if (config.lora.region == meshtastic_Config_LoRaConfig_RegionCode_UNSET)
        config.lora.region = meshtastic_Config_LoRaConfig_RegionCode_US;
#endif
    if (!mcThread)
        mcThread = new McThread();
}

uint8_t jinxBackendQueueFree()
{
    std::lock_guard<std::recursive_mutex> guard(mcLock);
    jinxmc::Status status = {};
    jinxmc::status(status);
    return status.queued >= 8 ? 0 : (uint8_t)(8 - status.queued);
}

bool jinxBackendRouterSend(const meshtastic_MeshPacket *p, bool fromUser)
{
    if (p->which_payload_variant != meshtastic_MeshPacket_decoded_tag)
        return true;
    std::lock_guard<std::recursive_mutex> guard(mcLock);
    if (!jinxmc::running())
        return !fromUser;
    const meshtastic_PortNum port = p->decoded.portnum;
    const bool text = port == meshtastic_PortNum_TEXT_MESSAGE_APP;
    const uint8_t *payload = p->decoded.payload.bytes;
    const size_t length = p->decoded.payload.size;

    if (isBroadcast(p->to)) {
        const uint8_t channel = p->channel < jinxmc::CHANNELS ? p->channel : 0;
        if (!channelUsed[channel])
            return !fromUser;
        if (text) {
            /* "name: text" has to fit one message; a longer text goes as several. */
            const size_t room = jinxmc::TEXT_MAX - strlen(mcConfig.name) - 2;
            size_t offset = 0;
            bool ok = length > 0;
            while (ok && offset < length) {
                const size_t take = cutAt((const char *)payload + offset, length - offset, room);
                const std::string part((const char *)payload + offset, take);
                ok = jinxmc::sendChannelText(channel, part.c_str());
                offset += take;
            }
            if (ok && fromUser)
                routingToView(nodeDB->getNodeNum(), p->id, meshtastic_Routing_Error_NONE);
            return ok || !fromUser;
        }
        /* A datagram, on a channel with a key of its own only: the public channel and the ones anyone can
         * make from a name are other people's air. */
        if (!datagramPort(port) || !channelPrivate[channel] || length + kChannelHeader > jinxmc::DATA_MAX)
            return !(fromUser && p->want_ack);
        jinxmc::Status status = {};
        jinxmc::status(status);
        uint8_t data[jinxmc::DATA_MAX];
        memcpy(data, status.key, 4);
        data[4] = (uint8_t)port;
        data[5] = (uint8_t)((uint32_t)port >> 8);
        memcpy(data + 6, &p->id, 4);
        memcpy(data + kChannelHeader, payload, length);
        return jinxmc::sendChannelData(channel, data, length + kChannelHeader) || !fromUser;
    }

    Peer *peer = peerByNum(p->to);
    if (!peer || !hasKey(*peer)) {
        /* Someone known by name only, from a channel: there is no key to write to. */
        return !(fromUser && (text || p->want_ack));
    }
    if (peer->type != jinxmc::CHAT) {
        /* A repeater, a room server and a sensor read only what comes from someone who logged in, which this
         * firmware cannot do yet: nothing goes on the air, and the view is told why. */
        if (fromUser && (text || p->want_ack))
            routingToView(nodeDB->getNodeNum(), p->id, meshtastic_Routing_Error_NOT_AUTHORIZED);
        return true;
    }
    uint8_t parts = 1;
    if (text) {
        /* All parts or none: a text of which only the start can be queued is not started. */
        size_t count = 0;
        for (size_t offset = 0; offset < length; count++)
            offset += cutAt((const char *)payload + offset, length - offset, jinxmc::TEXT_MAX);
        if (count == 0 || count > jinxBackendQueueFree())
            return false;
        parts = (uint8_t)count;
        size_t offset = 0;
        while (offset < length) {
            const size_t take = cutAt((const char *)payload + offset, length - offset, jinxmc::TEXT_MAX);
            const std::string part((const char *)payload + offset, take);
            if (!jinxmc::sendText(peer->key, part.c_str(), p->id))
                return false;
            offset += take;
        }
    } else {
        if (!datagramPort(port) || length + kDirectHeader > jinxmc::DATA_MAX)
            return !(fromUser && p->want_ack);
        uint8_t data[jinxmc::DATA_MAX];
        data[0] = (uint8_t)port;
        data[1] = (uint8_t)((uint32_t)port >> 8);
        memcpy(data + kDirectHeader, payload, length);
        /* Only this firmware understands a datagram. To a contact that is not known to run it, it is tried
         * once: an answer says that it does, silence costs one packet and not three with a flood at the end. */
        if (!jinxmc::sendData(peer->key, data, length + kDirectHeader, p->id, !(peer->marks & kMarkJinx)))
            return false;
    }
    if (text)
        mark(*peer, kMarkTalked);
    if (inFlight.size() >= 16)
        inFlight.erase(inFlight.begin());
    inFlight.push_back({p->id, p->to, parts, !text, false, false});
    return true;
}

// ---------------------------------------------------------------------------------------------------------
// What the MeshCore side asks of the firmware (McPort.h)
// ---------------------------------------------------------------------------------------------------------

extern "C" uint32_t jinx_mc_time(void)
{
    static int64_t offset = 0;
    static bool estimated = false;
    const int64_t up = (int64_t)(millis() / 1000);
    /* Until the time of day is known: on from the last time that was kept (or from when the firmware was built). */
    if (!estimated && storedClock) {
        if ((int64_t)storedClock - up > offset)
            offset = (int64_t)storedClock - up;
        estimated = true;
    }
    const uint32_t valid = getValidTime(RTCQualityDevice);
    if (valid) {
        const int64_t wanted = (int64_t)valid - up;
        /* Forward only, as MeshCore's own clocks are set, and not for the second's worth of jitter the
         * firmware's clock has. */
        if (wanted - offset > 2)
            offset = wanted;
    }
    return (uint32_t)(up + offset);
}

extern "C" bool jinx_mc_own_position(int32_t *latitude_e7, int32_t *longitude_e7)
{
    if (!localPosition.has_latitude_i || !localPosition.has_longitude_i || (localPosition.latitude_i == 0 && localPosition.longitude_i == 0))
        return false;
    *latitude_e7 = localPosition.latitude_i;
    *longitude_e7 = localPosition.longitude_i;
    return true;
}

extern "C" bool jinx_mc_random(uint8_t *out, size_t length)
{
    return HardwareRNG::fill(out, length);
}

// ---------------------------------------------------------------------------------------------------------
// For the view
// ---------------------------------------------------------------------------------------------------------

extern "C" int jinxmesh_mc_status(jinxmesh_mc_status_t *out)
{
    if (!out)
        return 0;
    std::lock_guard<std::recursive_mutex> guard(mcLock);
    memset(out, 0, sizeof(*out));
    jinxmc::Status status = {};
    jinxmc::status(status);
    out->running = status.running;
    out->radio_online = status.radioOnline;
    out->radio_heard = status.radioHeard;
    if (status.running)
        hexOf(status.key, jinxmc::KEY_LEN, out->key);
    strncpy(out->name, mcConfig.name, sizeof(out->name) - 1);
    out->frequency_hz = mcConfig.radio.frequencyHz;
    out->bandwidth_hz = mcConfig.radio.bandwidthHz;
    out->spreading_factor = mcConfig.radio.spreadingFactor;
    out->coding_rate = mcConfig.radio.codingRate;
    out->power_dbm = mcConfig.radio.powerDbm;
    out->contacts = status.contacts;
    out->adverts_sent = status.advertsSent;
    out->adverts_received = status.advertsReceived;
    out->sent = status.sent;
    out->delivered = status.delivered;
    out->failed = status.failed;
    out->received = status.received;
    out->rx = status.rx;
    out->tx = status.tx;
    out->crc_errors = status.crcErrors;
    out->rssi = status.rssi;
    out->snr = status.snr;
    out->queued = status.queued;
    out->advert_s = mcConfig.advertSeconds;
    out->share_position = mcConfig.sharePosition;
    out->airtime_ms = status.airtimeMs;
    out->region_chosen = regionChosen;
    out->path_hash_size = mcConfig.pathHashSize;
    strncpy(out->scope, mcConfig.scope, sizeof(out->scope) - 1);
    return 1;
}

extern "C" int jinxmesh_mc_channel_name(uint8_t index, char name[33])
{
    if (index >= jinxmc::CHANNELS || !name)
        return 0;
    std::lock_guard<std::recursive_mutex> guard(mcLock);
    const meshtastic_Channel &channel = channels.getByIndex(index);
    if (channel.role == meshtastic_Channel_Role_DISABLED)
        return 0;
    const std::string whole = channelName(index, channel.settings.name);
    strncpy(name, whole.c_str(), 32);
    name[32] = '\0';
    return whole.size() > strlen(channel.settings.name) ? 1 : 0;
}

namespace
{
/* For a link: everything but letters, digits and "-_.~" as %XX. */
std::string urlEncoded(const std::string &text)
{
    static const char digits[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += (char)c;
        } else {
            out += '%';
            out += digits[c >> 4];
            out += digits[c & 0x0f];
        }
    }
    return out;
}

int copyOut(const std::string &text, char *out, size_t capacity)
{
    if (!out || text.size() + 1 > capacity)
        return 0;
    memcpy(out, text.c_str(), text.size() + 1);
    return 1;
}
} // namespace

extern "C" int jinxmesh_mc_channel_url(uint8_t index, char *url, size_t capacity)
{
    if (index >= jinxmc::CHANNELS)
        return 0;
    std::lock_guard<std::recursive_mutex> guard(mcLock);
    jinxmc::Channel made;
    bool isPrivate = false;
    channelOf(index, made, isPrivate);
    /* MeshCore's apps take keys of 16 bytes only. */
    if (!made.used || made.secretLen != 16)
        return 0;
    const meshtastic_Channel &channel = channels.getByIndex(index);
    std::string name = channelName(index, channel.settings.name);
    if (!isPrivate) {
        if (channel.role == meshtastic_Channel_Role_PRIMARY && (name.empty() || name[0] != '#'))
            name = "Public";
        else if (name.empty())
            name = "#channel" + std::to_string(index);
        else if (name[0] != '#')
            name = "#" + name;
    } else if (name.empty()) {
        name = "Channel " + std::to_string(index);
    }
    char secret[33];
    hexOf(made.secret, 16, secret);
    std::string link = "meshcore://channel/add?name=" + urlEncoded(name) + "&secret=" + secret;
    if (mcConfig.scope[0])
        link += "&region_scope=" + urlEncoded(mcConfig.scope);
    return copyOut(link, url, capacity);
}

extern "C" int jinxmesh_mc_contact_url(uint32_t node, char *url, size_t capacity)
{
    char key[65];
    std::string name;
    unsigned type = jinxmc::CHAT;
    std::lock_guard<std::recursive_mutex> guard(mcLock);
    if (node == 0 || node == nodeDB->getNodeNum()) {
        jinxmc::Status status = {};
        jinxmc::status(status);
        if (!status.running)
            return 0;
        hexOf(status.key, jinxmc::KEY_LEN, key);
        name = mcConfig.name;
    } else {
        const Peer *peer = peerByNum(node);
        if (!peer || !hasKey(*peer))
            return 0;
        hexOf(peer->key, jinxmc::KEY_LEN, key);
        name = peer->name;
        type = peer->type;
    }
    return copyOut("meshcore://contact/add?name=" + urlEncoded(name) + "&public_key=" + key + "&type=" + std::to_string(type), url, capacity);
}

extern "C" int jinxmesh_mc_advert(int flood)
{
    std::lock_guard<std::recursive_mutex> guard(mcLock);
    if (!jinxmc::running())
        return 0;
    jinxmc::advert(flood != 0);
    return 1;
}

extern "C" int jinxmesh_mc_contact(uint32_t node, char key[65], uint8_t *type, uint8_t *path_hops)
{
    std::lock_guard<std::recursive_mutex> guard(mcLock);
    const Peer *peer = peerByNum(node);
    if (!peer || !hasKey(*peer))
        return 0;
    if (key)
        hexOf(peer->key, jinxmc::KEY_LEN, key);
    if (type)
        *type = peer->type;
    if (path_hops) {
        jinxmc::Contact contact;
        *path_hops = jinxmc::contact(peer->key, contact) && contact.pathLen != jinxmc::PATH_UNKNOWN ? (contact.pathLen & 63) : 0xFF;
    }
    return 1;
}

extern "C" int jinxmesh_mc_reset_path(uint32_t node)
{
    std::lock_guard<std::recursive_mutex> guard(mcLock);
    const Peer *peer = peerByNum(node);
    return peer && hasKey(*peer) && jinxmc::resetPath(peer->key) ? 1 : 0;
}

extern "C" int jinxmesh_mc_forget(uint32_t node)
{
    std::lock_guard<std::recursive_mutex> guard(mcLock);
    for (size_t i = 0; i < peers.size(); i++) {
        if (peers[i].num != node)
            continue;
        if (hasKey(peers[i]))
            jinxmc::removeContact(peers[i].key);
        peers.erase(peers.begin() + i);
        contactsDirty = true;
        return 1;
    }
    return 0;
}

extern "C" int jinxmesh_mc_set(const char *key, const char *value)
{
    std::lock_guard<std::recursive_mutex> guard(mcLock);
    const bool wasChosen = regionChosen;
    if (!key || !value || !applySetting(key, value))
        return 0;
    if (strcmp(key, "name") == 0)
        jinxmc::setName(mcConfig.name);
    if (strcmp(key, "share_position") == 0)
        jinxmc::setSharePosition(mcConfig.sharePosition);
    if (strcmp(key, "path_hash_size") == 0)
        jinxmc::setPathHashSize(mcConfig.pathHashSize);
    if (strcmp(key, "scope") == 0)
        jinxmc::setScope(mcConfig.scope);
    if (strncmp(key, "channel_name_", 13) == 0)
        syncChannels(false);
    if (!wasChosen && regionChosen) {
        // the place was picked: the radio starts with the settings that came with it, without a restart
        jinxmc::setRadio(mcConfig.radio);
        jinxmc::holdRadio(false);
        jinxmc::advert(false); // the one from the start went nowhere
    }
    return saveSettings() ? 1 : 0;
}
