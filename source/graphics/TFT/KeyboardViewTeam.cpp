#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#include "graphics/driver/DisplayDriver.h"
#include "graphics/view/TFT/KeyboardViewKit.h"
#include "graphics/view/TFT/KeyboardView_320x240.h"
#include "meshtastic/atak.pb.h"
#include "util/GeoMath.h"
#include "util/ILog.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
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
constexpr size_t c_teamRows = 5;          // rows of the roster on screen
constexpr size_t c_teamSettings = 3;      // rows above the roster: the mode, the color, the role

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
        return "Ring the bell";
    case meshtastic_EmergencyAlert_Type_Type_InContact:
        return "In contact";
    case meshtastic_EmergencyAlert_Type_Type_GeoFenceBreached:
        return "Geofence breached";
    default:
        return "Alert";
    }
}

} // namespace

// of the firmware (src/jinx/JinxTak.cpp); a firmware without it has no TAK mode
extern "C" void jinxmesh_tak_set(uint8_t on, uint8_t team, uint8_t role) __attribute__((weak));

uint32_t KeyboardView_320x240::teamColor(uint8_t team)
{
    return c_teams[team < c_teamCount ? team : 0].color;
}

/**
 * Tells the firmware the mode, the team and the role: at the start and whenever one of them changes.
 */
void KeyboardView_320x240::applyTak(void)
{
    if (jinxmesh_tak_set)
        jinxmesh_tak_set(prefs.takMode, prefs.takTeam, prefs.takRole);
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
    // far too large for the stack of the display's task
    static meshtastic_TAKPacketV2 packet;
    packet = meshtastic_TAKPacketV2_init_zero;
    pb_istream_t stream = pb_istream_from_buffer(body, length);
    if (!pb_decode(&stream, &meshtastic_TAKPacketV2_msg, &packet)) {
        ILOG_WARN("TAK packet of %08x not understood: %s", (unsigned)p.from, PB_GET_ERROR(&stream));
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
    if (packet.callsign[0])
        member.callsign = std::string(packet.callsign).substr(0, 24);
    if (packet.team != meshtastic_Team_Unspecifed_Color)
        member.team = (uint8_t)packet.team;
    if (packet.role != meshtastic_MemberRole_Unspecifed)
        member.role = (uint8_t)packet.role;

    switch (packet.which_payload_variant) {
    case meshtastic_TAKPacketV2_emergency_tag: {
        const uint8_t type = (uint8_t)packet.payload_variant.emergency.type;
        if (type == meshtastic_EmergencyAlert_Type_Type_Cancel) {
            if (member.alert)
                toast((takName(p.from) + " cancelled the alert").c_str(), 4000);
            member.alert = 0;
        } else if (member.alert != type || !type) {
            member.alert = type ? type : (uint8_t)meshtastic_EmergencyAlert_Type_Type_Custom;
            toast((std::string(takAlertName(member.alert)) + ": " + takName(p.from)).c_str(), 6000);
            playAlarm();
            if (screenOff)
                displaydriver->forceWakeup();
        }
        break;
    }
    case meshtastic_TAKPacketV2_chat_tag:
        // a chat message of TAK reads like any other message on that channel; receipts carry no text
        if (packet.payload_variant.chat.message[0] && !packet.payload_variant.chat.has_to) {
            uint32_t time = member.heard;
            newTextMessage(p.from, UINT32_MAX, p.channel, packet.payload_variant.chat.message, time, p.id, 0);
        }
        break;
    case 0:
        // a position report: the packet is nothing but where the member is
        if (packet.latitude_i != 0 || packet.longitude_i != 0) {
            member.battery = packet.battery;
            member.hasBattery = packet.battery > 0 && packet.battery <= 100;
            updatePosition(p.from, packet.latitude_i, packet.longitude_i, packet.altitude > 100000 ? 0 : packet.altitude, 0, 32);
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
    // and one as a phone sends it, compressed: the position report "pli_basic" of TAKPacket-SDK's test data
    static const uint8_t compressed[] = {0x00,0x00,0x48,0x25,0x01,0x00,0xA8,0x6E,0x6F,0x64,0x65,0x35,0x20,0xFE,0xBE,0x13,0x3D,0x80,0x85,0x12,0xC0,0x40,0x2B,0x72,0x7A,0x80,0x01,0x2D,0x04,0xC0,0x2D,0xA5,0x98,0xB3,0xE2,0xEB,0x09,0x6E,0x75,0x38,0x49,0x03};
    meshtastic_MeshPacket mesh = meshtastic_MeshPacket_init_zero;
    mesh.from = 0x4be6c36a;
    mesh.to = UINT32_MAX;
    mesh.rx_time = now() - 300;
    mesh.which_payload_variant = meshtastic_MeshPacket_decoded_tag;
    mesh.decoded.portnum = meshtastic_PortNum_ATAK_PLUGIN_V2;
    memcpy(mesh.decoded.payload.bytes, compressed, sizeof(compressed));
    mesh.decoded.payload.size = sizeof(compressed);
    handleTak(mesh);
    prefs.takMode = mode;
}

// -------- the Team screen --------

void KeyboardView_320x240::renderTeam(void)
{
    const std::vector<uint32_t> roster = takRoster();
    const size_t count = c_teamSettings + roster.size();
    teamFocus = std::min(teamFocus, count - 1);

    // the three rows of the mode stay, the roster scrolls below them
    settingRow(content, 2, teamFocus == 0, "TAK mode", !takAvailable() ? "Not in this build" : prefs.takMode ? "On" : "Off", false);
    settingRow(content, 2 + c_settingHeight, teamFocus == 1, "My team", c_teams[std::min<uint8_t>(prefs.takTeam, c_teamCount - 1)].name, false);
    settingRow(content, 2 + 2 * c_settingHeight, teamFocus == 2, "My role", roleName(prefs.takRole), false);
    const int32_t top = 4 + (int32_t)c_teamSettings * c_settingHeight;

    if (!prefs.takMode) {
        lv_obj_t *note = label(content, 10, top + 8, 0, font12, c_muted,
                               "With TAK mode on, this device reports its position as a TAK team member, with its long "
                               "name as the callsign, and shows the team members it hears. Its ordinary position report "
                               "stops for that time.");
        lv_obj_set_width(note, c_width - 20);
        lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_WRAP);
        return;
    }
    if (roster.empty()) {
        lv_obj_t *note = label(content, 10, top + 10, 0, font12, c_muted,
                               "No team member heard yet.");
        lv_obj_set_width(note, c_width - 20);
        lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_WRAP);
        return;
    }

    const size_t focus = teamFocus >= c_teamSettings ? teamFocus - c_teamSettings : 0;
    teamTop = scrollTop(teamTop, focus, roster.size(), c_teamRows - 2);
    const NodeRecord *own = nodeStore.find(ownNode);
    const uint32_t time = now();
    const size_t rows = (size_t)((lv_obj_get_height(content) - top) / c_rowHeight);
    for (size_t i = teamTop; i < roster.size() && i < teamTop + rows; i++) {
        const uint32_t nodeNum = roster[i];
        const TakMember &member = takMembers.at(nodeNum);
        const NodeRecord *node = nodeStore.find(nodeNum);
        const bool stale = validTime(time) && time > member.heard + c_staleSecs;
        char right[24] = "", age[24] = "";
        if (own && node && own->position.hasCoordinates() && node->position.hasCoordinates()) {
            const geo::Leg leg = geo::leg(own->position.latitude, own->position.longitude, node->position.latitude, node->position.longitude);
            char distance[16];
            geo::distanceText(leg.meters, imperialUnits(), distance, sizeof(distance));
            // far away the direction gives way to the distance: the column holds only so much
            if (strlen(distance) > 6)
                snprintf(right, sizeof(right), "%s", distance);
            else
                snprintf(right, sizeof(right), "%s %s", distance, geo::cardinal(leg.bearing));
        }
        if (validTime(time) && time >= member.heard)
            chatTimeString(member.heard, time, age, sizeof(age), twelveHour());
        std::string sub = member.alert ? takAlertName(member.alert) : roleName(member.role);
        if (!member.alert && member.hasBattery)
            sub += " · " + std::to_string(member.battery) + "%";
        if (stale && !member.alert)
            sub += " · stale";
        const uint32_t color = teamColor(member.team);
        const std::string name = takName(nodeNum), chip = shortName(nodeNum);
        listRow(content, top + (int32_t)(i - teamTop) * c_rowHeight, teamFocus == c_teamSettings + i,
                RowSpec{chip.c_str(), color, inkOn(color), true, name.c_str(), sub.c_str(), right, age, 0,
                        member.alert ? 0xE5484Du : 0});
    }
    listScrollbar(content, top, teamTop, roster.size(), rows);
}

void KeyboardView_320x240::teamKey(uint32_t key)
{
    const size_t count = c_teamSettings + (prefs.takMode ? takMembers.size() : 0);
    if (key == LV_KEY_UP && teamFocus > 0)
        teamFocus--;
    else if (key == LV_KEY_DOWN && teamFocus + 1 < count)
        teamFocus++;
}

void KeyboardView_320x240::teamActivate(void)
{
    if (teamFocus == 0) {
        if (!takAvailable()) {
            toast("This build has no TAK mode");
            return;
        }
        prefs.takMode = !prefs.takMode;
        applyTak();
        savePrefs();
        toast(prefs.takMode ? "TAK mode on: position goes out as TAK" : "TAK mode off");
        if (!prefs.takMode && mapView == c_viewTeam)
            setMapView(c_viewAll);
        dirty = true;
        return;
    }
    if (teamFocus == 1) {
        std::vector<std::string> items;
        for (const auto &team : c_teams)
            items.push_back(team.name);
        openPicker(Setting::TakTeam, "My team", std::move(items), {}, prefs.takTeam, "The color ATAK shows this device in");
        return;
    }
    if (teamFocus == 2) {
        std::vector<std::string> items;
        for (const char *role : c_roles)
            items.push_back(role);
        openPicker(Setting::TakRole, "My role", std::move(items), {}, prefs.takRole, "");
        return;
    }
    const std::vector<uint32_t> roster = takRoster();
    if (teamFocus - c_teamSettings < roster.size())
        openNodeMenu(roster[teamFocus - c_teamSettings]); // show on the map, point to it, message, and the rest
}

bool KeyboardView_320x240::teamPick(Setting what, uint32_t value, uint32_t)
{
    if (what == Setting::TakTeam && value < c_teamCount)
        prefs.takTeam = (uint8_t)value;
    else if (what == Setting::TakRole && value < c_roleCount)
        prefs.takRole = (uint8_t)value;
    else
        return false;
    applyTak();
    savePrefs();
    return true;
}

#endif
