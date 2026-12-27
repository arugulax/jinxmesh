#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#include "graphics/common/ViewController.h"
#include "graphics/driver/DisplayDriver.h"
#include "graphics/view/TFT/KeyboardViewKit.h"
#include "graphics/view/TFT/KeyboardView_320x240.h"
#include "meshtastic/apponly.pb.h"
#include "meshtastic/atak.pb.h"
#include "meshtastic/channel.pb.h"
#include "storage/IStorage.h"
#include "util/GeoMath.h"
#include "util/ILog.h"
#include "util/macaron_Base64.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <pb_decode.h>

#define ZSTD_STATIC_LINKING_ONLY // for a decoder that takes its memory from where it is told
extern "C" {
#include "../../../zstd/zstd.h"
extern const unsigned int kbview_tak_dict_size;
extern const unsigned char kbview_tak_dict[];
}
#if defined(ARCH_ESP32)
#include <esp_heap_caps.h>
#endif
#include <pb_encode.h>

using namespace kbview;

/**
 * Team: TAK on the mesh. With TAK mode on, the device reports its position as a TAK team member (the firmware
 * does that, see jinxmesh_tak_set()), and the TAK packets of others are read here: who is on the team, where,
 * in which color, and who raised an alarm. They are Meshtastic's own TAK packets (meshtastic/atak.proto,
 * TAKPacketV2 on the ATAK_PLUGIN_V2 port), the ones the ATAK plugin and the Meshtastic apps speak.
 *
 * A packet starts with one byte that says how the rest is packed (WIRE_FORMAT.md of TAKPacket-SDK). 0xFF: as
 * it is, which is what trackers and this firmware send. 0: a zstd frame without its first four bytes,
 * compressed with the dictionary of tak/, which is what phones send. Aircraft tracks (dictionary 1) and
 * messages cut into fragments (0xFE) are not read; they are counted.
 */

namespace
{

constexpr size_t c_maxMembers = 64;
constexpr uint32_t c_staleSecs = 15 * 60; // a member not heard for this long is shown as stale
constexpr size_t c_homeRows = 4;          // members listed on the TAK screen
// the ranges of the plot on the TAK screen, in meters; the first is "everyone"
const uint32_t c_plotRanges[] = {0, 250, 500, 1000, 2500, 5000, 10000, 25000, 50000, 100000};
constexpr uint8_t c_plotRangeCount = sizeof(c_plotRanges) / sizeof(c_plotRanges[0]);
constexpr size_t c_chatMax = 120;         // bytes of a chat message, so that the packet fits one frame
// An alarm is shown every time, but it sounds and wakes the screen at most this often: once per member, and
// once for all of them, so that neither one node that repeats itself nor many nodes at once keep the device busy.
constexpr uint32_t c_alarmMemberMs = 5 * 60 * 1000, c_alarmAnyMs = 20 * 1000;

// the teams of TAK, in the order of meshtastic_Team; the colors are those ATAK draws them in
const struct {
    const char *name;
    uint32_t color;
} c_teams[] = {{"Cyan (default)", 0x00FFFF}, {"White", 0xFFFFFF},     {"Yellow", 0xFFFF00}, {"Orange", 0xFF7700},
               {"Magenta", 0xFF00FF},        {"Red", 0xFF0000},       {"Maroon", 0x7F0000}, {"Purple", 0x7F007F},
               {"Dark blue", 0x00007F},      {"Blue", 0x0000FF},      {"Cyan", 0x00FFFF},   {"Teal", 0x007F7F},
               {"Green", 0x00FF00},          {"Dark green", 0x007F00}, {"Brown", 0xA0714F}};
constexpr uint8_t c_teamCount = sizeof(c_teams) / sizeof(c_teams[0]);

// in the order of meshtastic_MemberRole
const char *const c_roles[] = {"Team member (default)", "Team member", "Team lead", "HQ",  "Sniper",
                               "Medic",                 "Forward observer", "RTO", "K9"};
constexpr uint8_t c_roleCount = sizeof(c_roles) / sizeof(c_roles[0]);

constexpr size_t c_unpackedMax = 4096; // what a packet may unpack to, by the wire format

// the decoder keeps about 96 KB: on the device that is taken from the PSRAM, and only once a phone was heard
void *zstdAlloc(void *, size_t size)
{
#if defined(ARCH_ESP32)
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return malloc(size);
#endif
}

void zstdFree(void *, void *address)
{
    free(address);
}

/**
 * Unpacks the body of a compressed packet into out; 0 when it is not a sound frame or too large.
 */
size_t unpack(const uint8_t *body, size_t length, uint8_t *out)
{
    static ZSTD_DCtx *decoder = nullptr;
    static uint8_t frame[4 + 256];
    if (length > sizeof(frame) - 4)
        return 0;
    if (!decoder)
        decoder = ZSTD_createDCtx_advanced(ZSTD_customMem{zstdAlloc, zstdFree, nullptr});
    if (!decoder)
        return 0;
    // the four bytes every zstd frame starts with are not sent
    memcpy(frame, "\x28\xB5\x2F\xFD", 4);
    memcpy(frame + 4, body, length);
    const size_t size = ZSTD_decompress_usingDict(decoder, out, c_unpackedMax, frame, length + 4, kbview_tak_dict, kbview_tak_dict_size);
    return ZSTD_isError(size) ? 0 : size;
}

/**
 * What this view takes from a TAK packet. The packets are read here field by field and not with the reader
 * made from the definition: that one gives every text a fixed length and refuses the whole packet when one
 * is longer, and the ids of chat messages that ATAK sends are longer than the length they were given.
 */
struct TakFields {
    char callsign[32] = "";
    uint8_t team = 0, role = 0, battery = 0;
    int32_t latitude = 0, longitude = 0, altitude = 0;
    uint32_t payload = 0; // the number of the field that holds what the packet is about; 0: a position report
    char chat[201] = "";
    char chatTo[64] = "";
    uint8_t alert = 0;
};

// one piece of the wire format of protobuf: fields, each a number, a kind and a value
struct Wire {
    const uint8_t *at, *end;
    bool ok = true;

    uint64_t varint(void)
    {
        uint64_t value = 0;
        for (int shift = 0; shift < 64 && at < end; shift += 7) {
            const uint8_t byte = *at++;
            value |= (uint64_t)(byte & 0x7F) << shift;
            if (!(byte & 0x80))
                return value;
        }
        ok = false;
        return 0;
    }

    // the bytes of a field that has a length; an empty piece when the length is not there
    Wire piece(void)
    {
        const uint64_t length = varint();
        if (!ok || length > (uint64_t)(end - at)) {
            ok = false;
            return Wire{end, end};
        }
        const Wire out{at, at + length};
        at += length;
        return out;
    }

    void text(char *out, size_t capacity)
    {
        const Wire bytes = piece();
        const size_t length = std::min<size_t>((size_t)(bytes.end - bytes.at), capacity - 1);
        memcpy(out, bytes.at, length);
        out[length] = 0;
    }

    void skip(uint32_t kind)
    {
        if (kind == 0)
            varint();
        else if (kind == 2)
            piece();
        else if (kind == 1 || kind == 5)
            at = (size_t)(end - at) >= (kind == 1 ? 8u : 4u) ? at + (kind == 1 ? 8 : 4) : (ok = false, end);
        else
            ok = false; // groups are not used by anything current
    }

    int32_t fixed32(void)
    {
        if (end - at < 4) {
            ok = false;
            return 0;
        }
        const uint32_t value = (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
        at += 4;
        return (int32_t)value;
    }
};

/**
 * Reads a TAKPacketV2. False: the bytes are not a sound message.
 */
bool readTak(const uint8_t *bytes, size_t length, TakFields &out)
{
    Wire wire{bytes, bytes + length};
    while (wire.ok && wire.at < wire.end) {
        const uint64_t key = wire.varint();
        const uint32_t field = (uint32_t)(key >> 3), kind = (uint32_t)(key & 7);
        if (field == meshtastic_TAKPacketV2_callsign_tag && kind == 2) {
            wire.text(out.callsign, sizeof(out.callsign));
        } else if (field == meshtastic_TAKPacketV2_team_tag && kind == 0) {
            out.team = (uint8_t)std::min<uint64_t>(wire.varint(), 14);
        } else if (field == meshtastic_TAKPacketV2_role_tag && kind == 0) {
            out.role = (uint8_t)std::min<uint64_t>(wire.varint(), 8);
        } else if (field == meshtastic_TAKPacketV2_latitude_i_tag && kind == 5) {
            out.latitude = wire.fixed32();
        } else if (field == meshtastic_TAKPacketV2_longitude_i_tag && kind == 5) {
            out.longitude = wire.fixed32();
        } else if (field == meshtastic_TAKPacketV2_altitude_tag && kind == 0) {
            const uint32_t zigzag = (uint32_t)wire.varint();
            out.altitude = (int32_t)(zigzag >> 1) ^ -(int32_t)(zigzag & 1);
        } else if (field == meshtastic_TAKPacketV2_battery_tag && kind == 0) {
            out.battery = (uint8_t)std::min<uint64_t>(wire.varint(), 255);
        } else if (field == meshtastic_TAKPacketV2_chat_tag && kind == 2) {
            out.payload = field;
            Wire chat = wire.piece();
            while (chat.ok && chat.at < chat.end) {
                const uint64_t inner = chat.varint();
                if ((inner >> 3) == meshtastic_GeoChat_message_tag && (inner & 7) == 2)
                    chat.text(out.chat, sizeof(out.chat));
                else if ((inner >> 3) == meshtastic_GeoChat_to_tag && (inner & 7) == 2)
                    chat.text(out.chatTo, sizeof(out.chatTo));
                else
                    chat.skip((uint32_t)(inner & 7));
            }
            wire.ok = wire.ok && chat.ok;
        } else if (field == meshtastic_TAKPacketV2_emergency_tag && kind == 2) {
            out.payload = field;
            Wire alert = wire.piece();
            while (alert.ok && alert.at < alert.end) {
                const uint64_t inner = alert.varint();
                if ((inner >> 3) == meshtastic_EmergencyAlert_type_tag && (inner & 7) == 0)
                    out.alert = (uint8_t)std::min<uint64_t>(alert.varint(), 255);
                else
                    alert.skip((uint32_t)(inner & 7));
            }
            wire.ok = wire.ok && alert.ok;
        } else {
            // every other thing a packet can be about has a field from 31 on: note which, and pass over it
            if (field >= meshtastic_TAKPacketV2_chat_tag && kind == 2)
                out.payload = field;
            wire.skip(kind);
        }
    }
    return wire.ok;
}

const char *roleName(uint8_t role)
{
    return role == 0 || role >= c_roleCount ? "Team member" : c_roles[role];
}

const char *takAlertName(uint8_t type)
{
    switch (type) {
    case meshtastic_EmergencyAlert_Type_Type_Alert911:
        return "911 alert";
    case meshtastic_EmergencyAlert_Type_Type_RingTheBell:
        return "Send alert bell";
    case meshtastic_EmergencyAlert_Type_Type_InContact:
        return "In contact";
    case meshtastic_EmergencyAlert_Type_Type_GeoFenceBreached:
        return "Geofence breached";
    default:
        return "Alert";
    }
}

} // namespace

namespace
{

// the rows of the Team screen, in their order; the invitation is only there while one waits
enum TeamRow : uint8_t { RowInvitation, RowMode, RowColor, RowRole, RowChannel, RowInvite, RowQr, RowSave, RowLoad };

constexpr size_t c_teamVisible = 7;
const char *const c_teamFile = "/apps/team/team.cfg";
// Builds before the link (and the MeshCore build, whose air has no such link) hand a channel over as a packet on
// the private port: one of these marks, then the channel's settings. Still read, no longer sent on Meshtastic.
const char c_inviteMark[] = {'J', 'X', 'T', '1'};  // what an invitation to a team starts with, before the channel
const char c_channelMark[] = {'J', 'X', 'C', '1'}; // and a channel that is shared, nothing more
// On Meshtastic a channel is handed over as a direct message that holds the link every Meshtastic app opens
// (a ChannelSet behind "#", "add=true": the channel is added, nothing is replaced). The words before the link
// are for whoever reads it in an app; this view reads from them whether it is an invitation to a team.
const char c_linkHead[] = "https://meshtastic.org/e/";
const char c_teamWords[] = "TAK team # ";
const char c_channelWords[] = "Channel # ";

// the link is read by MeshtasticView::readChannelLink(), which the controller uses as well

/**
 * Coordinates as exact as a channel shares positions (the bits of its position precision), the way the radio
 * does it for a position report: the low bits are cut and the middle of what is left is given.
 */
int32_t coarse(int32_t coordinate, uint32_t precision)
{
    if (precision == 0 || precision >= 32)
        return coordinate;
    const uint32_t cut = (uint32_t)coordinate & (UINT32_MAX << (32 - precision));
    return (int32_t)(cut + (1UL << (31 - precision)));
}

} // namespace

// of the firmware (src/jinx/JinxTak.cpp); a firmware without it has no TAK mode
extern "C" void jinxmesh_tak_set(uint8_t on, uint8_t team, uint8_t role) __attribute__((weak));
// the channel the firmware sends the TAK position on; a firmware without it uses the first that shares the position
extern "C" void jinxmesh_tak_channel(int channel) __attribute__((weak));

uint32_t KeyboardView_320x240::teamColor(uint8_t team)
{
    return c_teams[team < c_teamCount ? team : 0].color;
}

/**
 * Tells the firmware the mode, the team and the role: at the start and whenever one of them changes.
 */
void KeyboardView_320x240::applyTak(void)
{
    // The position of a team member goes out on the team's channel and on no other. The channel that was chosen
    // is passed as it is, also before the radio has sent its channels: the firmware sends nothing on a channel
    // that is not there or shares no position, where a guess could put the position on the public channel.
    if (jinxmesh_tak_channel && !mcBuild() && !rnsBuild())
        jinxmesh_tak_channel(prefs.takChannel < c_max_channels ? prefs.takChannel : -1);
    if (jinxmesh_tak_set)
        jinxmesh_tak_set(prefs.takMode, prefs.takTeam, prefs.takRole);
    // the mode has its own backdrop
    const bool look = prefs.takMode && takAvailable();
    if (look != c_takLook) {
        c_takLook = look;
        setTheme(prefs.light);
        dirty = urgent = true;
    }
    if (!prefs.takMode)
        takTiles = false;
}

bool KeyboardView_320x240::takAvailable(void) const
{
    return jinxmesh_tak_set != nullptr && !rnsBuild();
}

/**
 * A TAK packet came in. A position report makes or refreshes a team member, and puts the node on the map
 * where the member is; an alarm marks the member and is announced; a chat message goes to the channel's chat.
 */
void KeyboardView_320x240::handleTak(const meshtastic_MeshPacket &p)
{
    if (!prefs.takMode || p.from == ownNode || p.decoded.payload.size < 2)
        return;
    // With a channel chosen for the team, the team is whoever has that channel's key. A packet that came on
    // another channel is not the team's: the public channel's key is everyone's, and a packet under it can
    // name any node as its sender. One that was encrypted to this device alone is its sender's for certain.
    if (prefs.takChannel < c_max_channels && channelInfo[prefs.takChannel].enabled && p.channel != prefs.takChannel &&
        !(p.pki_encrypted && p.to == ownNode))
        return;
    const uint8_t flags = p.decoded.payload.bytes[0];
    const uint8_t *body = p.decoded.payload.bytes + 1;
    size_t length = p.decoded.payload.size - 1;
    static uint8_t unpacked[c_unpackedMax];
    if (flags != 0xFF) {
        // 0xFE and 0xFD are tested before the dictionary is read from the byte, as the wire format demands
        length = flags >= 0xFD || (flags & 0x3F) != 0 ? 0 : unpack(body, length, unpacked);
        if (!length) {
            takUnread++;
            dirty = true;
            return;
        }
        body = unpacked;
    }
    TakFields packet;
    if (!readTak(body, length, packet)) {
        ILOG_WARN("TAK packet of %08x not understood", (unsigned)p.from);
        takUnread++;
        return;
    }

    auto it = takMembers.find(p.from);
    if (it == takMembers.end()) {
        if (takMembers.size() >= c_maxMembers) {
            // the one heard longest ago makes room
            auto oldest = std::min_element(takMembers.begin(), takMembers.end(),
                                           [](const auto &a, const auto &b) { return a.second.heard < b.second.heard; });
            takMembers.erase(oldest);
        }
        it = takMembers.emplace(p.from, TakMember{}).first;
    }
    TakMember &member = it->second;
    member.heard = validTime(p.rx_time) ? p.rx_time : now();
    // the callsign is that of a position report: an alarm carries its own name ("NAME-Alert"), a chat message none
    if (packet.callsign[0] && packet.payload == 0)
        member.callsign = std::string(packet.callsign).substr(0, 24);
    if (packet.team)
        member.team = packet.team;
    if (packet.role)
        member.role = packet.role;

    switch (packet.payload) {
    case meshtastic_TAKPacketV2_emergency_tag: {
        const uint8_t type = packet.alert;
        if (type == meshtastic_EmergencyAlert_Type_Type_Cancel) {
            if (member.alert)
                toast((takName(p.from) + " canceled the alert").c_str(), 4000);
            member.alert = 0;
        } else if (member.alert != type || !type) {
            member.alert = type ? type : (uint8_t)meshtastic_EmergencyAlert_Type_Type_Custom;
            toast((std::string(takAlertName(member.alert)) + ": " + takName(p.from)).c_str(), 6000);
            // anyone who has the channel can raise an alarm, so how often it may sound is limited
            static uint32_t sounded = 0;                 // the tick an alarm last sounded at; 0: never
            static std::map<uint32_t, uint32_t> alarmed; // and for each node, by its number
            const uint32_t tick = lv_tick_get() ? lv_tick_get() : 1;
            if (alarmed.size() > 2 * c_maxMembers)
                alarmed.clear(); // more senders than a team has: start over, the limit for all still holds
            uint32_t &last = alarmed[p.from];
            if ((!last || tick - last >= c_alarmMemberMs) && (!sounded || tick - sounded >= c_alarmAnyMs)) {
                last = sounded = tick;
                ILOG_INFO("TAK alarm of %08x sounds", (unsigned)p.from);
                playAlarm();
                if (screenOff)
                    displaydriver->forceWakeup();
            }
        }
        break;
    }
    case meshtastic_TAKPacketV2_chat_tag: {
        // A chat message of TAK reads like any other message. To everyone ("All Chat Rooms", or no recipient) it
        // is a message of the channel it came on; to this device (TAK names it "!" and its node number) it is a
        // direct message; to anyone else it is not ours to show. Receipts carry no text.
        char self[12];
        snprintf(self, sizeof(self), "!%08x", (unsigned)ownNode);
        const bool toAll = !packet.chatTo[0] || !strcmp(packet.chatTo, "All Chat Rooms");
        const bool toMe = !toAll && !strcmp(packet.chatTo, self);
        if (packet.chat[0] && (toMe || (toAll && p.channel < c_max_channels))) {
            uint32_t time = member.heard;
            const uint32_t to = toMe ? ownNode : UINT32_MAX;
            const uint8_t channel = toMe ? 0 : p.channel;
            newTextMessage(p.from, to, channel, packet.chat, time, p.id, 0);
            // and it is kept like one: the log is what brings messages back after a restart
            if (!takDemo)
                controller->storeTextMessage(p.from, to, channel, time, p.id, packet.chat);
        }
        break;
    }
    case 0:
        // a position report: the packet is nothing but where the member is
        if (packet.latitude != 0 || packet.longitude != 0) {
            member.battery = packet.battery;
            member.hasBattery = packet.battery > 0 && packet.battery <= 100;
            // ATAK writes 9,999,999 for "no altitude"
            updatePosition(p.from, packet.latitude, packet.longitude, packet.altitude > 100000 ? 0 : packet.altitude, 0, 32);
        }
        break;
    default:
        break; // markers, shapes, routes and the rest are not shown yet
    }
    dirty = true;
}

// a member's callsign, or the node's name while none was heard
std::string KeyboardView_320x240::takName(uint32_t nodeNum) const
{
    const auto it = takMembers.find(nodeNum);
    return it != takMembers.end() && !it->second.callsign.empty() ? it->second.callsign : chatName(nodeNum);
}

/**
 * The members in the order of the roster: who raised an alarm, then by distance, then those without a position.
 */
std::vector<uint32_t> KeyboardView_320x240::takRoster(void) const
{
    const NodeRecord *own = nodeStore.find(ownNode);
    const bool here = own && own->position.hasCoordinates();
    struct Entry {
        uint32_t node;
        bool alert;
        double meters;
    };
    std::vector<Entry> entries;
    for (const auto &[nodeNum, member] : takMembers) {
        const NodeRecord *node = nodeStore.find(nodeNum);
        double meters = 1e12;
        if (here && node && node->position.hasCoordinates())
            meters = geo::leg(own->position.latitude, own->position.longitude, node->position.latitude, node->position.longitude).meters;
        entries.push_back(Entry{nodeNum, member.alert != 0, meters});
    }
    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        return a.alert != b.alert ? a.alert : a.meters != b.meters ? a.meters < b.meters : a.node < b.node;
    });
    std::vector<uint32_t> roster;
    for (const Entry &entry : entries)
        roster.push_back(entry.node);
    return roster;
}

size_t KeyboardView_320x240::takAlerts(void) const
{
    size_t count = 0;
    for (const auto &[nodeNum, member] : takMembers)
        count += member.alert != 0;
    return count;
}

/**
 * The Team tile: the nearest member and how far, or who raised an alarm; the badge counts the alarms.
 */
KeyboardView_320x240::TileView KeyboardView_320x240::teamTile(void) const
{
    TileView view;
    if (!prefs.takMode) {
        view.value = "Off";
        view.sub = "OK: TAK mode";
        return view;
    }
    const std::vector<uint32_t> roster = takRoster();
    view.badge = (uint32_t)takAlerts();
    if (roster.empty()) {
        view.value = "No one";
        view.sub = "Listening";
        return view;
    }
    const uint32_t first = roster.front();
    const TakMember &member = takMembers.at(first);
    view.value = takName(first);
    view.accent = member.alert != 0;
    if (member.alert) {
        view.sub = takAlertName(member.alert);
    } else {
        const NodeRecord *own = nodeStore.find(ownNode), *node = nodeStore.find(first);
        char buf[32];
        if (own && node && own->position.hasCoordinates() && node->position.hasCoordinates()) {
            const geo::Leg leg = geo::leg(own->position.latitude, own->position.longitude, node->position.latitude, node->position.longitude);
            char distance[16];
            geo::distanceText(leg.meters, imperialUnits(), distance, sizeof(distance));
            snprintf(buf, sizeof(buf), "%s %s", distance, geo::cardinal(leg.bearing));
            view.sub = buf;
        } else {
            snprintf(buf, sizeof(buf), "%u on the team", (unsigned)roster.size());
            view.sub = buf;
        }
    }
    return view;
}

/**
 * Team members for the demo data. They come in as packets, encoded here and read by handleTak(), so the demo
 * goes the way the mesh does.
 */
void KeyboardView_320x240::demoTeam(void)
{
    static meshtastic_TAKPacketV2 packet;
    const bool mode = prefs.takMode;
    prefs.takMode = true;
    takDemo = getenv("KBVIEW_TAK_STORE") == nullptr; // demo messages are not kept, or every start would add them again
    const auto feed = [this](uint32_t from, const char *callsign, meshtastic_Team team, meshtastic_MemberRole role, int32_t lat,
                             int32_t lon, uint8_t battery, uint8_t alert) {
        packet = meshtastic_TAKPacketV2_init_zero;
        strncpy(packet.callsign, callsign, sizeof(packet.callsign) - 1);
        packet.team = team;
        packet.role = role;
        packet.latitude_i = lat;
        packet.longitude_i = lon;
        packet.battery = battery;
        if (alert) {
            packet.which_payload_variant = meshtastic_TAKPacketV2_emergency_tag;
            packet.payload_variant.emergency.type = (meshtastic_EmergencyAlert_Type)alert;
        }
        meshtastic_MeshPacket mesh = meshtastic_MeshPacket_init_zero;
        mesh.from = from;
        mesh.to = UINT32_MAX;
        mesh.channel = prefs.takChannel < c_max_channels ? prefs.takChannel : 0; // the team's channel, else the first
        mesh.rx_time = now() - 120;
        mesh.which_payload_variant = meshtastic_MeshPacket_decoded_tag;
        mesh.decoded.portnum = meshtastic_PortNum_ATAK_PLUGIN_V2;
        mesh.decoded.payload.bytes[0] = 0xFF;
        pb_ostream_t stream = pb_ostream_from_buffer(mesh.decoded.payload.bytes + 1, sizeof(mesh.decoded.payload.bytes) - 1);
        if (!pb_encode(&stream, &meshtastic_TAKPacketV2_msg, &packet))
            return;
        mesh.decoded.payload.size = (pb_size_t)(stream.bytes_written + 1);
        handleTak(mesh);
    };
    feed(0x4bf2a7b8, "MAPLE-6", meshtastic_Team_Yellow, meshtastic_MemberRole_TeamLead, 442655000, -725540000, 78, 0);
    feed(0x4b9cc0ff, "BARN-2", meshtastic_Team_Green, meshtastic_MemberRole_Medic, 442500000, -725700000, 41, 0);
    feed(0x4b7fd1ae, "RIDGE-1", meshtastic_Team_Cyan, meshtastic_MemberRole_RTO, 442447600, -725379500, 93, 0);
    if (getenv("KBVIEW_TAK_GOLDEN")) {
        // on request, two packets as a phone sends them, compressed, from TAKPacket-SDK's test data: a position
        // report ("pli_basic") and a chat message ("geochat_simple"); they check the way through the decoder
        static const uint8_t compressed[] = {0x00,0x00,0x48,0x25,0x01,0x00,0xA8,0x6E,0x6F,0x64,0x65,0x35,0x20,0xFE,0xBE,0x13,0x3D,0x80,0x85,0x12,0xC0,0x40,0x2B,0x72,0x7A,0x80,0x01,0x2D,0x04,0xC0,0x2D,0xA5,0x98,0xB3,0xE2,0xEB,0x09,0x6E,0x75,0x38,0x49,0x03};
        meshtastic_MeshPacket mesh = meshtastic_MeshPacket_init_zero;
        mesh.from = 0x4be6c36a;
        mesh.to = UINT32_MAX;
        mesh.channel = prefs.takChannel < c_max_channels ? prefs.takChannel : 0; // the team's channel, else the first
        mesh.rx_time = now() - 300;
        mesh.which_payload_variant = meshtastic_MeshPacket_decoded_tag;
        mesh.decoded.portnum = meshtastic_PortNum_ATAK_PLUGIN_V2;
        memcpy(mesh.decoded.payload.bytes, compressed, sizeof(compressed));
        mesh.decoded.payload.size = sizeof(compressed);
        handleTak(mesh);
        // and a chat message of the same test data, which lands in the first channel's chat
        static const uint8_t chat[] = {0x00,0x00,0x48,0xDD,0x01,0x00,0xC0,0x80,0xEE,0xBE,0x13,0x3D,0xB0,0x7D,0x12,0xC0,0x40,0x2B,0x30,0x0A,0x21,0x2C,0x20,0x0B,0x54,0x45,0x53,0x54,0x2D,0x30,0x31,0x0A,0xF0,0x49,0x16,0xA4,0x18,0xE1,0x4C,0x25,0x63,0x60,0x61,0x87,0x9A,0x99,0x6D,0xDC,0x97,0x9E,0x70,0x05,0x1A,0x4E,0x33,0x2F,0x07,0x66,0x51,0xA4,0xE3,0xBE,0xFA,0x4C,0x07};
        mesh.id = 0x7a4b0001;
        memcpy(mesh.decoded.payload.bytes, chat, sizeof(chat));
        mesh.decoded.payload.size = sizeof(chat);
        handleTak(mesh);
    }
    prefs.takMode = mode;
    takDemo = false;
    if (getenv("KBVIEW_TAK_INVITE")) {
        // an invitation, as another device sends it: a channel "Ridge" with a key made up here
        meshtastic_ChannelSettings settings = meshtastic_ChannelSettings_init_zero;
        strncpy(settings.name, "Ridge", sizeof(settings.name) - 1);
        settings.psk.size = 32;
        for (uint8_t i = 0; i < 32; i++)
            settings.psk.bytes[i] = (uint8_t)(0x40 + i * 7);
        meshtastic_MeshPacket invite = meshtastic_MeshPacket_init_zero;
        invite.from = 0x4b7fd1ae;
        invite.to = ownNode;
        invite.pki_encrypted = true;
        invite.which_payload_variant = meshtastic_MeshPacket_decoded_tag;
        // KBVIEW_TAK_INVITE=<a text with a channel link>: a direct message as the Meshtastic build sends it, or
        // as someone pastes a link from an app; it is not filed as a message, only offered
        if (strstr(getenv("KBVIEW_TAK_INVITE"), c_linkHead)) {
            invite.decoded.portnum = meshtastic_PortNum_TEXT_MESSAGE_APP;
            invite.decoded.payload.size = (pb_size_t)std::min<size_t>(strlen(getenv("KBVIEW_TAK_INVITE")), 232);
            memcpy(invite.decoded.payload.bytes, getenv("KBVIEW_TAK_INVITE"), invite.decoded.payload.size);
            handleInvite(invite);
            return;
        }
        invite.decoded.portnum = meshtastic_PortNum_PRIVATE_APP;
        // KBVIEW_TAK_INVITE=channel: the channel alone, as "Send to a node" of a channel's menu sends it
        memcpy(invite.decoded.payload.bytes, !strcmp(getenv("KBVIEW_TAK_INVITE"), "channel") ? c_channelMark : c_inviteMark,
               sizeof(c_inviteMark));
        pb_ostream_t out = pb_ostream_from_buffer(invite.decoded.payload.bytes + sizeof(c_inviteMark), 180);
        if (pb_encode(&out, &meshtastic_ChannelSettings_msg, &settings)) {
            invite.decoded.payload.size = (pb_size_t)(out.bytes_written + sizeof(c_inviteMark));
            handleInvite(invite);
        }
    }
}

// -------- the Team screen: the team's settings and its setup --------

// the rows that are there now
static std::vector<uint8_t> teamRows(bool invited)
{
    std::vector<uint8_t> rows;
    if (invited)
        rows.push_back(RowInvitation);
    for (const uint8_t row : {RowMode, RowColor, RowRole, RowChannel, RowInvite, RowQr, RowSave, RowLoad})
        rows.push_back(row);
    return rows;
}

void KeyboardView_320x240::renderTeam(void)
{
    const std::vector<uint8_t> rows = teamRows(takInvite.from != 0 && takInvite.team);
    teamFocus = std::min(teamFocus, rows.size() - 1);
    teamTop = scrollTop(teamTop, teamFocus, rows.size(), c_teamVisible);
    const uint8_t channel = takChannel();
    // the position goes out on the channels that share positions; with none, no one sees this device
    bool shared = false;
    for (uint8_t i = 0; i < c_max_channels; i++)
        shared = shared || (channelInfo[i].enabled && channelInfo[i].precision > 0);
    for (size_t i = teamTop; i < rows.size() && i < teamTop + c_teamVisible; i++) {
        const char *title = "";
        std::string value;
        bool alert = false;
        switch (rows[i]) {
        case RowInvitation:
            title = "Invitation";
            value = std::string("# ") + takInvite.settings.name + " from " + chatName(takInvite.from);
            alert = true;
            break;
        case RowMode:
            title = "TAK mode";
            value = !takAvailable() ? "Not in this build" : prefs.takMode ? "On" : "Off";
            break;
        case RowColor:
            title = "My team color";
            value = c_teams[std::min<uint8_t>(prefs.takTeam, c_teamCount - 1)].name;
            break;
        case RowRole:
            title = "My role";
            value = roleName(prefs.takRole);
            break;
        case RowChannel:
            title = "Team channel";
            value = shared || !prefs.takMode ? "# " + chatName(channel) : "No channel shares your position";
            alert = prefs.takMode && !shared;
            break;
        case RowInvite:
            title = "Invite a node";
            value = "Sends the team settings to one device";
            break;
        case RowQr:
            title = "QR code for phones";
            value = "Team channel as a QR code";
            break;
        case RowSave:
            title = "Save team to SD card";
            break;
        default:
            title = "Load team from SD card";
            break;
        }
        settingRow(content, 2 + (int32_t)(i - teamTop) * c_settingHeight, i == teamFocus, title, value.c_str(), alert);
    }
    listScrollbar(content, 2, teamTop, rows.size(), c_teamVisible, c_settingHeight);
}

void KeyboardView_320x240::teamKey(uint32_t key)
{
    const size_t count = teamRows(takInvite.from != 0 && takInvite.team).size();
    if (key == LV_KEY_UP && teamFocus > 0)
        teamFocus--;
    else if (key == LV_KEY_DOWN && teamFocus + 1 < count)
        teamFocus++;
}

void KeyboardView_320x240::teamActivate(void)
{
    const std::vector<uint8_t> rows = teamRows(takInvite.from != 0 && takInvite.team);
    if (teamFocus >= rows.size())
        return;
    const uint8_t channel = takChannel();
    switch (rows[teamFocus]) {
    case RowInvitation:
        askInvite();
        break;
    case RowMode:
        if (!takAvailable()) {
            toast("This build has no TAK mode");
            return;
        }
        prefs.takMode = !prefs.takMode;
        applyTak();
        savePrefs();
        if (!prefs.takMode) {
            toast("TAK mode off");
        } else if (mcBuild()) {
            toast("TAK mode on: position goes out as TAK");
        } else if (!channelInfo[channel].precision) {
            toast(("TAK mode on, but # " + chatName(channel) + " does not share position: the team cannot see this device").c_str(), 6000);
        } else if (publicKey(channel)) {
            toast(("TAK mode on. # " + chatName(channel) + " is public: anyone can see the team and send alerts. Select a private team channel.").c_str(), 7000);
        } else {
            toast(("TAK mode on: position goes to the team on # " + chatName(channel)).c_str(), 4000);
        }
        if (!prefs.takMode && mapView == c_viewTeam)
            setMapView(c_viewAll);
        dirty = true;
        break;
    case RowColor: {
        std::vector<std::string> items;
        for (const auto &team : c_teams)
            items.push_back(team.name);
        openPicker(Setting::TakTeam, "My team color", std::move(items), {}, prefs.takTeam, "The color of this device in ATAK");
        break;
    }
    case RowRole: {
        std::vector<std::string> items;
        for (const char *role : c_roles)
            items.push_back(role);
        openPicker(Setting::TakRole, "My role", std::move(items), {}, prefs.takRole, "");
        break;
    }
    case RowChannel: {
        std::vector<std::string> items = {"First channel that shares my position"};
        std::vector<uint32_t> values = {0xFF};
        int32_t current = 0;
        for (uint8_t i = 0; i < c_max_channels; i++) {
            if (!channelInfo[i].enabled)
                continue;
            // MeshCore: Public and hashtag channels are other people's air and carry text only
            if (mcBuild() && channels[i].settings.psk.size != 16 && channels[i].settings.psk.size != 32)
                continue;
            if (prefs.takChannel == i)
                current = (int32_t)items.size();
            items.push_back("# " + chatName(i) + (channelInfo[i].precision ? "" : " (position off)"));
            values.push_back(i);
        }
        openPicker(Setting::TakChannel, "The team's channel", std::move(items), std::move(values), current,
                   "Carries position, alerts, and chat. Anyone with this channel is on the team");
        break;
    }
    case RowInvite: {
        if (publicKey(channel)) {
            toast("The team channel uses the default key. Create a private channel first.", 4000);
            return;
        }
        pickKeyedNode(Setting::TakInviteNode, ("Invite to # " + chatName(channel)).c_str(), channel);
        break;
    }
    case RowQr:
        shareChannel(channel);
        break;
    case RowSave:
        saveTeamFile();
        break;
    default:
        loadTeamFile();
        break;
    }
}

bool KeyboardView_320x240::teamPick(Setting what, uint32_t value, uint32_t target)
{
    if (what == Setting::TakSos) {
        // 1: raise the alarm, 2: take it back
        if (value == 1 || value == 2)
            takSendAlert(value == 2);
        return true;
    }
    if (what == Setting::TakInviteNode) {
        sendInvite(value, takChannel(), true);
        return true;
    }
    if (what == Setting::ChannelSendNode) {
        sendInvite(value, (uint8_t)std::min<uint32_t>(target, c_max_channels - 1), false);
        return true;
    }
    if (what == Setting::TakJoin) {
        // 1: join, or add the channel; 2: turn it down
        if (value == 1 && takInvite.team) {
            joinTeam(takInvite.settings);
        } else if (value == 1) {
            // a shared channel is added as it is; whether positions go out on it is for this device to say
            const uint8_t slot = placeChannel(takInvite.settings, 0);
            if (slot < c_max_channels)
                toast((std::string("# ") + takInvite.settings.name + " added").c_str(), 4000);
        }
        if (value == 1 || value == 2)
            takInvite = TakInvite{};
        dirty = true;
        return true;
    }
    if (what == Setting::TakTeam && value < c_teamCount)
        prefs.takTeam = (uint8_t)value;
    else if (what == Setting::TakRole && value < c_roleCount)
        prefs.takRole = (uint8_t)value;
    else if (what == Setting::TakChannel)
        prefs.takChannel = value < c_max_channels ? (uint8_t)value : 0xFF;
    else
        return false;
    applyTak();
    savePrefs();
    return true;
}

// -------- setting a team up on another device --------

/**
 * The nodes that can be written to so that no one else reads it: those whose own key is known. The last
 * heard come first.
 */
void KeyboardView_320x240::pickKeyedNode(Setting what, const char *title, uint32_t target)
{
    std::vector<const NodeRecord *> nodes;
    for (const auto &[nodeNum, node] : nodeStore.records()) {
        if (nodeNum != ownNode && node.hasKey && !node.hasBadKey)
            nodes.push_back(&node);
    }
    if (nodes.empty()) {
        toast("No nodes with a known key yet");
        return;
    }
    std::sort(nodes.begin(), nodes.end(), [](const NodeRecord *a, const NodeRecord *b) { return a->lastHeard > b->lastHeard; });
    if (nodes.size() > 40)
        nodes.resize(40);
    std::vector<std::string> items;
    std::vector<uint32_t> values;
    for (const NodeRecord *node : nodes) {
        items.push_back(chatName(node->id));
        values.push_back(node->id);
    }
    openPicker(what, title, std::move(items), std::move(values), -1, "Encrypted for the selected device only", target);
}

/**
 * Sends a channel with its key to one node: as an invitation to the team (a device with this view then shares
 * its position on the channel and switches TAK mode on), or as the channel alone. It goes as a direct message
 * that asks for encryption to the node's own key; the radio refuses to send it any other way, so the key of the
 * channel is never sent under a key that others hold.
 *
 * On Meshtastic the message is a text with the channel link of the Meshtastic apps, so that it works whatever
 * the node runs: an app shows a link to open, this view offers to add the channel (or to join the team). It is
 * a message of the chat with that node like any other, and what is known of it is what is known of a message:
 * that the node's radio received it, never that the channel was added.
 */
void KeyboardView_320x240::sendInvite(uint32_t nodeNum, uint8_t channel, bool team)
{
    const NodeRecord *node = nodeStore.find(nodeNum);
    if (!node || !node->hasKey || channel >= c_max_channels || channels[channel].role == meshtastic_Channel_Role_DISABLED)
        return;
    meshtastic_ChannelSettings settings = channels[channel].settings;
    settings.has_module_settings = team;
    settings.module_settings = meshtastic_ModuleSettings_init_zero;
    if (team)
        settings.module_settings.position_precision = 32;
    if (!mcBuild()) {
        static meshtastic_ChannelSet set; // large: not for the stack of the display's task
        set = meshtastic_ChannelSet_init_zero;
        set.settings_count = 1;
        set.settings[0] = settings;
        uint8_t encoded[meshtastic_ChannelSettings_size + 8];
        const size_t size = pb_encode_to_bytes(encoded, sizeof(encoded), &meshtastic_ChannelSet_msg, &set);
        std::string base64 = size ? pskToBase64(encoded, (uint32_t)size) : "";
        std::replace(base64.begin(), base64.end(), '+', '-');
        std::replace(base64.begin(), base64.end(), '/', '_');
        while (!base64.empty() && base64.back() == '=')
            base64.pop_back();
        const std::string text = std::string(team ? c_teamWords : c_channelWords) + chatName(channel) + ": " + c_linkHead + "?add=true#" + base64;
        if (base64.empty() || text.size() > 200) {
            toast("The channel is too large for a message");
            return;
        }
        sendText(nodeNum, text);
        toast(((team ? "Invitation sent to " : "Channel link sent to ") + chatName(nodeNum) + " as a direct message").c_str(), 4000);
        return;
    }
    uint8_t bytes[meshtastic_Constants_DATA_PAYLOAD_LEN];
    memcpy(bytes, team ? c_inviteMark : c_channelMark, sizeof(c_inviteMark));
    pb_ostream_t stream = pb_ostream_from_buffer(bytes + sizeof(c_inviteMark), 180);
    if (!pb_encode(&stream, &meshtastic_ChannelSettings_msg, &settings)) {
        toast("The channel is too large for a message");
        return;
    }
    const uint32_t id = requests.generatePacketId();
    const bool sent = controller->sendPrivate(nodeNum, lora.hop_limit ? lora.hop_limit : 3, id ? id : 1, meshtastic_PortNum_PRIVATE_APP,
                                              bytes, stream.bytes_written + sizeof(c_inviteMark));
    takInviteId = sent ? (id ? id : 1) : 0;
    takInviteTo = nodeNum;
    takInviteTeam = team;
    toast(sent ? ((team ? "Sending invitation to " : "Sending channel to ") + chatName(nodeNum)).c_str() : "Could not be sent", 4000);
}

/**
 * What became of the invitation: the node confirmed it, no one answered, or the radio could not send it, which
 * for a message that must be encrypted to the node's own key mostly means that the key is not the right one.
 */
bool KeyboardView_320x240::inviteResult(uint32_t id, uint32_t from, uint8_t reason)
{
    if (!takInviteId || id != takInviteId)
        return false;
    const std::string name = chatName(takInviteTo);
    if (reason == meshtastic_Routing_Error_NONE) {
        if (from != takInviteTo)
            return true; // only heard on its way: the node's own answer is still to come
        toast((name + (takInviteTeam ? " received the invitation" : " received the channel")).c_str(), 5000);
    } else if (reason == meshtastic_Routing_Error_MAX_RETRANSMIT) {
        toast(("No response from " + name + ": it may not have arrived").c_str(), 6000);
    } else if (reason == meshtastic_Routing_Error_PKI_FAILED || reason == meshtastic_Routing_Error_PKI_SEND_FAIL_PUBLIC_KEY ||
               reason == meshtastic_Routing_Error_PKI_UNKNOWN_PUBKEY) {
        toast(("Not sent: no usable key of " + name + ". The devices must hear each other first.").c_str(), 7000);
    } else {
        toast(("Not sent to " + name).c_str(), 5000);
    }
    takInviteId = 0;
    return true;
}

/**
 * A channel that was handed to this device: a direct message with a channel link (from this view on another
 * device, or from anyone who pasted the link of an app into a message), or a packet on the private port as
 * older builds and the MeshCore build send it. It only counts when it came encrypted to this device's own key;
 * a link in any other message stays a text. The channel is offered, and added when the user says so.
 */
void KeyboardView_320x240::handleInvite(const meshtastic_MeshPacket &p)
{
    const size_t mark = sizeof(c_inviteMark);
    if (p.to != ownNode || p.from == ownNode || p.decoded.payload.size <= mark)
        return;
    const bool link = p.decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP;
    bool team;
    meshtastic_ChannelSettings settings = meshtastic_ChannelSettings_init_zero;
    if (link) {
        if (p.decoded.emoji || !p.pki_encrypted)
            return;
        static meshtastic_ChannelSet set; // large: not for the stack of the display's task
        if (!readChannelLink((const char *)p.decoded.payload.bytes, p.decoded.payload.size, set))
            return;
        // the first channel with a name and a key of its own; the public channel of a whole setup is not news
        const meshtastic_ChannelSettings *found = nullptr;
        for (pb_size_t i = 0; i < set.settings_count && !found; i++) {
            if (set.settings[i].name[0] && (set.settings[i].psk.size == 16 || set.settings[i].psk.size == 32))
                found = &set.settings[i];
        }
        if (!found)
            return;
        settings = *found;
        team = p.decoded.payload.size >= sizeof(c_teamWords) - 1 &&
               memcmp(p.decoded.payload.bytes, c_teamWords, sizeof(c_teamWords) - 1) == 0;
    } else {
        team = memcmp(p.decoded.payload.bytes, c_inviteMark, mark) == 0;
        if (!team && memcmp(p.decoded.payload.bytes, c_channelMark, mark) != 0)
            return;
        if (!p.pki_encrypted) {
            ILOG_WARN("channel of %08x ignored: it was not encrypted to this device", (unsigned)p.from);
            return;
        }
        pb_istream_t stream = pb_istream_from_buffer(p.decoded.payload.bytes + mark, p.decoded.payload.size - mark);
        if (!pb_decode(&stream, &meshtastic_ChannelSettings_msg, &settings) || !settings.name[0] ||
            (settings.psk.size != 16 && settings.psk.size != 32)) {
            ILOG_WARN("team invitation of %08x not understood", (unsigned)p.from);
            return;
        }
    }
    // a team's channel has a key of its own: with the default key written out it is a channel like any other
    if (team && (!takAvailable() || publicPsk(settings.psk.bytes, settings.psk.size))) {
        if (!link)
            return;
        team = false;
    }
    // The question on the screen is about the invitation it names. One that comes in while it is open would be
    // what "Join" takes without ever having been shown, so it is turned away; its sender can send it again.
    if (menu == Menu::Pick && popup.what == Setting::TakJoin && takInvite.from) {
        ILOG_WARN("channel of %08x ignored: another one is being answered", (unsigned)p.from);
        return;
    }
    takInvite.from = p.from;
    takInvite.team = team;
    takInvite.settings = settings;
    // any node whose key is known can send one, so how often it may sound and wake the screen is limited
    static uint32_t sounded = 0; // the tick an invitation last sounded at; 0: never
    const uint32_t tick = lv_tick_get() ? lv_tick_get() : 1;
    if (!sounded || tick - sounded >= c_alarmAnyMs) {
        sounded = tick;
        playAlarm();
        if (screenOff)
            displaydriver->forceWakeup();
    }
    // asked right away when nothing else is going on; in any case it waits on the Team screen
    toast(team ? ("Team invitation from " + chatName(p.from) + ": Apps, Team").c_str()
               : ("Channel from " + chatName(p.from) + ": Settings, Channels").c_str(),
          6000);
    if (menu == Menu::None && !locked && !splash)
        askInvite();
    dirty = true;
}

void KeyboardView_320x240::askInvite(void)
{
    if (!takInvite.from)
        return;
    // The long name is anyone's to choose: the node number beside it says who it really is. The note wraps
    // over as many lines as it needs (see renderMenu()).
    char id[12];
    snprintf(id, sizeof(id), "!%08x", (unsigned)takInvite.from);
    const NodeRecord *node = nodeStore.find(takInvite.from);
    const std::string from =
        "From " +
        (node && node->user.long_name[0]
             ? std::string(node->user.long_name, strnlen(node->user.long_name, sizeof(node->user.long_name))) + " (" + id + ")"
             : std::string(id)) +
        "\n";
    // the link was not kept: after a restart the sender has to send it again
    if (!takInvite.team) {
        openPicker(Setting::TakJoin, (std::string("Add the channel # ") + takInvite.settings.name + "?").c_str(),
                   {"Not now", "Add", "Decline"}, {0, 1, 2}, -1,
                   (from + "Sent only to this device. Available until a restart.").c_str());
        return;
    }
    openPicker(Setting::TakJoin, (std::string("Join the team # ") + takInvite.settings.name + "?").c_str(),
               {"Not now", "Join", "Decline"}, {0, 1, 2}, -1,
               (from + "Adds the channel and turns on TAK mode. Available until a restart.").c_str());
}

/**
 * The line a received channel invitation is kept as: the link carries the channel's key, so neither the chat
 * nor the flash keeps it. The channel itself waits in takInvite until it is answered.
 */
std::string KeyboardView_320x240::invitationLine(uint32_t from)
{
    char id[12];
    snprintf(id, sizeof(id), "!%08x", (unsigned)from);
    const NodeRecord *node = nodeStore.find(from);
    if (node && node->user.long_name[0])
        return "Channel invitation from " + std::string(node->user.long_name, strnlen(node->user.long_name, sizeof(node->user.long_name))) +
               " (" + id + ")";
    return std::string("Channel invitation from ") + id;
}

/**
 * Puts a channel on the device: in the slot it has already, when one with that name and key is there, else
 * in the first free one. Positions are shared on it as exactly as the bits say (0: not at all; a channel
 * that is there already keeps what it has when that is more). The slot, or c_max_channels when there is no room.
 */
uint8_t KeyboardView_320x240::placeChannel(const meshtastic_ChannelSettings &settings, uint32_t precision)
{
    uint8_t target = c_max_channels;
    for (uint8_t i = 0; i < c_max_channels; i++) {
        const meshtastic_Channel &ch = channels[i];
        if (ch.role != meshtastic_Channel_Role_DISABLED && !strcmp(ch.settings.name, settings.name) &&
            ch.settings.psk.size == settings.psk.size && !memcmp(ch.settings.psk.bytes, settings.psk.bytes, settings.psk.size))
            target = i;
    }
    const bool there = target < c_max_channels;
    if (!there) {
        if (std::none_of(channelInfo.begin(), channelInfo.end(), [](const ChannelInfo &info) { return info.primary; })) {
            toast("Channels have not been received from the radio yet. Try again shortly.", 4000);
            return c_max_channels;
        }
        for (uint8_t i = 0; i < c_max_channels && target == c_max_channels; i++) {
            if (channels[i].role == meshtastic_Channel_Role_DISABLED)
                target = i;
        }
        if (target == c_max_channels) {
            toast("All 8 channels are in use: remove one first", 4000);
            return c_max_channels;
        }
        channels[target] = meshtastic_Channel{};
        channels[target].index = (int8_t)target;
        channels[target].role = target == 0 ? meshtastic_Channel_Role_PRIMARY : meshtastic_Channel_Role_SECONDARY;
    }
    meshtastic_Channel &ch = channels[target];
    const uint32_t before = there && ch.settings.has_module_settings ? ch.settings.module_settings.position_precision : 0;
    const uint32_t id = ch.settings.id;
    ch.has_settings = true;
    ch.settings = settings;
    ch.settings.id = id;
    ch.settings.has_module_settings = true;
    ch.settings.module_settings = meshtastic_ModuleSettings_init_zero;
    ch.settings.module_settings.position_precision = std::max(before, precision);
    if (!there || before != ch.settings.module_settings.position_precision)
        sendChannel(target);
    return target;
}

/**
 * Makes this device a member: the channel is added (or found, when it is there already), positions are
 * shared on it, TAK mode goes on with the channel as the team's, and the Team screen opens for the color
 * and the role.
 */
void KeyboardView_320x240::joinTeam(const meshtastic_ChannelSettings &settings)
{
    const uint8_t target = placeChannel(settings, 32);
    if (target >= c_max_channels)
        return;
    prefs.takMode = true;
    prefs.takChannel = target;
    takTiles = false;
    applyTak();
    savePrefs();
    openApp(App::Team);
    teamFocus = 1; // the color is the next thing to choose
    toast((std::string("Joined team # ") + settings.name + ". Select your color and role.").c_str(), 5000);
}

/**
 * The team as a file on the card, for setting up devices at a desk: the channel's name and key and how exact
 * the shared position is. The key is in it as it is; whoever has the card has the team.
 */
void KeyboardView_320x240::saveTeamFile(void)
{
    const uint8_t channel = takChannel();
    meshtastic_ChannelSettings &settings = channels[channel].settings;
    if (channels[channel].role == meshtastic_Channel_Role_DISABLED || publicKey(channel)) {
        toast("The team channel uses the default key. Create a private channel first.", 4000);
        return;
    }
    if (!ensureStorage()) {
        toast("No SD card");
        return;
    }
    storage->mkdir("/apps");
    storage->mkdir("/apps/team");
    const std::string out = "name=" + std::string(settings.name) + "\nkey=" + pskToBase64(settings.psk.bytes, settings.psk.size) + "\nprecision=32\n";
    std::unique_ptr<IFile> file = storage->open(c_teamFile, OpenMode::Write);
    if (!file || file->write(out.data(), (uint32_t)out.size()) != (int32_t)out.size()) {
        toast("Could not write to the SD card");
        return;
    }
    openInfo("Team saved", {"# " + chatName(channel) + " is in", std::string(c_teamFile) + " on the SD card.", "",
                            "This file contains the channel", "key. Anyone with the SD card", "can join the team."});
}

void KeyboardView_320x240::loadTeamFile(void)
{
    if (!ensureStorage()) {
        toast("No SD card");
        return;
    }
    std::unique_ptr<IFile> file = storage->open(c_teamFile, OpenMode::Read);
    if (!file) {
        toast((std::string("No ") + c_teamFile + " on the SD card").c_str(), 4000);
        return;
    }
    std::string text((size_t)std::min<uint64_t>(file->size(), 512), '\0');
    const int32_t got = file->read(text.data(), (uint32_t)text.size());
    text.resize(got > 0 ? (size_t)got : 0);
    meshtastic_ChannelSettings settings = meshtastic_ChannelSettings_init_zero;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind("name=", 0) == 0) {
            strncpy(settings.name, line.c_str() + 5, sizeof(settings.name) - 1);
        } else if (line.rfind("key=", 0) == 0) {
            // A key of 32 bytes is 44 characters, and the decoder writes all it is given: a longer line is
            // no key, and what was decoded goes to the channel only when it has the size of one.
            uint8_t key[36];
            uint16_t size = 0;
            if (line.size() - 4 <= 44 && base64ToPsk(line.substr(4), key, size) && (size == 16 || size == 32)) {
                memcpy(settings.psk.bytes, key, size);
                settings.psk.size = size;
            }
        }
    }
    if (!settings.name[0] || (settings.psk.size != 16 && settings.psk.size != 32)) {
        toast("The team file is incomplete");
        return;
    }
    // asked like an invitation, so that a card put in by chance changes nothing
    takInvite.from = ownNode;
    takInvite.team = true;
    takInvite.settings = settings;
    openPicker(Setting::TakJoin, (std::string("Join the team # ") + settings.name + "?").c_str(), {"Not now", "Join"}, {2, 1}, -1,
               "From the SD card. Adds the channel and turns on TAK mode.");
}

// -------- sending --------

/**
 * The channel alarms and chat go out on: the one chosen, or the first that shares the position, or the first.
 */
uint8_t KeyboardView_320x240::takChannel(void) const
{
    if (prefs.takChannel < c_max_channels && channelInfo[prefs.takChannel].enabled)
        return prefs.takChannel;
    for (uint8_t i = 0; i < c_max_channels; i++) {
        if (channelInfo[i].enabled && channelInfo[i].precision > 0)
            return i;
    }
    return 0;
}

/**
 * Sends a TAK packet (a meshtastic_TAKPacketV2) to everyone on the team's channel, as it is: phones read that
 * as well as what they send themselves.
 *
 * The own position is put in here: as exact as the team's channel shares positions, and not at all when it
 * shares none. The radio does the same for the position report; on a channel with a key that anyone has it
 * allows 15 bits at most.
 */
bool KeyboardView_320x240::takSend(const void *packet)
{
    static meshtastic_TAKPacketV2 tak; // large: not for the stack of the display's task
    tak = *(const meshtastic_TAKPacketV2 *)packet;
    const NodeRecord *own = nodeStore.find(ownNode);
    uint32_t precision = 32;
    if (!mcBuild()) {
        precision = channelInfo[takChannel()].precision;
        if (publicKey(takChannel()))
            precision = std::min<uint32_t>(precision, 15);
    }
    if (own && own->position.hasCoordinates() && precision) {
        tak.latitude_i = coarse(own->position.latitude, precision);
        tak.longitude_i = coarse(own->position.longitude, precision);
        tak.altitude = own->position.altitude;
    }
    packet = &tak;
    uint8_t bytes[meshtastic_Constants_DATA_PAYLOAD_LEN];
    bytes[0] = 0xFF; // not compressed
    pb_ostream_t stream = pb_ostream_from_buffer(bytes + 1, 224); // the wire format's limit of 225 with the first byte
    if (!pb_encode(&stream, &meshtastic_TAKPacketV2_msg, packet)) {
        toast("Too long for a TAK packet");
        return false;
    }
    const uint32_t id = requests.generatePacketId();
    return controller->sendBytes(UINT32_MAX, takChannel(), lora.hop_limit ? lora.hop_limit : 3, id ? id : 1,
                                 meshtastic_PortNum_ATAK_PLUGIN_V2, bytes, stream.bytes_written + 1);
}

/**
 * The own alarm, a "911 alert" of TAK, or its cancellation. ATAK shows it on the sender's position and keeps
 * it until it is cancelled, so the cancellation names the alarm it takes back.
 */
void KeyboardView_320x240::takSendAlert(bool cancel)
{
    static meshtastic_TAKPacketV2 packet;
    packet = meshtastic_TAKPacketV2_init_zero;
    if (!cancel)
        takAlertSerial++;
    char self[12], alarm[32];
    snprintf(self, sizeof(self), "!%08x", (unsigned)ownNode);
    snprintf(alarm, sizeof(alarm), "%s-9-1-1-%u", self, (unsigned)takAlertSerial);
    const std::string callsign = hasOwnUser && ownUser.long_name[0] ? ownUser.long_name : self;
    packet.how = meshtastic_CotHow_CotHow_h_e;
    packet.stale_seconds = 300;
    packet.which_payload_variant = meshtastic_TAKPacketV2_emergency_tag;
    strncpy(packet.payload_variant.emergency.authoring_uid, self, sizeof(packet.payload_variant.emergency.authoring_uid) - 1);
    if (cancel) {
        packet.cot_type_id = meshtastic_CotType_CotType_b_a_o_can;
        snprintf(packet.uid, sizeof(packet.uid), "%s-cancel", alarm);
        snprintf(packet.callsign, sizeof(packet.callsign), "%s", callsign.c_str());
        packet.payload_variant.emergency.type = meshtastic_EmergencyAlert_Type_Type_Cancel;
        strncpy(packet.payload_variant.emergency.cancel_reference_uid, alarm,
                sizeof(packet.payload_variant.emergency.cancel_reference_uid) - 1);
    } else {
        packet.cot_type_id = meshtastic_CotType_CotType_b_a_o_tbl;
        snprintf(packet.uid, sizeof(packet.uid), "%s", alarm);
        snprintf(packet.callsign, sizeof(packet.callsign), "%.100s-Alert", callsign.c_str());
        packet.payload_variant.emergency.type = meshtastic_EmergencyAlert_Type_Type_Alert911;
    }
    if (!takSend(&packet)) {
        toast("The alert could not be sent");
        return;
    }
    takOwnAlert = !cancel;
    toast(cancel ? "Alert canceled" : ("Alert sent on # " + chatName(takChannel())).c_str(), 4000);
    dirty = true;
}

/**
 * A chat message to everyone on the team ("All Chat Rooms" of TAK). It is shown and kept in the channel's
 * chat like a message of one's own.
 */
void KeyboardView_320x240::takSendChat(const std::string &text)
{
    if (text.empty())
        return;
    static meshtastic_TAKPacketV2 packet;
    packet = meshtastic_TAKPacketV2_init_zero;
    char self[12];
    snprintf(self, sizeof(self), "!%08x", (unsigned)ownNode);
    packet.cot_type_id = meshtastic_CotType_CotType_b_t_f;
    packet.how = meshtastic_CotHow_CotHow_h_g_i_g_o;
    packet.stale_seconds = 120;
    // The id of the message in TAK's own form: sender, chat room, message. "All Chat Rooms" is the room of
    // messages to everyone; an app rebuilds the room from this id, so any other word opens a room of its own.
    snprintf(packet.uid, sizeof(packet.uid), "GeoChat.%s.All Chat Rooms.%08x", self, (unsigned)requests.generatePacketId());
    packet.which_payload_variant = meshtastic_TAKPacketV2_chat_tag;
    meshtastic_GeoChat &chat = packet.payload_variant.chat;
    snprintf(chat.message, sizeof(chat.message), "%s", text.substr(0, c_chatMax).c_str());
    chat.has_to_callsign = true; // the sender's callsign travels in this field, as the apps have it
    snprintf(chat.to_callsign, sizeof(chat.to_callsign), "%.60s", hasOwnUser && ownUser.long_name[0] ? ownUser.long_name : self);
    if (!takSend(&packet)) {
        toast("The message could not be sent");
        return;
    }
    const uint8_t channel = takChannel();
    uint32_t time = now();
    appendMessage(channel, Message{ownNode, time, 0, LogMessage::eDefault, true, chat.message, 0, 0});
    controller->storeTextMessage(ownNode, UINT32_MAX, channel, time, 0, chat.message);
    toast(("Sent to the team on # " + chatName(channel)).c_str());
    dirty = true;
}

bool KeyboardView_320x240::teamEdit(Setting what, const std::string &text, uint32_t)
{
    if (what != Setting::TakChat)
        return false;
    takSendChat(text);
    return true;
}

// -------- the TAK screen: Home while TAK mode is on --------

/**
 * Everything of TAK on one screen: who this device is on the team, a plot of the members around it, the
 * roster by distance, and what the keys do. Up and Down pick a member, OK opens its menu, Left and Right
 * change the range of the plot, and a letter each: C writes to the team, S raises or cancels the alarm, M
 * opens the map on the team, T shows the ordinary tiles, E the settings of the team.
 */
void KeyboardView_320x240::renderTakHome(void)
{
    const int32_t height = lv_obj_get_height(content);
    const NodeRecord *own = nodeStore.find(ownNode);
    const bool here = own && own->position.hasCoordinates();
    const std::vector<uint32_t> roster = takRoster();
    takHomeFocus = roster.empty() ? 0 : std::min(takHomeFocus, roster.size() - 1);
    const size_t alerts = takAlerts();

    // who this device is, or the alarm that is up
    const uint32_t color = teamColor(prefs.takTeam ? prefs.takTeam : 10);
    const bool alarm = takOwnAlert || alerts;
    lv_obj_t *band = glass(content, 4, 3, c_width - 8, 22, alarm ? 0xB3261E : c_surface, 6);
    if (alarm) {
        lv_obj_set_style_bg_opa(band, LV_OPA_COVER, LV_PART_MAIN);
        std::string text = takOwnAlert ? "MY ALARM IS UP  ·  S: cancel" : "";
        if (!takOwnAlert) {
            for (const uint32_t nodeNum : roster) {
                if (takMembers.at(nodeNum).alert) {
                    text = std::string(takAlertName(takMembers.at(nodeNum).alert)) + ": " + takName(nodeNum);
                    break;
                }
            }
        }
        label(band, 6, 3, c_width - 24, font12, 0xFFFFFF, text.c_str());
    } else {
        lv_obj_set_style_radius(box(band, 5, 5, 12, 12, color), 6, LV_PART_MAIN);
        const std::string callsign = hasOwnUser && ownUser.long_name[0] ? ownUser.long_name : shortName(ownNode);
        label(band, 23, 3, 118, font12, c_text, callsign.c_str());
        char state[48];
        snprintf(state, sizeof(state), "%s · %s", roleName(prefs.takRole), here ? "located" : "no position");
        label(band, 144, 3, c_width - 8 - 150, font12, here ? c_muted : c_focus, state, LV_TEXT_ALIGN_RIGHT);
    }

    // the plot: this device in the middle, north at the top, the members where they are
    const int32_t top = 28, bottom = height - 20;
    const int32_t radius = (bottom - top) / 2 - 9, cx = 6 + radius + 8, cy = top + (bottom - top) / 2 + 2;
    double farthest = 0;
    struct Dot {
        uint32_t node;
        geo::Leg leg;
    };
    std::vector<Dot> dots;
    for (const uint32_t nodeNum : roster) {
        const NodeRecord *node = nodeStore.find(nodeNum);
        if (!here || !node || !node->position.hasCoordinates())
            continue;
        const geo::Leg leg = geo::leg(own->position.latitude, own->position.longitude, node->position.latitude, node->position.longitude);
        dots.push_back(Dot{nodeNum, leg});
        // someone a continent away does not set the scale: they stand at the rim
        if (leg.meters <= c_plotRanges[c_plotRangeCount - 1])
            farthest = std::max(farthest, leg.meters);
    }
    takRange = std::min<uint8_t>(takRange, c_plotRangeCount - 1);
    double range = c_plotRanges[takRange];
    if (takRange == 0) {
        // wide enough for everyone: the next round number above the farthest member
        range = 250;
        for (uint8_t i = 1; i < c_plotRangeCount && range < farthest * 1.05; i++)
            range = c_plotRanges[i];
    }
    for (int32_t ring = 1; ring <= 3; ring++) {
        const int32_t r = radius * ring / 3;
        outline(plain(content, cx - r, cy - r, 2 * r + 1, 2 * r + 1), ring == 3 ? c_scrollbar : c_border, 1, LV_RADIUS_CIRCLE);
    }
    box(content, cx - radius, cy, 2 * radius + 1, 1, c_border);
    box(content, cx, cy - radius, 1, 2 * radius + 1, c_border);
    label(content, cx - 4, cy - radius - 13, 0, font12, c_muted, "N");
    char scale[24];
    geo::distanceText(range, imperialUnits(), scale, sizeof(scale));
    label(content, 6, bottom - 13, 0, font12, c_muted, (std::string(takRange ? "" : "~") + scale).c_str());
    size_t outside = 0;
    const uint32_t picked = roster.empty() ? 0 : roster[takHomeFocus];
    for (int pass = 0; pass < 2; pass++) {
        // the picked member is drawn last, on top of the others
        for (const Dot &dot : dots) {
            if ((dot.node == picked) != (pass == 1))
                continue;
            const TakMember &member = takMembers.at(dot.node);
            double reach = dot.leg.meters / range;
            const bool beyond = reach > 1.0;
            if (beyond) {
                outside += pass == 0 || dot.node == picked;
                if (dot.node != picked)
                    continue; // only the picked one is shown at the rim
                reach = 1.0;
            }
            const double angle = dot.leg.bearing * M_PI / 180.0;
            const int32_t x = cx + (int32_t)lround(sin(angle) * reach * radius), y = cy - (int32_t)lround(cos(angle) * reach * radius);
            const uint32_t ink = member.alert ? 0xFF3B30 : teamColor(member.team);
            if (dot.node == picked && !barFocus)
                outline(plain(content, x - 8, y - 8, 17, 17), c_focus, 2, LV_RADIUS_CIRCLE);
            lv_obj_t *mark = box(content, x - 4, y - 4, 9, 9, ink);
            outline(mark, 0x000000, 1, beyond ? 1 : LV_RADIUS_CIRCLE);
            if (dot.node == picked && !barFocus)
                label(content, x > cx + 30 ? x - 10 - 8 * (int32_t)std::min<size_t>(takName(dot.node).size(), 8) : x + 11, y - 8, 0, font12,
                      c_text, takName(dot.node).substr(0, 8).c_str());
        }
    }
    lv_obj_set_style_radius(box(content, cx - 3, cy - 3, 7, 7, c_focus), LV_RADIUS_CIRCLE, LV_PART_MAIN);

    // the roster beside it, by distance
    const int32_t left = cx + radius + 12, width = c_width - left - 4;
    if (roster.empty()) {
        label(content, left, top + 6, width, font14, c_text, "No members yet");
        lv_obj_t *note = label(content, left, top + 28, 0, font12, c_muted, here ? "Listening for the team." : "Listening. Your own position is not known yet.");
        lv_obj_set_width(note, width);
        lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_WRAP);
    }
    const int32_t rowHeight = (bottom - top) / (int32_t)c_homeRows;
    takHomeTop = scrollTop(takHomeTop, takHomeFocus, roster.size(), c_homeRows);
    const uint32_t time = now();
    for (size_t i = takHomeTop; i < roster.size() && i < takHomeTop + c_homeRows; i++) {
        const uint32_t nodeNum = roster[i];
        const TakMember &member = takMembers.at(nodeNum);
        const bool focused = i == takHomeFocus && !barFocus;
        const int32_t y = top + (int32_t)(i - takHomeTop) * rowHeight;
        lv_obj_t *row = glass(content, left, y, width, rowHeight - 2, member.alert ? 0x5A1410 : c_surface, 6);
        if (focused)
            focusFrame(row, true, 6);
        lv_obj_set_style_radius(box(row, 4, (rowHeight - 2) / 2 - 5, 9, 9, teamColor(member.team)), LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_t *name = label(row, 17, 0, width - 22, font14, c_text, takName(nodeNum).c_str());
        char line[40] = "";
        const auto at = std::find_if(dots.begin(), dots.end(), [nodeNum](const Dot &dot) { return dot.node == nodeNum; });
        if (member.alert) {
            snprintf(line, sizeof(line), "%s", takAlertName(member.alert));
        } else if (at != dots.end()) {
            char distance[16];
            geo::distanceText(at->leg.meters, imperialUnits(), distance, sizeof(distance));
            snprintf(line, sizeof(line), "%s %s", distance, geo::cardinal(at->leg.bearing));
        } else {
            snprintf(line, sizeof(line), "no position");
        }
        const bool stale = validTime(time) && time > member.heard + c_staleSecs;
        lv_obj_t *sub = label(row, 17, 16, width - 22, font12,
                              member.alert ? 0xFFB4AB : stale ? c_focusHint : focused ? c_focusMuted : c_muted,
                              (std::string(line) + (stale && !member.alert ? " · stale" : "")).c_str());
        if (focused) {
            marquee(name);
            marquee(sub);
        }
    }
    listScrollbar(content, top, takHomeTop, roster.size(), c_homeRows, rowHeight);

    // what the letters do
    label(content, 0, height - 17, c_width, font12, c_focusHint,
          takOwnAlert ? "C chat   S cancel alert   M map   E team   T tiles" : "C chat   S alarm   M map   E team   T tiles", LV_TEXT_ALIGN_CENTER);
    (void)outside;
}

/**
 * The keys of the TAK screen; false leaves the key to Home as it is without TAK.
 */
bool KeyboardView_320x240::takHomeKey(uint32_t key)
{
    if (takTiles) {
        // on the ordinary tiles for a while: T goes back
        if (key == 't' || key == 'T') {
            takTiles = false;
            dirty = true;
            return true;
        }
        return false;
    }
    const size_t count = takMembers.size();
    switch (key) {
    case LV_KEY_UP:
        if (takHomeFocus > 0)
            takHomeFocus--;
        return true;
    case LV_KEY_DOWN:
        if (takHomeFocus + 1 < count)
            takHomeFocus++;
        else
            barFocus = true; // below the roster is the tab bar
        return true;
    case LV_KEY_LEFT:
        takRange = takRange > 1 ? takRange - 1 : 0;
        return true;
    case LV_KEY_RIGHT:
        if (takRange + 1 < c_plotRangeCount)
            takRange++;
        return true;
    case 'c':
    case 'C':
        openEditor(Setting::TakChat, "To the team", "", c_chatMax, "Message", ("Sent on # " + chatName(takChannel())).c_str());
        return true;
    case 's':
    case 'S':
        if (takOwnAlert)
            openPicker(Setting::TakSos, "Cancel my alert?", {"Keep the alert active", "Yes, cancel the alert"}, {0, 2}, -1, "");
        else
            openPicker(Setting::TakSos, "Send an emergency alert?", {"No", "Yes, send a 911 alert to the team"}, {0, 1}, -1,
                       ("Everyone on # " + chatName(takChannel()) + " will be alerted").c_str());
        return true;
    case 'm':
    case 'M':
        if (!takMembers.empty())
            setMapView(c_viewTeam);
        switchTab(Tab::Map);
        return true;
    case 'e':
    case 'E':
        openApp(App::Team);
        teamFocus = 0;
        return true;
    case 't':
    case 'T':
        takTiles = true;
        toast("Tiles. T: back to the team");
        dirty = true;
        return true;
    default:
        return false;
    }
}

void KeyboardView_320x240::takHomeActivate(void)
{
    const std::vector<uint32_t> roster = takRoster();
    if (takHomeFocus < roster.size())
        openNodeMenu(roster[takHomeFocus]);
    else
        openApp(App::Team);
}

#endif
