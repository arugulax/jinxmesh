#pragma once
/*
 * JinxMesh on MeshCore: the firmware's side of the MeshCore backend. The keyboard view goes on talking to the
 * firmware in Meshtastic's own messages; here they are turned into MeshCore's and back:
 *
 *   a contact (an advert heard)   ->  a node (number: four bytes of its public key; name: the advertised name)
 *   a message to this device      ->  a direct text message from that node
 *   a channel                     ->  a channel: the same slot, MeshCore's key made from the slot's key
 *   a channel message             ->  a text message on that channel
 *   anything else the view sends  ->  a datagram of this firmware's own kind, on private channels and to
 *                                     single contacts only: TAK packets, waypoints, team invitations
 */
#include "mesh/generated/meshtastic/mesh.pb.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// What the view shows about the MeshCore side. Text fields are terminated.
typedef struct {
    uint8_t running;
    uint8_t radio_online;
    uint8_t radio_heard;
    char key[65]; // the public key others know this device by, 64 hex digits
    char name[33];
    uint32_t frequency_hz, bandwidth_hz;
    uint8_t spreading_factor, coding_rate;
    int8_t power_dbm;
    uint32_t contacts;
    uint32_t adverts_sent, adverts_received;
    uint32_t sent, delivered, failed, received;
    uint32_t rx, tx, crc_errors;
    int16_t rssi;
    int8_t snr;
    uint8_t queued;
    uint32_t advert_s;      // seconds between flooded adverts, 0: only when asked
    uint8_t share_position; // the own position goes into the adverts
    uint32_t airtime_ms;
    uint8_t region_chosen; // 0: the user has not said where the device is, and the radio is off
    uint8_t path_hash_size; // bytes per hop in the path of what is flooded: 1, 2 or 3
    char scope[32];         // the region everything flooded is marked for, without the "#"; empty: none
} jinxmesh_mc_status_t;

/// 1 when filled, 0 when this build has no MeshCore.
int jinxmesh_mc_status(jinxmesh_mc_status_t *out);
/// An advert now: flood 0 to the neighbors, 1 through the mesh. 1 when asked.
int jinxmesh_mc_advert(int flood);
/// The public key behind a node number, as 64 hex digits, and what kind of contact it is (1 chat, 2 repeater,
/// 3 room, 4 sensor). 1 when known.
int jinxmesh_mc_contact(uint32_t node, char key[65], uint8_t *type, uint8_t *path_hops);
/// Forgets the path to the node: the next message finds a new one. 1 when done.
int jinxmesh_mc_reset_path(uint32_t node);
/// Removes the contact. 1 when done.
int jinxmesh_mc_forget(uint32_t node);
/// The whole name of a channel slot, up to 31 bytes: the firmware's channel record holds 11. Returns 1 when it
/// is longer than what the record holds, 0 otherwise (name is the record's then, or untouched for no channel).
int jinxmesh_mc_channel_name(uint8_t index, char name[33]);
/// The link MeshCore's apps add a channel from (docs/qr_codes.md there): meshcore://channel/add?name=...&secret=...
/// 0 for no channel, a key that is not 16 bytes, or too little room.
int jinxmesh_mc_channel_url(uint8_t index, char *url, size_t capacity);
/// The link MeshCore's apps add a contact from: this device for node 0 or its own number, else that contact.
int jinxmesh_mc_contact_url(uint32_t node, char *url, size_t capacity);
/// Sets one of: name, frequency_hz, bandwidth_hz, spreading_factor, coding_rate, power_dbm, advert_s,
/// share_position, path_hash_size (1 to 3), scope (a region's name, or empty), channel_name_<slot> (the whole
/// name of a channel whose record holds only its start). Kept in /prefs/mc.cfg; the radio settings take effect
/// at the next start, the others at once. 1 when taken.
int jinxmesh_mc_set(const char *key, const char *value);

#ifdef __cplusplus
}
#endif
