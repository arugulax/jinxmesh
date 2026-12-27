#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

/*
 * JinxMesh on MeshCore: what the view shows and sets of the MeshCore side. The firmware built on MeshCore has
 * the jinxmesh_mc_* functions; every other firmware has none of them, and nothing of this shows.
 *
 * The view itself goes on speaking Meshtastic's messages to the firmware: contacts are nodes, MeshCore's
 * channels are the channels, and what the Team screen sends travels as datagrams on a private channel.
 */

#include "graphics/view/TFT/KeyboardView_320x240.h"
#include "graphics/view/TFT/KeyboardViewKit.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

extern "C" {
typedef struct {
    uint8_t running;
    uint8_t radio_online;
    uint8_t radio_heard;
    char key[65];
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
    uint32_t advert_s;
    uint8_t share_position;
    uint32_t airtime_ms;
    uint8_t region_chosen;
    uint8_t path_hash_size;
    char scope[32];
} jinxmesh_mc_status_t;

int jinxmesh_mc_status(jinxmesh_mc_status_t *out) __attribute__((weak));
int jinxmesh_mc_advert(int flood) __attribute__((weak));
int jinxmesh_mc_contact(uint32_t node, char key[65], uint8_t *type, uint8_t *path_hops) __attribute__((weak));
int jinxmesh_mc_reset_path(uint32_t node) __attribute__((weak));
int jinxmesh_mc_forget(uint32_t node) __attribute__((weak));
int jinxmesh_mc_set(const char *key, const char *value) __attribute__((weak));
int jinxmesh_mc_channel_name(uint8_t index, char name[33]) __attribute__((weak));
int jinxmesh_mc_channel_url(uint8_t index, char *url, size_t capacity) __attribute__((weak));
int jinxmesh_mc_contact_url(uint32_t node, char *url, size_t capacity) __attribute__((weak));
}

using namespace kbview;

namespace
{

const uint32_t c_bandwidths[] = {62500, 125000, 250000, 500000};
const int32_t c_powers[] = {2, 5, 8, 11, 14, 17, 20, 22};
// seconds between flooded adverts; 0: never by itself, as MeshCore's companions. Its repeaters advert every 47 hours.
const uint32_t c_intervals[] = {0, 12 * 3600, 24 * 3600, 48 * 3600};

/*
 * The settings MeshCore networks use, by where: frequency in Hz, bandwidth in Hz, spreading factor, coding rate,
 * and the bytes per hop in a path where the network has agreed on more than one (0: not said, one is used).
 * This is the list MeshCore's own apps offer, as published at api.meshcore.nz/api/v1/config on 2026-12-04, names
 * included (see docs/radio_presets.md of MeshCore). It changes now and then: take it anew with a release.
 */
struct Preset {
    const char *name;
    uint32_t frequency, bandwidth;
    uint8_t spread, coding, pathHash;
};
const Preset c_presets[] = {
    {"Australia", 915800000, 250000, 10, 5, 2},
    {"Australia (Narrow)", 916575000, 62500, 7, 7, 2},
    {"Australia (Mid)", 915075000, 125000, 9, 5, 2},
    {"Australia: SA, WA", 923125000, 62500, 8, 8, 2},
    {"Australia: QLD", 923125000, 62500, 8, 5, 2},
    {"Brazil", 923125000, 62500, 8, 8, 0},
    {"Canada", 910525000, 62500, 7, 5, 3},
    {"Costa Rica", 910525000, 125000, 11, 5, 0},
    {"EU/UK (Narrow)", 869618000, 62500, 8, 8, 0},
    {"EU/UK (Deprecated)", 869525000, 250000, 11, 5, 0},
    {"Czech Republic (Narrow)", 869432000, 62500, 7, 5, 2},
    {"EU 433MHz (Long Range)", 433650000, 250000, 11, 5, 0},
    {"EU 433MHz (Narrow)", 433650000, 62500, 8, 8, 0},
    {"Hungary", 869618000, 62500, 7, 5, 2},
    {"Netherlands", 869618000, 62500, 7, 5, 0},
    {"Netherlands (Limburg)", 869618000, 62500, 8, 8, 2},
    {"New Zealand (Narrow)", 917375000, 62500, 7, 5, 2},
    {"New Zealand (Gisborne)", 917375000, 250000, 11, 5, 1},
    {"Portugal 433", 433375000, 62500, 9, 6, 0},
    {"Portugal 868", 869618000, 62500, 7, 6, 0},
    {"Slovakia", 869618000, 62500, 7, 5, 2},
    {"Switzerland", 869618000, 62500, 8, 8, 0},
    {"Thailand", 921000000, 62500, 7, 5, 0},
    {"USA", 910525000, 62500, 7, 5, 0},
    {"USA - Southern California", 927875000, 62500, 7, 5, 3},
    {"Vietnam (Narrow)", 920250000, 62500, 8, 5, 0},
    {"Vietnam (Deprecated)", 920250000, 250000, 11, 5, 0},
};

bool status(jinxmesh_mc_status_t &out)
{
    return jinxmesh_mc_status && jinxmesh_mc_status(&out) == 1;
}

std::string grouped(const char *text, size_t from, size_t count)
{
    std::string out;
    for (size_t i = from; i < from + count && text[i]; i++) {
        if (i > from && (i - from) % 4 == 0)
            out += ' ';
        out += text[i];
    }
    return out;
}

std::string megahertz(uint32_t hz)
{
    char buf[24];
    snprintf(buf, sizeof(buf), "%.3f MHz", hz / 1e6);
    return buf;
}

std::string kilohertz(uint32_t hz)
{
    char buf[24];
    if (hz % 1000)
        snprintf(buf, sizeof(buf), "%.1f kHz", hz / 1e3);
    else
        snprintf(buf, sizeof(buf), "%u kHz", (unsigned)(hz / 1000));
    return buf;
}

std::string hashSizeName(uint8_t bytes)
{
    return bytes <= 1 ? "1 byte" : bytes == 2 ? "2 bytes" : "3 bytes";
}

/* A long channel name's start for the firmware's channel record: at most 11 bytes, no character cut in two. */
std::string recordName(const std::string &whole)
{
    if (whole.size() <= 11)
        return whole;
    size_t cut = 11;
    while (cut > 0 && ((unsigned char)whole[cut] & 0xC0) == 0x80)
        cut--;
    return whole.substr(0, cut);
}

/* The whole names given to channels here, until the firmware has taken the channel and answers with them itself. */
std::string s_named[8];

int hexDigit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

std::string intervalName(uint32_t seconds)
{
    if (seconds == 0)
        return "On request only";
    char buf[24];
    snprintf(buf, sizeof(buf), "Every %u h", (unsigned)(seconds / 3600));
    return buf;
}

std::string linkText(const jinxmesh_mc_status_t &s)
{
    if (!s.running)
        return "Not running";
    if (!s.region_chosen)
        return "No region";
    if (!s.radio_online)
        return "No radio";
    return s.radio_heard ? "On the air" : "Listening";
}

const char *typeName(uint8_t type)
{
    switch (type) {
    case 2:
        return "Repeater";
    case 3:
        return "Room server";
    case 4:
        return "Sensor";
    default:
        return "Chat";
    }
}

} // namespace

extern "C" int jinxmesh_network(void) __attribute__((weak));

bool KeyboardView_320x240::mcBuild(void)
{
    // the Unified Edition carries every network: the one this start runs counts
    return jinxmesh_network ? jinxmesh_network() == 1 : jinxmesh_mc_status != nullptr;
}

/**
 * The Radio tile of Home.
 */
void KeyboardView_320x240::mcTile(TileView &view) const
{
    jinxmesh_mc_status_t s;
    if (!status(s)) {
        view.value = "--";
        return;
    }
    char buf[40];
    view.value = linkText(s);
    snprintf(buf, sizeof(buf), "%.1f · SF%u", s.frequency_hz / 1e6, (unsigned)s.spreading_factor);
    view.sub = buf;
}

/**
 * What Details says about a contact: its key, what it is, and how it is reached.
 */
void KeyboardView_320x240::mcDetail(uint32_t nodeNum, std::vector<std::string> &lines) const
{
    char key[65] = {};
    uint8_t type = 0, hops = 0xFF;
    if (nodeNum == ownNode) {
        jinxmesh_mc_status_t s;
        if (status(s) && s.running) {
            lines.push_back("Key " + grouped(s.key, 0, 16));
            lines.push_back("    " + grouped(s.key, 16, 16) + " ...");
        }
        return;
    }
    if (!jinxmesh_mc_contact || jinxmesh_mc_contact(nodeNum, key, &type, &hops) != 1) {
        lines.push_back("Known by name only, from a channel");
        return;
    }
    lines.push_back(std::string(typeName(type)) + " · key " + grouped(key, 0, 12) + " ...");
    if (type >= 2 && type <= 4)
        // a repeater, a room server and a sensor read only what comes from someone who logged in
        lines.push_back("Cannot receive messages: login required");
    char buf[48];
    if (hops == 0xFF)
        snprintf(buf, sizeof(buf), "No path yet: the next message floods");
    else if (hops == 0)
        snprintf(buf, sizeof(buf), "Path: direct");
    else
        snprintf(buf, sizeof(buf), "Path: over %u repeater%s", (unsigned)hops, hops == 1 ? "" : "s");
    lines.push_back(buf);
}

bool KeyboardView_320x240::mcNodeAction(uint32_t value, uint32_t nodeNum)
{
    if (!mcBuild())
        return false;
    switch (value) {
    case 22:
        toast(jinxmesh_mc_reset_path && jinxmesh_mc_reset_path(nodeNum) == 1 ? "Path cleared: the next message finds a new one"
                                                                             : "No path to clear",
              3000);
        return true;
    case 8:
        // Remove: MeshCore's contact goes as well, or the node would be back at the next start
        if (jinxmesh_mc_forget)
            jinxmesh_mc_forget(nodeNum);
        return true;
    default:
        return false;
    }
}

/**
 * The whole name of a channel: the firmware's channel record holds 11 bytes, MeshCore's names are up to 31.
 */
std::string KeyboardView_320x240::mcChannelName(uint32_t index, const std::string &recorded) const
{
    char name[33] = {};
    if (index < c_max_channels && jinxmesh_mc_channel_name && jinxmesh_mc_channel_name((uint8_t)index, name) == 1 &&
        recordName(name) == recorded)
        return name;
    if (index < 8 && s_named[index].size() > recorded.size() && recordName(s_named[index]) == recorded)
        return s_named[index];
    return recorded;
}

/**
 * A channel is being named: the whole name goes to the MeshCore side, its start is what the record gets.
 */
std::string KeyboardView_320x240::mcNameChannel(uint32_t index, const std::string &whole)
{
    if (index < c_max_channels && jinxmesh_mc_set) {
        char key[20];
        snprintf(key, sizeof(key), "channel_name_%u", (unsigned)index);
        jinxmesh_mc_set(key, whole.size() > 11 ? whole.c_str() : "");
        if (index < 8)
            s_named[index] = whole;
    }
    return recordName(whole);
}

/**
 * A typed channel key: 32 hex digits as MeshCore's apps show it, or base64. 16 bytes, the only size they take.
 */
void KeyboardView_320x240::mcChannelKeyText(uint32_t target, const std::string &text)
{
    std::string value;
    for (char c : text) {
        if (c != ' ')
            value += c;
    }
    uint8_t key[64] = {};
    uint16_t size = 0;
    bool hex = value.size() == 32;
    for (size_t i = 0; hex && i < 32; i++)
        hex = hexDigit(value[i]) >= 0;
    if (hex) {
        for (size_t i = 0; i < 16; i++)
            key[i] = (uint8_t)(hexDigit(value[2 * i]) << 4 | hexDigit(value[2 * i + 1]));
        size = 16;
    } else {
        std::replace(value.begin(), value.end(), '-', '+');
        std::replace(value.begin(), value.end(), '_', '/');
        while (value.size() % 4)
            value.push_back('=');
        if (value.empty() || value.size() > 44 || !base64ToPsk(value, key, size))
            size = 0;
    }
    if (size != 16) {
        toast(size == 32 ? "MeshCore keys are 16 bytes: 32 hex digits" : "Enter the key as 32 hex digits or base64", 4000);
        return;
    }
    saveChannelKey(target, key, 16);
}

/**
 * The channel as the QR code and link MeshCore's apps add it from.
 */
void KeyboardView_320x240::mcShareChannel(uint8_t index)
{
    char url[200] = {};
    if (index >= c_max_channels || !jinxmesh_mc_channel_url || jinxmesh_mc_channel_url(index, url, sizeof(url)) != 1) {
        toast(index < c_max_channels && channels[index].settings.psk.size == 32 ? "MeshCore apps support 16-byte keys only. Set a new key"
                                                                                : "This channel cannot be shared",
              4000);
        return;
    }
    openInfo("Share channel",
             {"# " + chatName(index), keyName(channels[index]), "", "Scan it with a", "MeshCore app.", "", "Adds the channel."}, url);
}


/**
 * Rows of the settings: the MeshCore page, and its entry on the first page in place of Radio.
 */
void KeyboardView_320x240::mcRows(Page of, std::vector<SettingRow> &rows) const
{
    jinxmesh_mc_status_t s;
    if (!mcBuild())
        return;
    const bool have = status(s);
    char buf[64];
    switch (of) {
    case Page::Root: {
        // the radio's settings are MeshCore's here: Meshtastic's presets and slots mean nothing
        rows.erase(std::remove_if(rows.begin(), rows.end(), [](const SettingRow &row) { return row.id == Setting::PageRadio; }), rows.end());
        auto after = std::find_if(rows.begin(), rows.end(), [](const SettingRow &row) {
            return row.id == Setting::PageNotifications || row.id == Setting::PagePosition || row.id == Setting::PageSystem;
        });
        rows.insert(after, SettingRow{Setting::PageMeshCore, "MeshCore", have ? linkText(s) : "", 0, have && (!s.running || !s.radio_online)});
        break;
    }
    case Page::MeshCore: {
        if (!have)
            break;
        rows.push_back({Setting::McKey, "My key", s.running ? grouped(s.key, 0, 8) + " ..." : "none", 0, !s.running});
        rows.push_back({Setting::McName, "Display name", s.name});
        rows.push_back({Setting::McAdvert, "Advert to neighbors", ""});
        rows.push_back({Setting::McAdvertFlood, "Advert through the mesh", ""});
        snprintf(buf, sizeof(buf), s.contacts == 1 ? "%s · %u contact" : "%s · %u contacts", linkText(s).c_str(), (unsigned)s.contacts);
        rows.push_back({Setting::McStatus, "Status", buf});
        rows.push_back({Setting::McSharePosition, "My position in adverts", s.share_position ? "On" : "Off"});
        rows.push_back({Setting::McInterval, "Automatic advert", intervalName(s.advert_s)});
        rows.push_back({Setting::McScope, "Region scope", s.scope[0] ? std::string("#") + s.scope : "None"});
        rows.push_back({Setting::McPreset, "Radio settings by region", s.region_chosen ? "" : "Not selected", 0, !s.region_chosen});
        rows.push_back({Setting::McFrequency, "Frequency", megahertz(s.frequency_hz)});
        rows.push_back({Setting::McBandwidth, "Bandwidth", kilohertz(s.bandwidth_hz)});
        snprintf(buf, sizeof(buf), "SF%u", (unsigned)s.spreading_factor);
        rows.push_back({Setting::McSpread, "Spreading factor", buf});
        snprintf(buf, sizeof(buf), "4/%u", (unsigned)s.coding_rate);
        rows.push_back({Setting::McCoding, "Coding rate", buf});
        snprintf(buf, sizeof(buf), "%d dBm", (int)s.power_dbm);
        rows.push_back({Setting::McPower, "Transmit power", buf});
        rows.push_back({Setting::McPathHash, "Path hash size", hashSizeName(s.path_hash_size)});
        break;
    }
    default:
        break;
    }
}

bool KeyboardView_320x240::mcSetting(const SettingRow &row)
{
    if (!mcBuild())
        return false;
    jinxmesh_mc_status_t s;
    const bool have = status(s);
    char buf[64];
    std::vector<std::string> items;
    std::vector<uint32_t> values;
    int32_t current = -1;
    auto add = [&items, &values, &current](const std::string &name, uint32_t value, bool isCurrent = false) {
        if (isCurrent)
            current = (int32_t)items.size();
        items.push_back(name);
        values.push_back(value);
    };

    switch (row.id) {
    case Setting::PageMeshCore:
        rootFocus = settingFocus;
        page = Page::MeshCore;
        settingFocus = settingTop = 0;
        return true;
    case Setting::McKey: {
        if (!have || !s.running) {
            toast("MeshCore is not running");
            return true;
        }
        std::vector<std::string> lines;
        // the link MeshCore's apps add a contact from, as a QR code; beside it the lines are short
        char url[200] = {};
        const bool link = jinxmesh_mc_contact_url && jinxmesh_mc_contact_url(0, url, sizeof(url)) == 1;
        const size_t perLine = link ? 12 : 16;
        lines.push_back(s.name);
        for (size_t from = 0; from < 64; from += perLine)
            lines.push_back(grouped(s.key, from, perLine));
        if (link)
            lines.push_back("Scan: add me");
        openInfo(link ? "My key, for a MeshCore app" : "My key", std::move(lines), url);
        return true;
    }
    case Setting::McName:
        if (have)
            openEditor(Setting::McName, "Display name", s.name, 31, "Name", "Sent with every advert. Empty: the device's name");
        return true;
    case Setting::McAdvert:
        toast(jinxmesh_mc_advert && jinxmesh_mc_advert(0) == 1 ? "Advert sent to neighbors" : "MeshCore is not running");
        return true;
    case Setting::McAdvertFlood:
        toast(jinxmesh_mc_advert && jinxmesh_mc_advert(1) == 1 ? "Advert sent through the mesh" : "MeshCore is not running");
        return true;
    case Setting::McSharePosition:
        if (have && jinxmesh_mc_set)
            toast(jinxmesh_mc_set("share_position", s.share_position ? "0" : "1") == 1
                      ? (s.share_position ? "Your position is not shared" : "Your position is visible to everyone who receives your adverts")
                      : "Not saved",
                  3000);
        dirty = true;
        return true;
    case Setting::McStatus: {
        if (!have)
            return true;
        std::vector<std::string> lines;
        lines.push_back(std::string("Radio: ") + linkText(s));
        if (s.radio_heard) {
            snprintf(buf, sizeof(buf), "Last heard at %d dBm, SNR %d", (int)s.rssi, (int)s.snr);
            lines.push_back(buf);
        }
        snprintf(buf, sizeof(buf), "Frames: %u in, %u out, %u bad", (unsigned)s.rx, (unsigned)s.tx, (unsigned)s.crc_errors);
        lines.push_back(buf);
        snprintf(buf, sizeof(buf), "Messages: %u in, %u out", (unsigned)s.received, (unsigned)s.sent);
        lines.push_back(buf);
        snprintf(buf, sizeof(buf), "Delivered %u, failed %u, waiting %u", (unsigned)s.delivered, (unsigned)s.failed, (unsigned)s.queued);
        lines.push_back(buf);
        snprintf(buf, sizeof(buf), "Adverts: %u in, %u out", (unsigned)s.adverts_received, (unsigned)s.adverts_sent);
        lines.push_back(buf);
        snprintf(buf, sizeof(buf), s.contacts == 1 ? "%u contact · %u s on the air" : "%u contacts · %u s on the air", (unsigned)s.contacts,
                 (unsigned)(s.airtime_ms / 1000));
        lines.push_back(buf);
        openInfo("MeshCore", std::move(lines));
        return true;
    }
    case Setting::McInterval:
        if (!have)
            return true;
        for (uint32_t seconds : c_intervals)
            add(intervalName(seconds), seconds, seconds == s.advert_s);
        openPicker(Setting::McInterval, "Automatic advert through the mesh", std::move(items), std::move(values), current,
                   "Each advert is repeated by every repeater; standard MeshCore devices do not send these automatically. Applies after a restart");
        return true;
    case Setting::McScope:
        if (have)
            openEditor(Setting::McScope, "Region scope", s.scope, 30, "None",
                       "The region of your mesh, if its repeaters require one. Leave empty for none");
        return true;
    case Setting::McPathHash:
        if (!have)
            return true;
        for (uint32_t bytes = 1; bytes <= 3; bytes++)
            add(hashSizeName((uint8_t)bytes), bytes, bytes == s.path_hash_size);
        openPicker(Setting::McPathHash, "Path hash size", std::move(items), std::move(values), current,
                   "As agreed on your mesh. Set by the region's settings");
        return true;
    case Setting::McPreset:
        if (!have)
            return true;
        for (uint32_t i = 0; i < sizeof(c_presets) / sizeof(c_presets[0]); i++)
            // the first that fits is the one shown as in use: some places share their settings
            add(c_presets[i].name, i,
                current < 0 && c_presets[i].frequency == s.frequency_hz && c_presets[i].bandwidth == s.bandwidth_hz &&
                    c_presets[i].spread == s.spreading_factor && c_presets[i].coding == s.coding_rate &&
                    (c_presets[i].pathHash ? c_presets[i].pathHash : 1) == s.path_hash_size);
        if (!s.region_chosen)
            current = -1; // nothing is in use until one is picked
        openPicker(Setting::McPreset, s.region_chosen ? "Radio settings by region" : "Device location", std::move(items),
                   std::move(values), current,
                   s.region_chosen ? "Settings used by MeshCore in that region. Confirm with your local group. Applies after a restart"
                                   : "The radio stays off until a region is selected, because each region has its own frequency");
        return true;
    case Setting::McFrequency:
        if (!have)
            return true;
        snprintf(buf, sizeof(buf), "%.3f", s.frequency_hz / 1e6);
        openEditor(Setting::McFrequency, "Frequency in MHz", buf, 8, "910.525", "Must match the rest of your mesh. Applies after a restart");
        return true;
    case Setting::McBandwidth:
        if (!have)
            return true;
        for (uint32_t hz : c_bandwidths)
            add(kilohertz(hz), hz, hz == s.bandwidth_hz);
        openPicker(Setting::McBandwidth, "Bandwidth", std::move(items), std::move(values), current, "Applies after a restart");
        return true;
    case Setting::McSpread:
        if (!have)
            return true;
        for (uint32_t sf = 5; sf <= 12; sf++) {
            snprintf(buf, sizeof(buf), "SF%u", (unsigned)sf);
            add(buf, sf, sf == s.spreading_factor);
        }
        openPicker(Setting::McSpread, "Spreading factor", std::move(items), std::move(values), current,
                   "Higher values increase range and reduce speed. Applies after a restart");
        return true;
    case Setting::McCoding:
        if (!have)
            return true;
        for (uint32_t cr = 5; cr <= 8; cr++) {
            snprintf(buf, sizeof(buf), "4/%u", (unsigned)cr);
            add(buf, cr, cr == s.coding_rate);
        }
        openPicker(Setting::McCoding, "Coding rate", std::move(items), std::move(values), current, "Applies after a restart");
        return true;
    case Setting::McPower:
        if (!have)
            return true;
        for (int32_t power : c_powers) {
            snprintf(buf, sizeof(buf), "%d dBm", (int)power);
            add(buf, (uint32_t)power, power == s.power_dbm);
        }
        openPicker(Setting::McPower, "Transmit power", std::move(items), std::move(values), current,
                   "Follow local regulations. Applies after a restart");
        return true;
    default:
        return false;
    }
}

bool KeyboardView_320x240::mcPick(Setting what, uint32_t value)
{
    if (!mcBuild() || !jinxmesh_mc_set)
        return false;
    const char *key = nullptr;
    switch (what) {
    case Setting::McInterval:
        key = "advert_s";
        break;
    case Setting::McBandwidth:
        key = "bandwidth_hz";
        break;
    case Setting::McSpread:
        key = "spreading_factor";
        break;
    case Setting::McCoding:
        key = "coding_rate";
        break;
    case Setting::McPower:
        key = "power_dbm";
        break;
    case Setting::McPathHash: {
        char number[4];
        snprintf(number, sizeof(number), "%u", (unsigned)value);
        toast(jinxmesh_mc_set("path_hash_size", number) == 1 ? "Saved" : "Not saved");
        dirty = true;
        return true;
    }
    case Setting::McPreset: {
        if (value >= sizeof(c_presets) / sizeof(c_presets[0]))
            return true;
        const Preset &preset = c_presets[value];
        char number[16];
        bool ok = true;
        snprintf(number, sizeof(number), "%u", (unsigned)preset.frequency);
        ok = jinxmesh_mc_set("frequency_hz", number) == 1 && ok;
        snprintf(number, sizeof(number), "%u", (unsigned)preset.bandwidth);
        ok = jinxmesh_mc_set("bandwidth_hz", number) == 1 && ok;
        snprintf(number, sizeof(number), "%u", (unsigned)preset.spread);
        ok = jinxmesh_mc_set("spreading_factor", number) == 1 && ok;
        snprintf(number, sizeof(number), "%u", (unsigned)preset.coding);
        ok = jinxmesh_mc_set("coding_rate", number) == 1 && ok;
        snprintf(number, sizeof(number), "%u", (unsigned)(preset.pathHash ? preset.pathHash : 1));
        ok = jinxmesh_mc_set("path_hash_size", number) == 1 && ok;
        jinxmesh_mc_status_t before;
        const bool first = status(before) && !before.region_chosen;
        // the first choice starts the radio; a later one is taken up at the next start
        ok = jinxmesh_mc_set("region_chosen", "1") == 1 && ok;
        // nothing adverts through the mesh by itself: after the first setup the user is told how to be found
        toast(!ok ? "Not saved"
                  : first ? "The radio is starting. To be discovered at a distance, use Advert through the mesh in Settings, MeshCore"
                          : "Saved. Applies after a restart",
              first ? 6000 : 3000);
        dirty = true;
        return true;
    }
    default:
        return false;
    }
    char number[16];
    snprintf(number, sizeof(number), "%d", (int)value);
    toast(jinxmesh_mc_set(key, number) == 1 ? "Saved. Applies after a restart" : "Not saved", 3000);
    dirty = true;
    return true;
}

bool KeyboardView_320x240::mcEdit(Setting what, const std::string &text, uint32_t)
{
    if (!mcBuild())
        return false;
    std::string value = text;
    while (!value.empty() && value.back() == ' ')
        value.pop_back();
    while (!value.empty() && value.front() == ' ')
        value.erase(value.begin());

    switch (what) {
    case Setting::McName:
        if (jinxmesh_mc_set && jinxmesh_mc_set("name", value.c_str()) == 1) {
            if (jinxmesh_mc_advert)
                jinxmesh_mc_advert(0);
            toast("Saved and sent to neighbors");
        } else {
            toast("Not saved");
        }
        break;
    case Setting::McScope: {
        while (!value.empty() && value.front() == '#')
            value.erase(value.begin());
        if (jinxmesh_mc_set && jinxmesh_mc_set("scope", value.c_str()) == 1)
            toast(value.empty() ? "No region: sent messages are not tagged" : ("Sent messages are tagged for #" + value).c_str(), 3000);
        else
            toast("A region name can contain only letters, digits, and -", 3000);
        break;
    }
    case Setting::McFrequency: {
        char *end = nullptr;
        const double mhz = strtod(value.c_str(), &end);
        char hz[16];
        snprintf(hz, sizeof(hz), "%u", (unsigned)(mhz * 1e6 + 0.5));
        if (end == value.c_str() || mhz < 137.0 || mhz > 1020.0 || !jinxmesh_mc_set || jinxmesh_mc_set("frequency_hz", hz) != 1)
            toast("Enter a frequency in MHz, such as 910.525", 3000);
        else {
            jinxmesh_mc_status_t before;
            const bool first = status(before) && !before.region_chosen;
            jinxmesh_mc_set("region_chosen", "1"); // a frequency that was typed is a choice as well
            toast(first ? "Saved. The radio is starting" : "Saved. Applies after a restart", 3000);
        }
        break;
    }
    default:
        return false;
    }
    dirty = true;
    return true;
}

/**
 * First start: MeshCore's frequency differs by region, so the radio waits until the user says where the device is.
 */
bool KeyboardView_320x240::mcAskRegion(void)
{
    jinxmesh_mc_status_t s;
    if (!mcBuild() || !status(s) || s.region_chosen)
        return false;
    activateSetting(SettingRow{Setting::McPreset, "", ""});
    return true;
}

#endif
