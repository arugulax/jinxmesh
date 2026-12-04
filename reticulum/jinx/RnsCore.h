#pragma once

/*
 * The Reticulum side of JinxMesh: one identity, one LXMF delivery destination, a TCP client and a LoRa
 * radio as interfaces. Nothing here names a Reticulum or a Meshtastic type, so the firmware's bridge
 * (JinxRns.cpp) and the Reticulum sources never meet in one compilation: both define LOG_ERROR and friends.
 *
 * Every call is made from the firmware's main loop; so are the events.
 */

#include <stddef.h>
#include <stdint.h>

namespace jinxrns
{

constexpr size_t HASH_LEN = 16;
constexpr size_t IDENTITY_LEN = 64;
constexpr size_t NAME_LIMIT = 32;
/// The longest text taken in; a longer message arrives cut, with `truncated` set.
constexpr size_t TEXT_MAX = 2000;

struct LoraProfile {
    uint32_t frequencyHz;
    uint32_t bandwidthHz;
    uint8_t spreadingFactor;
    uint8_t codingRate; // the denominator: 5 for 4/5
    int8_t powerDbm;
    uint16_t preamble;
    /// The most of any hour the radio may spend sending, in percent; 0: no limit.
    uint8_t airtimePercent;
};

struct Config {
    /// A directory of the host file system (POSIX path) for paths and known destinations.
    const char *storage;
    char name[NAME_LIMIT + 1];
    /// Empty: no TCP interface.
    char tcpHost[64];
    uint16_t tcpPort;
    bool lora;
    LoraProfile profile;
    /// Seconds between announces; 0: only at start and on request.
    uint32_t announceSeconds;
    /// Forward other people's traffic between the interfaces (a transport node). Off: a leaf.
    bool transport;
    /// The propagation node that holds messages for whoever is away: its address as 32 hex digits, or empty.
    char propagationNode[33];
    /// With no node set: use the nearest one heard.
    bool autoNode;
    /// Seconds between collections from the node set; 0: only when asked.
    uint32_t syncSeconds;
    /// Network name and passphrase of each interface (Reticulum's interface access codes): only devices
    /// that hold the same pair hear each other on it. Both empty: an open interface.
    char loraNetwork[33], loraPassphrase[65];
    char tcpNetwork[33], tcpPassphrase[65];
    /// Put the own position (in Sideband's telemetry format) into every message sent.
    bool sharePosition;
};

/// HELD: a propagation node has it and keeps it for the recipient; nothing more will be heard of it.
enum Delivery { SENT = 1, DELIVERED = 2, FAILED = 3, HELD = 4 };

struct Events {
    /// An LXMF delivery destination was heard: someone who can be written to.
    void (*announce)(const uint8_t hash[HASH_LEN], const char *name, uint8_t hops);
    /// A message. The text is terminated and safe to show. verified: its signature was checked; false when
    /// the sender has not announced yet, so nothing says the message is from whom it claims.
    void (*message)(const uint8_t from[HASH_LEN], const char *text, bool truncated, uint64_t timestampMs, bool verified);
    /// The sender's position came with a message (Sideband's telemetry). Degrees times 1e7, meters, seconds since 1970.
    void (*position)(const uint8_t from[HASH_LEN], int32_t latitudeE7, int32_t longitudeE7, int32_t altitudeM, uint32_t time);
    /// A file, picture or voice recording came with a message. The receiver stores it and writes where into
    /// `stored` (empty: not stored).
    void (*attachment)(const uint8_t from[HASH_LEN], const char *name, const uint8_t *data, size_t length, char stored[96]);
    /// What became of a message given to send(): id is the caller's.
    void (*delivery)(uint32_t id, Delivery state, const char *reason);
    /// level: 0 error, 1 warning, 2 info, 3 debug
    void (*log)(int level, const char *text);
};

struct Status {
    bool running;
    bool tcpOnline;
    bool loraOnline;
    bool loraHeard;
    uint8_t address[HASH_LEN]; // the LXMF delivery destination
    uint8_t identityHash[HASH_LEN];
    char tcpHost[64];
    uint16_t tcpPort;
    uint32_t paths;
    uint32_t announcesSent, announcesReceived;
    uint32_t sent, delivered, failed, received, rejected;
    uint32_t loraRx, loraTx, loraCrcErrors, loraSendErrors;
    uint32_t loraAirtimeHeld; // packets not sent because the hour's airtime was used up
    uint8_t loraAirtimeUsed;  // percent of the last hour spent sending, rounded up
    int16_t loraRssi;
    int8_t loraSnr;
    uint32_t tcpConnects;
    uint32_t exceptions;
    uint32_t linkRequestsDropped; // inbound link requests left unanswered because too many came in
    uint8_t queued;
    char propagationNode[33]; // the one in use, empty for none
    uint8_t propagationHops;
    bool propagationProven;   // it has taken a message or answered a collection before
    uint32_t propagationCost; // the stamp it asks for, in bits
    uint32_t held, collected;
    const char *syncResult;   // how the last collection went
    /// The network stamp that goes with every announce (RNS 1.6.2 hears no announce without one): what it is
    /// worth in 1/256 of a bit, 0 while there is none; whether the search still runs (for the first one, or
    /// for a better one); and how many candidates it has tried.
    uint16_t stampValue;
    bool stampWorking;
    uint64_t stampTries;
};

/**
 * Starts Reticulum. identity is the 64-byte private key kept by the caller, or null to make one:
 * either way the key in use is written to identityOut, and *created says whether it is new.
 */
bool start(const Config &config, const Events &events, const uint8_t *identity, uint8_t identityOut[IDENTITY_LEN],
           bool *created);
void stop();
bool running();
/// One pass: interfaces, Reticulum's jobs, the outbound message.
void loop();
/// Queues a text for an LXMF destination. False: the queue is full or nothing is running.
bool send(const uint8_t to[HASH_LEN], const char *text, uint32_t id);
/// Announces on the next pass.
void announce();
void setName(const char *name);
void setSharePosition(bool share);
void status(Status &out);
/// Whether a path to the destination is known, and how many hops it has.
bool pathTo(const uint8_t hash[HASH_LEN], uint8_t *hops);
/// Asks the network for a path to the destination; the answer shows in pathTo() some seconds later.
void requestPath(const uint8_t hash[HASH_LEN]);
/// A paper message: the text, signed and encrypted for the destination, as an lxm:// address to show as a QR
/// code or to write down. Whoever scans it into an LXMF program delivers it. Returns its length, 0 when the
/// destination's identity is not known yet or the buffer is too small.
size_t paper(const uint8_t to[HASH_LEN], const char *text, char *out, size_t capacity);
/// Collects what the propagation node holds for this device, on the next pass.
void collect();
/// Writes what is worth keeping across a restart (paths, known destinations).
void persist();
/// How many announces went out since the start.
uint32_t announcesSent();

} // namespace jinxrns
