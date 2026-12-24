#pragma once
/*
 * The MeshCore side of JinxMesh for MeshCore: one identity, the contacts, the channels and the radio. Nothing
 * here names a MeshCore or a Meshtastic type, so the firmware's bridge (JinxMc.cpp) and the MeshCore sources
 * never meet in one compilation.
 *
 * One call at a time: the firmware's main loop makes them, and the view's task under the bridge's lock
 * (JinxMc.cpp). The events come from the main loop.
 */
#include <stddef.h>
#include <stdint.h>

namespace jinxmc
{

constexpr size_t KEY_LEN = 32;
/// The identity as it is kept: the private key and the public key after it.
constexpr size_t IDENTITY_LEN = 96;
constexpr size_t NAME_LIMIT = 31;
/// The longest text of one message, in bytes. A channel message also carries "name: " within this.
constexpr size_t TEXT_MAX = 150;
/// The longest datagram to one contact, and to a channel.
constexpr size_t DATA_MAX = 140;
constexpr size_t CHANNELS = 8;
constexpr uint8_t PATH_UNKNOWN = 0xFF;

enum ContactType : uint8_t { CHAT = 1, REPEATER = 2, ROOM = 3, SENSOR = 4 };

struct RadioProfile {
    uint32_t frequencyHz;
    uint32_t bandwidthHz;
    uint8_t spreadingFactor;
    uint8_t codingRate; // the denominator: 5 for 4/5
    int8_t powerDbm;
};

struct Config {
    char name[NAME_LIMIT + 1];
    RadioProfile radio;
    /// Seconds between adverts that are flooded through the mesh; 0: only when asked.
    uint32_t advertSeconds;
    /// Put the own position into the adverts.
    bool sharePosition;
    /// Bytes per hop in the path of what is flooded: 1, 2 or 3, as the mesh around has agreed on.
    uint8_t pathHashSize;
    /// The region everything flooded is marked for, without the "#"; empty: not marked. Repeaters that are
    /// set to pass only their region's traffic drop what is not marked.
    char scope[NAME_LIMIT + 1];
};

/// A contact as it is kept across restarts.
struct Contact {
    uint8_t key[KEY_LEN];
    char name[NAME_LIMIT + 1];
    uint8_t type;
    uint8_t flags;
    uint8_t pathLen; // PATH_UNKNOWN: reached by flooding
    uint8_t path[64];
    uint32_t advertTime; // of its last advert, by its own clock
    uint32_t heard;      // by this device's clock
    int32_t latitudeE6, longitudeE6; // both 0: none
};

struct Channel {
    bool used;
    uint8_t secret[32];
    uint8_t secretLen; // 16 or 32
};

enum Delivery { SENT = 1, DELIVERED = 2, FAILED = 3 };

struct Events {
    /// An advert was heard, or a contact's path changed. hops: 0xFF when not known.
    void (*contact)(const Contact &contact, bool isNew, uint8_t hops);
    /// A contact gave way to a newer one: the list was full.
    void (*forgotten)(const uint8_t key[KEY_LEN]);
    /// A message to this device. The text is terminated. author: null, or for what a room server passes on
    /// the first four bytes of the key of who wrote it.
    void (*message)(const uint8_t from[KEY_LEN], const char *text, uint32_t senderTime, uint8_t hops, const uint8_t *author);
    /// A channel message: "name: text", as MeshCore sends them, checked as UTF-8. Who sent it is not proven.
    void (*channelMessage)(uint8_t channel, const char *text, uint32_t senderTime, uint8_t hops);
    /// A datagram of this firmware's kind on a channel, and one sent to this device alone (with the time of the
    /// sender's clock it carries).
    void (*channelData)(uint8_t channel, const uint8_t *data, size_t length, uint8_t hops);
    void (*data)(const uint8_t from[KEY_LEN], const uint8_t *data, size_t length, uint32_t senderTime, uint8_t hops);
    /// What became of a message or datagram given to sendText() or sendData(): id is the caller's.
    void (*delivery)(uint32_t id, Delivery state, const char *reason);
    /// level: 0 error, 1 warning, 2 info, 3 debug
    void (*log)(int level, const char *text);
};

struct Status {
    bool running;
    bool radioOnline;
    bool radioHeard;
    uint8_t key[KEY_LEN];
    uint32_t contacts;
    uint32_t rx, tx, crcErrors, sendErrors;
    uint32_t sent, delivered, failed, received;
    uint32_t advertsSent, advertsReceived;
    int16_t rssi;
    int8_t snr;
    uint8_t queued;
    uint32_t airtimeMs;
};

/**
 * Starts MeshCore. identity is what was kept (IDENTITY_LEN bytes), or null to make one: either way the
 * identity in use is written to identityOut, and *created says whether it is new.
 */
bool start(const Config &config, const Events &events, const uint8_t *identity, uint8_t identityOut[IDENTITY_LEN], bool *created);
bool running();
/// One pass: the radio, the mesh, what waits for an answer.
void loop();

/// Puts a contact that was kept into the list (before or after start()).
bool addContact(const Contact &contact);
/// Copies the contacts out; returns how many there are.
size_t contacts(Contact *out, size_t capacity);
bool contact(const uint8_t key[KEY_LEN], Contact &out);
bool removeContact(const uint8_t key[KEY_LEN]);
/// A contact that is kept is not the one to give way when the list is full and a new one is heard.
bool keepContact(const uint8_t key[KEY_LEN], bool keep);
/// Forgets the path: the next message is flooded and a new path learned.
bool resetPath(const uint8_t key[KEY_LEN]);
/// True when the contacts changed since the last call: time to store them.
bool contactsChanged();

/// Sets or clears a channel.
void setChannel(uint8_t index, const Channel &channel);

/// Queues a text for a contact; it is tried up to three times. False: the queue is full or nothing is running.
bool sendText(const uint8_t to[KEY_LEN], const char *text, uint32_t id);
/// A datagram to one contact, encrypted to it like a message and acknowledged like one. once: tried a single
/// time, for a contact that is not known to understand it.
bool sendData(const uint8_t to[KEY_LEN], const uint8_t *data, size_t length, uint32_t id, bool once);
/// "name: text" to everyone who has the channel. Not acknowledged.
bool sendChannelText(uint8_t channel, const char *text);
bool sendChannelData(uint8_t channel, const uint8_t *data, size_t length);

/// An advert on the next pass: to the neighbors only, or flooded through the mesh.
void advert(bool flood);
void setName(const char *name);
void setSharePosition(bool share);
void setPathHashSize(uint8_t bytes);
void setScope(const char *name);
/// While held the radio neither listens nor sends: no region was chosen yet. May be called before start().
void holdRadio(bool hold);
/// New radio settings, in use within seconds.
void setRadio(const RadioProfile &radio);
void status(Status &out);

} // namespace jinxmc
