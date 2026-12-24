/*
 * JinxMesh on MeshCore: the MeshCore side. See McCore.h.
 *
 * This file sees MeshCore's headers and none of the firmware's; JinxMc.cpp is the other way round.
 */

#include <Arduino.h>

#include <Mesh.h>
#include <helpers/BaseChatMesh.h>
#include <helpers/SimpleMeshTables.h>
#include <helpers/StaticPoolPacketManager.h>

#include "McCore.h"
#include "McGuard.h"
#include "McPort.h"

#include <helpers/UTF8Helpers.h>

#include <SHA256.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace
{

using namespace jinxmc;

/* A message type of this firmware among MeshCore's text types (plain 0, CLI 1, signed 2, CLI command 3):
 * a datagram to one contact. Other MeshCore programs decrypt it, find no text they know, and do not answer:
 * so it is sent to contacts known to run this firmware, and tried once with anyone else (JinxMc.cpp). */
constexpr uint8_t kTxtTypeJinxData = 0x35;
/* What a channel datagram of this firmware starts with, in MeshCore's namespace for experiments. */
constexpr uint8_t kDataMark[2] = {'J', 'X'};

constexpr int kTries = 3;
constexpr size_t kInFlightMax = 8;
/* Answers that are still taken for a message that was given up, and for how long: on a slow path the answer
 * to a try may come after the last one timed out. */
constexpr size_t kLateMax = 12;
constexpr uint32_t kLateMs = 2 * 60 * 1000;
/* The last try is given this much longer before the message is called failed. */
constexpr uint32_t kLastWaitMs = 8 * 1000;
/* MeshCore's mark on a contact that is not to give way to a new one (its apps' "favourite"). */
constexpr uint8_t kContactKept = 0x01;
constexpr uint32_t kFirstAdvertMs = 15 * 1000;
/* So many datagrams that were handed on are remembered, to tell a try that is made again. */
constexpr size_t kSeenDataMax = 16;
/* Every advert with a key not heard before is a new contact, and anyone can make keys: so many new ones a
 * time, one more every so often. One that is refused now is taken from a later advert. */
constexpr uint32_t kNewContactsBurst = 20;
constexpr uint32_t kNewContactEveryMs = 10 * 1000;

Config cfg = {};
Events ev = {};
bool started = false;
bool radioOnline = false;
bool radioHeld = false; // no region was chosen yet: the radio neither listens nor sends
bool contactsDirty = false;
Status stats = {};
bool advertWanted = false, advertFlood = false;
unsigned long nextAdvertMs = 0;
bool firstAdvertDone = false;
TokenBucket newContacts(kNewContactsBurst, kNewContactEveryMs);
uint32_t newContactsRefused = 0;

void logf(int level, const char *format, ...)
{
    if (!ev.log)
        return;
    char text[160];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    ev.log(level, text);
}

// ---------------------------------------------------------------------------------------------------------
// What MeshCore is given to stand on
// ---------------------------------------------------------------------------------------------------------

class Millis : public mesh::MillisecondClock
{
  public:
    unsigned long getMillis() override { return millis(); }
};

class Random : public mesh::RNG
{
  public:
    void random(uint8_t *dest, size_t sz) override
    {
        if (!jinx_mc_random(dest, sz)) {
            for (size_t i = 0; i < sz; i++)
                dest[i] = (uint8_t)::random(256);
        }
    }
};

class Clock : public mesh::RTCClock
{
  public:
    uint32_t getCurrentTime() override { return jinx_mc_time(); }
    void setCurrentTime(uint32_t) override {} // the firmware's clock is the one that counts
};

jinx_mc_radio_config_t radioConfig()
{
    jinx_mc_radio_config_t out = {};
    out.frequency_hz = cfg.radio.frequencyHz;
    out.bandwidth_hz = cfg.radio.bandwidthHz;
    out.spreading_factor = cfg.radio.spreadingFactor;
    out.coding_rate = cfg.radio.codingRate;
    out.power_dbm = cfg.radio.powerDbm;
    out.preamble = cfg.radio.spreadingFactor <= 8 ? 32 : 16; // as MeshCore's own radios
    return out;
}

class Air : public mesh::Radio
{
    int16_t rssi = 0;
    int8_t snr = 0;
    unsigned long retryAt = 0;
    bool sending = false; // a frame is on its way out: the radio does not listen until it is

  public:
    void begin() override {}

    int recvRaw(uint8_t *bytes, int sz) override
    {
        if (!radioOnline) {
            if (radioHeld)
                return 0;
            /* A radio that stopped listening is started again, now and then. */
            if (millis() - retryAt < 10000)
                return 0;
            retryAt = millis();
            const jinx_mc_radio_config_t config = radioConfig();
            radioOnline = jinx_mc_radio_start(&config);
            if (!radioOnline)
                return 0;
        }
        const int got = jinx_mc_radio_receive(bytes, (size_t)sz, &rssi, &snr);
        if (got > 0) {
            stats.rx++;
            stats.radioHeard = true;
            stats.rssi = rssi;
            stats.snr = snr;
            return got;
        }
        if (got == -1)
            stats.crcErrors++;
        if (got == -2) {
            radioOnline = false;
            retryAt = millis();
        }
        return 0;
    }

    /* LoRa's time on the air, as Semtech gives it: explicit header, checksum on. */
    uint32_t getEstAirtimeFor(int len_bytes) override
    {
        const double sf = cfg.radio.spreadingFactor;
        const double bw = cfg.radio.bandwidthHz ? cfg.radio.bandwidthHz : 125000;
        const double symbol = (double)(1UL << cfg.radio.spreadingFactor) / bw * 1000.0; // ms
        const bool lowRate = symbol >= 16.0;
        const double preamble = (cfg.radio.spreadingFactor <= 8 ? 32 : 16) + 4.25;
        double bits = 8.0 * len_bytes - 4.0 * sf + 28.0 + 16.0;
        double symbols = ceil(bits / (4.0 * (sf - (lowRate ? 2.0 : 0.0)))) * cfg.radio.codingRate;
        if (symbols < 0)
            symbols = 0;
        /* Never less than a fifth of a second, as MeshCore's own LR1110 radio has it: the dispatcher gives a
         * frame one and a half times this before it calls the send lost. */
        const uint32_t airtime = (uint32_t)((preamble + 8.0 + symbols) * symbol);
        return airtime < 200 ? 200 : airtime;
    }

    float packetScore(float snrDb, int packet_len) override
    {
        static const float threshold[] = {-7.5f, -10.0f, -12.5f, -15.0f, -17.5f, -20.0f};
        const int sf = cfg.radio.spreadingFactor;
        if (sf < 7 || sf > 12 || snrDb < threshold[sf - 7])
            return 0.0f;
        const float success = (snrDb - threshold[sf - 7]) / 10.0f;
        const float collision = 1.0f - (packet_len / 256.0f);
        const float score = success * collision;
        return score < 0.0f ? 0.0f : score > 1.0f ? 1.0f : score;
    }

    bool startSendRaw(const uint8_t *bytes, int len) override
    {
        if (!radioOnline)
            return false;
        /* The send is only started here: the firmware's loop goes on while the frame is on the air, and the
         * dispatcher asks isSendComplete() until it is out. */
        const bool ok = jinx_mc_radio_send(bytes, (size_t)len);
        if (ok) {
            stats.tx++;
            sending = true;
        } else {
            stats.sendErrors++;
        }
        return ok;
    }

    bool isSendComplete() override { return !sending || jinx_mc_radio_sent(); }

    void onSendFinished() override
    {
        if (!sending)
            return;
        sending = false;
        if (!jinx_mc_radio_listen()) {
            // started again at the next look for a packet
            radioOnline = false;
            retryAt = millis() - 10000;
        }
    }

    bool isInRecvMode() const override { return !sending; }
    /* The dispatcher waits with a send while someone else's frame is coming in. */
    bool isReceiving() override { return radioOnline && !sending && jinx_mc_radio_receiving(); }
    float getLastRSSI() const override { return rssi; }
    float getLastSNR() const override { return snr; }
};

// ---------------------------------------------------------------------------------------------------------
// The mesh
// ---------------------------------------------------------------------------------------------------------

struct InFlight {
    bool used;
    bool data;
    uint32_t id;
    uint8_t to[KEY_LEN];
    uint8_t body[TEXT_MAX + 1]; // the text, terminated, or the datagram
    uint8_t length;
    uint8_t attempt;
    uint8_t tries;
    uint32_t timestamp;
    uint32_t expectedAck;   // the answer to the try that is being made
    uint32_t acks[kTries];  // the answers to all tries so far: each try has its own, and any of them confirms
    unsigned long deadline;
    bool waiting; // sent, and an answer is waited for
};

struct LateAck {
    uint32_t ack; // 0: free
    uint32_t id;
    uint8_t to[KEY_LEN];
    unsigned long until;
};

struct SeenData {
    bool used;
    uint32_t timestamp; // the sender's
    uint32_t hash;      // over the start of the sender's key and the datagram
};

uint8_t hopsOf(const mesh::Packet *packet)
{
    return packet->isRouteFlood() ? packet->getPathHashCount() : 0xFF;
}

void toPlain(const ContactInfo &from, Contact &out)
{
    memset(&out, 0, sizeof(out));
    memcpy(out.key, from.id.pub_key, KEY_LEN);
    strncpy(out.name, from.name, NAME_LIMIT);
    out.type = from.type;
    out.flags = from.flags;
    out.pathLen = from.out_path_len;
    memcpy(out.path, from.out_path, sizeof(out.path));
    out.advertTime = from.last_advert_timestamp;
    out.heard = from.lastmod;
    out.latitudeE6 = from.gps_lat;
    out.longitudeE6 = from.gps_lon;
}

class JinxMesh : public BaseChatMesh
{
  public:
    InFlight flights[kInFlightMax] = {};
    LateAck late[kLateMax] = {};
    size_t lateNext = 0;
    SeenData seenData[kSeenDataMax] = {};
    size_t seenNext = 0;

    JinxMesh(mesh::Radio &radio, mesh::MillisecondClock &ms, mesh::RNG &rng, mesh::RTCClock &rtc, mesh::PacketManager &mgr,
             mesh::MeshTables &tables)
        : BaseChatMesh(radio, ms, rng, rtc, mgr, tables)
    {
    }

    ContactInfo *find(const uint8_t key[KEY_LEN]) { return lookupContactByPubKey(key, KEY_LEN); }

    /* True when this datagram of that sender was handed on before: a sender whose answer was lost tries again,
     * with the same time of its own clock and the same bytes. */
    bool seenBefore(const uint8_t *key, uint32_t timestamp, const uint8_t *body, size_t length)
    {
        uint32_t hash = 2166136261u;
        for (size_t i = 0; i < 4; i++)
            hash = (hash ^ key[i]) * 16777619u;
        for (size_t i = 0; i < length; i++)
            hash = (hash ^ body[i]) * 16777619u;
        for (const SeenData &one : seenData) {
            if (one.used && one.timestamp == timestamp && one.hash == hash)
                return true;
        }
        seenData[seenNext] = {true, timestamp, hash};
        seenNext = (seenNext + 1) % kSeenDataMax;
        return false;
    }

    /* Sends, or sends again, what a slot holds. */
    void transmit(InFlight &flight)
    {
        ContactInfo *to = find(flight.to);
        if (!to) {
            finish(flight, FAILED, "the contact is gone");
            return;
        }
        if (flight.tries > 1 && flight.attempt == flight.tries - 1 && to->out_path_len != OUT_PATH_UNKNOWN) {
            /* The last try floods: the path that was known may be the reason for the silence. */
            resetPathTo(*to);
            contactsDirty = true;
        }
        uint32_t timeout = 0;
        bool sent = false;
        if (!flight.data) {
            sent = sendMessage(*to, flight.timestamp, flight.attempt, (const char *)flight.body, flight.expectedAck, timeout) !=
                   MSG_SEND_FAILED;
        } else {
            uint8_t temp[5 + 1 + DATA_MAX];
            memcpy(temp, &flight.timestamp, 4);
            temp[4] = (uint8_t)((flight.attempt & 3) | (kTxtTypeJinxData << 2));
            temp[5] = flight.length;
            memcpy(temp + 6, flight.body, flight.length);
            /* What the other side answers with: a hash over what it got and its own key. */
            mesh::Utils::sha256((uint8_t *)&flight.expectedAck, 4, temp, 6 + flight.length, to->id.pub_key, PUB_KEY_SIZE);
            mesh::Packet *packet = createDatagram(PAYLOAD_TYPE_TXT_MSG, to->id, to->getSharedSecret(self_id), temp, 6 + flight.length);
            if (packet) {
                const uint32_t air = _radio->getEstAirtimeFor(packet->getRawLength());
                if (to->out_path_len == OUT_PATH_UNKNOWN) {
                    sendFloodScoped(*to, packet);
                    timeout = calcFloodTimeoutMillisFor(air);
                } else {
                    sendDirect(packet, to->out_path, to->out_path_len);
                    timeout = calcDirectTimeoutMillisFor(air, to->out_path_len);
                }
                sent = true;
            }
        }
        if (!sent) {
            finish(flight, FAILED, "no room to send");
            return;
        }
        flight.acks[flight.attempt] = flight.expectedAck;
        flight.waiting = true;
        flight.deadline = millis() + timeout + 1500 + (flight.attempt + 1 >= flight.tries ? kLastWaitMs : 0);
        if (flight.attempt == 0) {
            stats.sent++;
            if (ev.delivery)
                ev.delivery(flight.id, SENT, "");
        }
    }

    void finish(InFlight &flight, Delivery state, const char *reason)
    {
        const uint32_t id = flight.id;
        flight.used = false;
        if (state == DELIVERED)
            stats.delivered++;
        else
            stats.failed++;
        if (ev.delivery)
            ev.delivery(id, state, reason);
    }

    void checkFlights()
    {
        for (InFlight &flight : flights) {
            if (!flight.used)
                continue;
            if (!flight.waiting) {
                transmit(flight);
            } else if ((long)(millis() - flight.deadline) >= 0) {
                if (flight.attempt + 1 < flight.tries) {
                    flight.attempt++;
                    transmit(flight);
                } else {
                    /* Given up, but an answer that is still on its way is taken when it comes. */
                    for (int i = 0; i < kTries && i < flight.tries; i++) {
                        if (!flight.acks[i])
                            continue;
                        LateAck &slot = late[lateNext];
                        lateNext = (lateNext + 1) % kLateMax;
                        slot.ack = flight.acks[i];
                        slot.id = flight.id;
                        memcpy(slot.to, flight.to, KEY_LEN);
                        slot.until = millis() + kLateMs;
                    }
                    finish(flight, FAILED, "no answer");
                }
            }
        }
    }

    bool queue(const uint8_t to[KEY_LEN], const uint8_t *body, size_t length, bool data, uint32_t id, int tries)
    {
        if (!find(to))
            return false;
        for (InFlight &flight : flights) {
            if (flight.used)
                continue;
            flight = {};
            flight.used = true;
            flight.data = data;
            flight.id = id;
            memcpy(flight.to, to, KEY_LEN);
            memcpy(flight.body, body, length);
            flight.body[length] = 0;
            flight.length = (uint8_t)length;
            flight.tries = (uint8_t)tries;
            flight.timestamp = getRTCClock()->getCurrentTimeUnique();
            return true;
        }
        return false;
    }

    uint8_t queued() const
    {
        uint8_t count = 0;
        for (const InFlight &flight : flights)
            count += flight.used ? 1 : 0;
        return count;
    }

    void sendAdvert(bool flood)
    {
        mesh::Packet *packet = nullptr;
        int32_t latitude = 0, longitude = 0;
        if (cfg.sharePosition && jinx_mc_own_position(&latitude, &longitude))
            packet = createSelfAdvert(cfg.name, latitude / 1e7, longitude / 1e7);
        else
            packet = createSelfAdvert(cfg.name);
        if (!packet)
            return;
        if (flood)
            flood_(packet, 0);
        else
            sendZeroHop(packet);
        stats.advertsSent++;
        logf(2, "MeshCore: advert sent, %s", flood ? "flooded" : "to the neighbors");
    }

    /* Everything that is flooded goes out as the mesh around expects it: with the agreed number of bytes per
     * hop in its path, and marked for the region when one is set, as MeshCore's companion firmware does with
     * its default scope. */
    void flood_(mesh::Packet *packet, uint32_t delayMillis)
    {
        const uint8_t size = cfg.pathHashSize >= 1 && cfg.pathHashSize <= 3 ? cfg.pathHashSize : 1;
        if (!cfg.scope[0]) {
            sendFlood(packet, delayMillis, size);
            return;
        }
        /* The key of a region anyone can name: the hash of "#name". The code: a keyed hash over the kind of
         * packet and what it carries, which a repeater that has the region checks. */
        char name[NAME_LIMIT + 2];
        snprintf(name, sizeof(name), "#%s", cfg.scope);
        uint8_t key[16];
        SHA256 sha;
        sha.update(name, strlen(name));
        sha.finalize(key, sizeof(key));
        uint16_t codes[2] = {0, 0};
        const uint8_t type = packet->getPayloadType();
        sha.resetHMAC(key, sizeof(key));
        sha.update(&type, 1);
        sha.update(packet->payload, packet->payload_len);
        sha.finalizeHMAC(key, sizeof(key), &codes[0], 2);
        if (codes[0] == 0) // 0000 and FFFF mean something else
            codes[0]++;
        else if (codes[0] == 0xFFFF)
            codes[0]--;
        sendFlood(packet, codes, delayMillis, size);
    }

  protected:
    void sendFloodScoped(const ContactInfo &, mesh::Packet *packet, uint32_t delayMillis = 0) override { flood_(packet, delayMillis); }
    void sendFloodScoped(const mesh::GroupChannel &, mesh::Packet *packet, uint32_t delayMillis = 0) override
    {
        flood_(packet, delayMillis);
    }

    /* A full list gives up its oldest contact for a new one, but never one that is kept (keepContact()). */
    bool shouldOverwriteWhenFull() const override { return true; }

    /* Asked only for a key that is not a contact yet: a flood of new keys neither pushes out the contacts that
     * were heard nor keeps the contacts file and the node list busy. */
    bool shouldAutoAddContactType(uint8_t) const override
    {
        if (newContacts.take(millis()))
            return true;
        if (newContactsRefused++ % 50 == 0)
            logf(1, "MeshCore: too many new contacts at once, %u not taken so far", (unsigned)newContactsRefused);
        return false;
    }

    void onContactOverwrite(const uint8_t *pub_key) override
    {
        contactsDirty = true;
        if (ev.forgotten)
            ev.forgotten(pub_key);
    }

    void onDiscoveredContact(ContactInfo &contact, bool is_new, uint8_t path_len, const uint8_t *) override
    {
        stats.advertsReceived++;
        /* One that found no room, or was not taken, is not in the list and cannot be written to: it is not told. */
        if (!find(contact.id.pub_key))
            return;
        contactsDirty = true;
        Contact plain;
        toPlain(contact, plain);
        if (ev.contact)
            ev.contact(plain, is_new, (uint8_t)(path_len & 63));
    }

    void onContactPathUpdated(const ContactInfo &contact) override
    {
        contactsDirty = true;
        Contact plain;
        toPlain(contact, plain);
        if (ev.contact)
            ev.contact(plain, false, contact.out_path_len == OUT_PATH_UNKNOWN ? 0xFF : (uint8_t)(contact.out_path_len & 63));
    }

    ContactInfo *processAck(const uint8_t *data) override
    {
        /* The answer to any try confirms the message, as MeshCore's companion firmware has it with its table
         * of expected answers: on a slow path the answer to the first try may come after the second went out. */
        uint32_t ack;
        memcpy(&ack, data, 4);
        for (InFlight &flight : flights) {
            if (!flight.used || !flight.waiting || ack == 0)
                continue;
            for (int i = 0; i <= flight.attempt && i < kTries; i++) {
                if (flight.acks[i] == ack) {
                    ContactInfo *from = find(flight.to);
                    finish(flight, DELIVERED, "");
                    return from;
                }
            }
        }
        for (LateAck &slot : late) {
            if (!slot.ack || slot.ack != ack)
                continue;
            const bool inTime = (long)(millis() - slot.until) < 0;
            const uint32_t id = slot.id;
            ContactInfo *from = find(slot.to);
            /* The other answers to the same message are of no use any more. */
            for (LateAck &other : late) {
                if (other.ack && other.id == id && memcmp(other.to, slot.to, KEY_LEN) == 0 && &other != &slot)
                    other.ack = 0;
            }
            slot.ack = 0;
            if (!inTime)
                return from;
            if (stats.failed)
                stats.failed--;
            stats.delivered++;
            if (ev.delivery)
                ev.delivery(id, DELIVERED, "late");
            return from;
        }
        return checkConnectionsAck(data);
    }

    void onMessageRecv(const ContactInfo &contact, mesh::Packet *pkt, uint32_t sender_timestamp, const char *text) override
    {
        stats.received++;
        contactsDirty = true; // when it was last heard
        if (ev.message)
            ev.message(contact.id.pub_key, text, sender_timestamp, hopsOf(pkt), nullptr);
    }

    void onSignedMessageRecv(const ContactInfo &contact, mesh::Packet *pkt, uint32_t sender_timestamp, const uint8_t *sender_prefix,
                             const char *text) override
    {
        /* What a room server passes on: a message of the room, with who wrote it. */
        stats.received++;
        if (ev.message)
            ev.message(contact.id.pub_key, text, sender_timestamp, hopsOf(pkt), sender_prefix);
    }

    void onCommandDataRecv(const ContactInfo &, mesh::Packet *, uint32_t, const char *) override {}
    void onCLICommandRecv(const ContactInfo &, mesh::Packet *, uint32_t, const char *, char *reply) override { *reply = 0; }

    uint32_t calcFloodTimeoutMillisFor(uint32_t pkt_airtime_millis) const override
    {
        return 500 + (uint32_t)(16.0f * pkt_airtime_millis);
    }

    uint32_t calcDirectTimeoutMillisFor(uint32_t pkt_airtime_millis, uint8_t path_len) const override
    {
        const uint8_t hops = path_len & 63;
        return 500 + (uint32_t)((pkt_airtime_millis * 6.0f + 250) * (hops + 1));
    }

    void onSendTimeout() override {} // the slots keep their own time

    void onChannelMessageRecv(const mesh::GroupChannel &channel, mesh::Packet *pkt, uint32_t timestamp, const char *text) override
    {
        const int index = findChannelIdx(channel);
        if (index < 0)
            return;
        /* As MeshCore checks a direct message: text that is not UTF-8, or has control characters, is not shown,
         * and its start is not taken as a name. */
        if (!mesh::isValidUtf8TextAndPadding((const uint8_t *)text, strlen(text)))
            return;
        stats.received++;
        if (ev.channelMessage)
            ev.channelMessage((uint8_t)index, text, timestamp, hopsOf(pkt));
    }

    void onChannelDataRecv(const mesh::GroupChannel &channel, mesh::Packet *pkt, uint16_t data_type, const uint8_t *data,
                           size_t data_len) override
    {
        const int index = findChannelIdx(channel);
        if (index < 0 || data_type != DATA_TYPE_DEV || data_len <= sizeof(kDataMark) || memcmp(data, kDataMark, sizeof(kDataMark)) != 0)
            return;
        if (ev.channelData)
            ev.channelData((uint8_t)index, data + sizeof(kDataMark), data_len - sizeof(kDataMark), hopsOf(pkt));
    }

    uint8_t onContactRequest(const ContactInfo &, uint32_t, const uint8_t *, uint8_t, uint8_t *) override { return 0; }
    void onContactResponse(const ContactInfo &, const uint8_t *, uint8_t) override {}

    /* A datagram of this firmware to this device alone comes as a text message of a type of its own; the rest
     * is MeshCore's to handle. */
    void onPeerDataRecv(mesh::Packet *packet, uint8_t type, int sender_idx, const uint8_t *secret, uint8_t *data, size_t len) override
    {
        if (type != PAYLOAD_TYPE_TXT_MSG || len < 6 || (data[4] >> 2) != kTxtTypeJinxData) {
            BaseChatMesh::onPeerDataRecv(packet, type, sender_idx, secret, data, len);
            return;
        }
        const size_t length = data[5];
        if (length > DATA_MAX || 6 + length > len)
            return;
        /* Who it is from: the contact this shared secret belongs to. */
        ContactInfo from;
        ContactInfo *known = nullptr;
        ContactsIterator all = startContactsIterator();
        while (all.hasNext(this, from)) {
            /* Only a contact the packet's sender byte fits can be it, and for those MeshCore worked the secret
             * out on its way here. Without this every contact that never wrote costs a key exchange, for each
             * datagram anyone sends. */
            if (from.isEmptySlot() || !from.id.isHashMatch(&packet->payload[1]))
                continue;
            if (memcmp(from.getSharedSecret(self_id), secret, PUB_KEY_SIZE) == 0) {
                known = find(from.id.pub_key);
                break;
            }
        }
        if (!known)
            return;
        known->lastmod = getRTCClock()->getCurrentTime();
        uint32_t ack = 0;
        mesh::Utils::sha256((uint8_t *)&ack, 4, data, 6 + length, self_id.pub_key, PUB_KEY_SIZE);
        if (packet->isRouteFlood()) {
            /* with the path back, so that the sender can write directly from now on */
            mesh::Packet *path = createPathReturn(known->id, secret, packet->path, packet->path_len, PAYLOAD_TYPE_ACK, (uint8_t *)&ack, 4);
            if (path)
                sendFloodScoped(*known, path, 200);
        } else {
            mesh::Packet *answer = createAck(ack);
            if (answer) {
                if (known->out_path_len == OUT_PATH_UNKNOWN)
                    sendFloodScoped(*known, answer, 200);
                else
                    sendDirect(answer, known->out_path, known->out_path_len, 200);
            }
        }
        /* Answered every time, handed on once. */
        uint32_t timestamp;
        memcpy(&timestamp, data, 4);
        if (seenBefore(known->id.pub_key, timestamp, data + 6, length))
            return;
        stats.received++;
        if (ev.data)
            ev.data(known->id.pub_key, data + 6, length, timestamp, hopsOf(packet));
    }
};

Millis msClock;
Random rng;
Clock rtc;
Air air;
StaticPoolPacketManager *packets = nullptr;
SimpleMeshTables *tables = nullptr;
JinxMesh *theMesh = nullptr;

JinxMesh &meshObject()
{
    if (!theMesh) {
        packets = new StaticPoolPacketManager(24);
        tables = new SimpleMeshTables();
        theMesh = new JinxMesh(air, msClock, rng, rtc, *packets, *tables);
    }
    return *theMesh;
}

} // namespace

namespace jinxmc
{

bool start(const Config &config, const Events &events, const uint8_t *identity, uint8_t identityOut[IDENTITY_LEN], bool *created)
{
    cfg = config;
    ev = events;
    JinxMesh &m = meshObject();
    if (identity) {
        m.self_id.readFrom(identity, IDENTITY_LEN);
        if (created)
            *created = false;
    } else {
        /* As MeshCore's own programs do: not an identity whose first byte is one of the reserved hashes. */
        do {
            m.self_id = mesh::LocalIdentity(&rng);
        } while (m.self_id.pub_key[0] == 0x00 || m.self_id.pub_key[0] == 0xFF);
        if (created)
            *created = true;
    }
    m.self_id.writeTo(identityOut, IDENTITY_LEN);
    const jinx_mc_radio_config_t radio = radioConfig();
    radioOnline = !radioHeld && jinx_mc_radio_start(&radio);
    m.begin();
    stats = {};
    nextAdvertMs = millis() + kFirstAdvertMs;
    firstAdvertDone = false;
    started = true;
    return true;
}

bool running()
{
    return started;
}

void loop()
{
    if (!started)
        return;
    JinxMesh &m = meshObject();
    m.loop();
    m.checkFlights();
    const unsigned long now = millis();
    if (advertWanted) {
        advertWanted = false;
        m.sendAdvert(advertFlood);
    } else if ((long)(now - nextAdvertMs) >= 0) {
        /* The first one after a start goes to the neighbors only; the regular ones through the mesh. */
        if (!firstAdvertDone) {
            firstAdvertDone = true;
            m.sendAdvert(false);
        } else if (cfg.advertSeconds) {
            m.sendAdvert(true);
        }
        nextAdvertMs = now + (cfg.advertSeconds ? cfg.advertSeconds : 24UL * 3600UL) * 1000UL;
    }
}

bool addContact(const Contact &contact)
{
    ContactInfo info;
    memset(&info, 0, sizeof(info));
    memcpy(info.id.pub_key, contact.key, KEY_LEN);
    strncpy(info.name, contact.name, sizeof(info.name) - 1);
    info.type = contact.type ? contact.type : (uint8_t)CHAT;
    info.flags = contact.flags;
    /* A path length MeshCore would not have kept (the file was cut or changed) is no path: the contact is flooded to. */
    info.out_path_len = contact.pathLen == PATH_UNKNOWN || mesh::Packet::isValidPathLen(contact.pathLen) ? contact.pathLen : PATH_UNKNOWN;
    memcpy(info.out_path, contact.path, sizeof(info.out_path));
    info.last_advert_timestamp = contact.advertTime;
    info.lastmod = contact.heard;
    info.gps_lat = contact.latitudeE6;
    info.gps_lon = contact.longitudeE6;
    JinxMesh &m = meshObject();
    if (m.find(contact.key))
        return true;
    return m.addContact(info);
}

size_t contacts(Contact *out, size_t capacity)
{
    JinxMesh &m = meshObject();
    ContactsIterator all = m.startContactsIterator();
    ContactInfo info;
    size_t count = 0;
    while (all.hasNext(&m, info)) {
        if (info.type == ADV_TYPE_NONE)
            continue;
        if (out && count < capacity)
            toPlain(info, out[count]);
        count++;
    }
    return count;
}

bool contact(const uint8_t key[KEY_LEN], Contact &out)
{
    ContactInfo *info = meshObject().find(key);
    if (!info)
        return false;
    toPlain(*info, out);
    return true;
}

bool removeContact(const uint8_t key[KEY_LEN])
{
    JinxMesh &m = meshObject();
    ContactInfo *info = m.find(key);
    if (!info)
        return false;
    contactsDirty = true;
    return m.removeContact(*info);
}

bool keepContact(const uint8_t key[KEY_LEN], bool keep)
{
    ContactInfo *info = meshObject().find(key);
    if (!info)
        return false;
    const uint8_t flags = keep ? (info->flags | kContactKept) : (info->flags & ~kContactKept);
    if (flags != info->flags) {
        info->flags = flags;
        contactsDirty = true;
    }
    return true;
}

bool resetPath(const uint8_t key[KEY_LEN])
{
    JinxMesh &m = meshObject();
    ContactInfo *info = m.find(key);
    if (!info)
        return false;
    m.resetPathTo(*info);
    contactsDirty = true;
    return true;
}

bool contactsChanged()
{
    const bool changed = contactsDirty;
    contactsDirty = false;
    return changed;
}

void setChannel(uint8_t index, const Channel &channel)
{
    if (index >= CHANNELS)
        return;
    ChannelDetails details;
    memset(&details, 0, sizeof(details));
    if (channel.used) {
        memcpy(details.channel.secret, channel.secret, channel.secretLen == 32 ? 32 : 16);
        snprintf(details.name, sizeof(details.name), "ch%u", (unsigned)index);
        meshObject().setChannel(index, details);
    } else {
        /* An unused slot holds a key no one has, so that nothing matches it. */
        rng.random(details.channel.secret, 32);
        meshObject().setChannel(index, details);
    }
}

bool sendText(const uint8_t to[KEY_LEN], const char *text, uint32_t id)
{
    const size_t length = strlen(text);
    if (!started || length == 0 || length > TEXT_MAX)
        return false;
    return meshObject().queue(to, (const uint8_t *)text, length, false, id, kTries);
}

bool sendData(const uint8_t to[KEY_LEN], const uint8_t *data, size_t length, uint32_t id, bool once)
{
    if (!started || length == 0 || length > DATA_MAX)
        return false;
    return meshObject().queue(to, data, length, true, id, once ? 1 : kTries);
}

bool sendChannelText(uint8_t channel, const char *text)
{
    ChannelDetails details;
    JinxMesh &m = meshObject();
    if (!started || !m.getChannel(channel, details))
        return false;
    const bool ok = m.sendGroupMessage(m.getRTCClock()->getCurrentTimeUnique(), details.channel, cfg.name, text, (int)strlen(text));
    if (ok)
        stats.sent++;
    return ok;
}

bool sendChannelData(uint8_t channel, const uint8_t *data, size_t length)
{
    ChannelDetails details;
    JinxMesh &m = meshObject();
    if (!started || length > DATA_MAX || !m.getChannel(channel, details))
        return false;
    uint8_t temp[sizeof(kDataMark) + DATA_MAX];
    memcpy(temp, kDataMark, sizeof(kDataMark));
    memcpy(temp + sizeof(kDataMark), data, length);
    return m.sendGroupData(details.channel, nullptr, OUT_PATH_UNKNOWN, DATA_TYPE_DEV, temp, (int)(length + sizeof(kDataMark)));
}

void advert(bool flood)
{
    advertWanted = true;
    advertFlood = flood;
}

void setName(const char *name)
{
    strncpy(cfg.name, name, NAME_LIMIT);
    cfg.name[NAME_LIMIT] = '\0';
}

void setSharePosition(bool share)
{
    cfg.sharePosition = share;
}

void setPathHashSize(uint8_t bytes)
{
    cfg.pathHashSize = bytes >= 1 && bytes <= 3 ? bytes : 1;
}

void setScope(const char *name)
{
    strncpy(cfg.scope, name ? name : "", NAME_LIMIT);
    cfg.scope[NAME_LIMIT] = '\0';
}

void holdRadio(bool hold)
{
    radioHeld = hold;
    if (hold && radioOnline) {
        jinx_mc_radio_stop();
        radioOnline = false;
    }
}

void setRadio(const RadioProfile &radio)
{
    cfg.radio = radio;
    if (radioOnline) {
        // it is started again with the new settings at the next look for a packet
        jinx_mc_radio_stop();
        radioOnline = false;
    }
}

void status(Status &out)
{
    out = stats;
    out.running = started;
    out.radioOnline = radioOnline;
    if (started) {
        JinxMesh &m = meshObject();
        memcpy(out.key, m.self_id.pub_key, KEY_LEN);
        out.contacts = (uint32_t)m.getNumContacts();
        out.queued = m.queued();
        out.airtimeMs = (uint32_t)m.getTotalAirTime();
    }
}

} // namespace jinxmc
