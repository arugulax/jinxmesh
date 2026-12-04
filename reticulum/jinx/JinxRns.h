#pragma once

/*
 * JinxMesh on Reticulum: the firmware's side of the Reticulum backend. The keyboard view goes on talking to
 * the firmware in Meshtastic's own messages; here they are turned into LXMF and back:
 *
 *   an announced LXMF address   ->  a node (number: four bytes of the address; name: the announced name)
 *   an LXMF message             ->  a direct text message from that node
 *   a direct text message sent  ->  an LXMF message, with "sent", "delivered" or "failed" coming back as
 *                                   the routing answers the view already shows
 *
 * There are no channels: Reticulum has no shared-key broadcast.
 */

#include "mesh/generated/meshtastic/mesh.pb.h"
#include <stdint.h>

#include "jinx/JinxBackend.h"

#ifdef __cplusplus
extern "C" {
#endif

/// What the view shows about the Reticulum side. Text fields are terminated.
typedef struct {
    uint8_t running;
    uint8_t tcp_online;
    uint8_t lora_online;
    uint8_t lora_heard;
    char address[33];  // the LXMF address others write to, 32 hex digits
    char identity[33]; // the identity's hash
    char name[33];
    char tcp_host[64];
    uint16_t tcp_port;
    uint32_t frequency_hz, bandwidth_hz;
    uint8_t spreading_factor, coding_rate;
    int8_t power_dbm;
    uint32_t paths, peers;
    uint32_t announces_sent, announces_received;
    uint32_t sent, delivered, failed, received, rejected;
    int16_t lora_rssi;
    int8_t lora_snr;
    uint8_t queued;
    uint8_t lora_enabled; // wanted by the settings; lora_online says whether the radio answers
    uint32_t announce_s;  // seconds between announces, 0: only at the start
    uint8_t transport;    // forwards for others
    char pnode[33];       // the propagation node in use, empty for none
    uint8_t pnode_hops, pnode_cost;
    uint8_t pnode_mode;   // 0 none, 1 the nearest heard, 2 set by hand
    uint32_t sync_s;      // seconds between collections from a node set by hand, 0: only when asked
    uint32_t held, collected;
    char sync_result[48]; // how the last collection went
    uint8_t share_position; // the own position goes with every message
    char lora_network[33], tcp_network[33]; // network names; the passphrases are never given out
    uint8_t lora_closed, tcp_closed;        // the interface takes only packets of its network
    uint8_t lora_has_passphrase, tcp_has_passphrase;
    // The network stamp that goes with every announce; nodes on RNS 1.6.2 and later hear none without it.
    uint16_t stamp_value;   // what it is worth, in 1/256 of a bit; 0 while there is none yet
    uint8_t stamp_working;  // the search still runs: for the first stamp, or for a better one
    uint32_t stamp_tries_k; // candidates tried so far, in thousands
    uint8_t pnode_proven;   // the propagation node in use has taken a message or answered a collection before
    uint8_t airtime_limit;  // percent of any hour the LoRa radio may send; 0: no limit
    uint8_t airtime_used;   // percent of the last hour it did send
    uint32_t airtime_held;  // packets not sent because the limit was reached
    uint32_t link_requests_dropped; // inbound link requests left unanswered because too many came in
} jinxmesh_rns_status_t;

/// 1 when filled, 0 when this build has no Reticulum.
int jinxmesh_rns_status(jinxmesh_rns_status_t *out);
/// Announces now. 1 when asked.
int jinxmesh_rns_announce(void);
/// The LXMF address behind a node number, as 32 hex digits. 1 when known.
int jinxmesh_rns_peer_address(uint32_t node, char out[33]);
/// A paper message for the node: an lxm:// address holding the text, signed and encrypted, to show as a QR code.
/// Its length; 0 when the node's identity is not known yet or it does not fit.
int jinxmesh_rns_paper(uint32_t node, const char *text, char *out, unsigned capacity);
/// Collects what the propagation node holds for this device. 1 when asked.
int jinxmesh_rns_collect(void);
/// Whether a path to the node is known, and its hops. 1 when known.
int jinxmesh_rns_path(uint32_t node, uint8_t *hops);
/// Asks the network for a path to the node. 1 when asked.
int jinxmesh_rns_find_path(uint32_t node);
/// Adds a peer by its address (32 hex digits, angle brackets allowed) and an optional name; *node gets its
/// number. 1 when added or already there.
int jinxmesh_rns_add_peer(const char *address, const char *name, uint32_t *node);
/// Sets one of: name, tcp_host, tcp_port, lora, frequency_hz, bandwidth_hz, spreading_factor, coding_rate,
/// power_dbm, airtime_percent (0 to 100, or "auto": the region's duty cycle), announce_s, transport, pnode (an address, "auto" or "none"), sync_s, share_position, lora_network, lora_passphrase, tcp_network, tcp_passphrase. Kept in /prefs/rns.cfg; all but the name take effect at the next start. 1 when taken.
int jinxmesh_rns_set(const char *key, const char *value);

#ifdef __cplusplus
}
#endif
