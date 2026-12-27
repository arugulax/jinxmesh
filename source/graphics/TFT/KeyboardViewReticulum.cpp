#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#include "graphics/common/ViewController.h"
#include "graphics/view/TFT/KeyboardViewKit.h"
#include "graphics/view/TFT/KeyboardView_320x240.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace kbview;

/**
 * Reticulum: what the view shows and sets when the firmware under it talks Reticulum and LXMF instead of the
 * Meshtastic mesh (JinxMesh for Reticulum). The firmware goes on speaking Meshtastic's messages to the view:
 * an LXMF address that announced itself is a node, a message from it a direct message. So chats, the node
 * list and the map need nothing new. What is different sits here:
 *
 *  - no channels (Reticulum has no key that everyone shares) and no region, preset or slot
 *  - the own LXMF address, to give to others, as text and as a QR code
 *  - the radio profile (the same numbers on every device of a network) and the Reticulum server on Wi-Fi
 *  - contacts: a favorite node is one, and one can be added by its address before it was ever heard
 *
 * All of it comes from the firmware through the functions below, which are not there (null) in any other
 * firmware; then none of this shows.
 */

extern "C" {

// keep in step with reticulum/jinx/JinxRns.h of the firmware
typedef struct {
    uint8_t running;
    uint8_t tcp_online;
    uint8_t lora_online;
    uint8_t lora_heard;
    char address[33];
    char identity[33];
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
    uint16_t stamp_value;   // the announce's network stamp, in 1/256 of a bit; 0 while there is none yet
    uint8_t stamp_working;  // the search still runs: for the first stamp, or for a better one
    uint32_t stamp_tries_k; // candidates tried so far, in thousands
    uint8_t pnode_proven;   // the propagation node in use has taken a message or answered a collection before
    uint8_t airtime_limit;  // percent of any hour the LoRa radio may send; 0: no limit
    uint8_t airtime_used;   // percent of the last hour it did send
    uint32_t airtime_held;  // packets not sent because the limit was reached
    uint32_t link_requests_dropped; // inbound link requests left unanswered because too many came in
} jinxmesh_rns_status_t;

int jinxmesh_rns_status(jinxmesh_rns_status_t *out) __attribute__((weak));
int jinxmesh_rns_announce(void) __attribute__((weak));
int jinxmesh_rns_peer_address(uint32_t node, char out[33]) __attribute__((weak));
int jinxmesh_rns_add_peer(const char *address, const char *name, uint32_t *node) __attribute__((weak));
int jinxmesh_rns_set(const char *key, const char *value) __attribute__((weak));
int jinxmesh_rns_collect(void) __attribute__((weak));
int jinxmesh_rns_paper(uint32_t node, const char *text, char *out, unsigned capacity) __attribute__((weak));
int jinxmesh_rns_path(uint32_t node, uint8_t *hops) __attribute__((weak));
int jinxmesh_rns_find_path(uint32_t node) __attribute__((weak));
}

namespace
{

const uint32_t c_bandwidths[] = {62500, 125000, 250000, 500000};
const int32_t c_powers[] = {2, 5, 8, 11, 14, 17, 20, 22};
const uint32_t c_intervals[] = {0, 600, 1800, 3600, 6 * 3600, 24 * 3600}; // seconds between announces; 0: never by itself

bool status(jinxmesh_rns_status_t &out)
{
    return jinxmesh_rns_status && jinxmesh_rns_status(&out) == 1;
}

/** An address in groups of four, as it is easier to read out and to compare. */
std::string grouped(const char *address, size_t from, size_t count)
{
    std::string out;
    for (size_t i = from; i < from + count && address[i]; i++) {
        if (i > from && (i - from) % 4 == 0)
            out += ' ';
        out += address[i];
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

std::string intervalName(uint32_t seconds)
{
    if (seconds == 0)
        return "Only at the start";
    char buf[24];
    if (seconds < 3600)
        snprintf(buf, sizeof(buf), "Every %u min", (unsigned)(seconds / 60));
    else
        snprintf(buf, sizeof(buf), "Every %u h", (unsigned)(seconds / 3600));
    return buf;
}

/**
 * The network stamp: the proof of work that Reticulum 1.6.2 and later ask of every announce. Until the device
 * has found one (minutes, once per identity), nodes on those releases do not hear it.
 */
std::string stampText(const jinxmesh_rns_status_t &s)
{
    char buf[64];
    if (!s.stamp_value)
        snprintf(buf, sizeof(buf), "Network stamp: in progress, %.1f M tried", s.stamp_tries_k / 1000.0);
    else
        snprintf(buf, sizeof(buf), "Network stamp: %.1f bits%s", s.stamp_value / 256.0, s.stamp_working ? ", improving" : "");
    return buf;
}

std::string linkText(const jinxmesh_rns_status_t &s)
{
    if (!s.running)
        return "Not running";
    if (s.lora_online && s.tcp_online)
        return "LoRa + server";
    if (s.lora_online)
        return "LoRa";
    if (s.tcp_online)
        return "Server";
    return "No link";
}

} // namespace

extern "C" int jinxmesh_network(void) __attribute__((weak));

bool KeyboardView_320x240::rnsBuild(void)
{
    // the Unified Edition carries every network: the one this start runs counts
    return jinxmesh_network ? jinxmesh_network() == 2 : jinxmesh_rns_status != nullptr;
}

std::string KeyboardView_320x240::rnsAddressOf(uint32_t nodeNum) const
{
    char address[33] = {};
    if (nodeNum == ownNode) {
        jinxmesh_rns_status_t s;
        return status(s) ? std::string(s.address) : std::string();
    }
    if (!jinxmesh_rns_peer_address || jinxmesh_rns_peer_address(nodeNum, address) != 1)
        return "";
    return address;
}

/**
 * The Radio tile of Home: what carries the messages right now, and the profile or how many are in reach.
 */
void KeyboardView_320x240::rnsTile(TileView &view) const
{
    jinxmesh_rns_status_t s;
    if (!status(s)) {
        view.value = "--";
        return;
    }
    char buf[40];
    view.value = linkText(s);
    if (s.running && !s.stamp_value)
        snprintf(buf, sizeof(buf), "Stamp in progress"); // not heard by Reticulum 1.6.2 and later until it is there
    else if (s.lora_online)
        snprintf(buf, sizeof(buf), "%.1f · SF%u", s.frequency_hz / 1e6, (unsigned)s.spreading_factor);
    else if (s.tcp_online)
        snprintf(buf, sizeof(buf), "%u heard", (unsigned)s.peers);
    else
        snprintf(buf, sizeof(buf), "OK: Reticulum");
    view.sub = buf;
}

/**
 * Rows of the settings: the Reticulum page, and its entry on the first page in place of Channels and Radio.
 */
void KeyboardView_320x240::rnsRows(Page of, std::vector<SettingRow> &rows) const
{
    jinxmesh_rns_status_t s;
    if (!rnsBuild())
        return;
    const bool have = status(s);
    char buf[64];
    switch (of) {
    case Page::Root: {
        rows.erase(std::remove_if(rows.begin(), rows.end(),
                                  [](const SettingRow &row) { return row.id == Setting::PageChannels || row.id == Setting::PageRadio; }),
                   rows.end());
        // before System, where Radio was: not under a slip of the OK key at the top of the list
        auto system = std::find_if(rows.begin(), rows.end(), [](const SettingRow &row) { return row.id == Setting::PageSystem; });
        rows.insert(system, SettingRow{Setting::PageReticulum, "Reticulum", have ? linkText(s) : "", 0, have && !s.running});
        break;
    }
    case Page::Reticulum: {
        if (!have)
            break;
        rows.push_back({Setting::RnsAddress, "My address", s.running ? grouped(s.address, 0, 8) + " ..." : "none", 0, !s.running});
        rows.push_back({Setting::RnsName, "Display name", s.name});
        rows.push_back({Setting::RnsAnnounce, "Announce now", ""});
        rows.push_back({Setting::RnsAddPeer, "Add a contact by address", ""});
        if (s.running && !s.stamp_value)
            snprintf(buf, sizeof(buf), "%s · stamp in progress", linkText(s).c_str());
        else
            snprintf(buf, sizeof(buf), "%s · %u heard", linkText(s).c_str(), (unsigned)s.peers);
        rows.push_back({Setting::RnsStatus, "Status", buf});
        rows.push_back({Setting::RnsSharePosition, "Send my position with messages", s.share_position ? "On" : "Off"});
        rows.push_back({Setting::RnsCollect, "Collect stored messages now", s.sync_result});
        rows.push_back({Setting::RnsNode, "Propagation node",
                        s.pnode[0] ? grouped(s.pnode, 0, 8) + (s.pnode_mode != 1 ? "" : s.pnode_proven ? " (used before)" : " (nearest, new)")
                                   : s.pnode_mode == 0 ? "None" : "None heard yet",
                        0, s.pnode_mode != 0 && !s.pnode[0]});
        rows.push_back({Setting::RnsSync, "Automatic collection", s.pnode_mode != 2 ? "Requires a manually set node" : intervalName(s.sync_s)});
        rows.push_back({Setting::RnsInterval, "Automatic announce", intervalName(s.announce_s)});
        rows.push_back({Setting::RnsLora, "LoRa radio", !s.lora_enabled ? "Off" : s.lora_online ? "On" : "Not answering", 0,
                        s.lora_enabled && !s.lora_online});
        rows.push_back({Setting::RnsFrequency, "Frequency", megahertz(s.frequency_hz)});
        rows.push_back({Setting::RnsBandwidth, "Bandwidth", kilohertz(s.bandwidth_hz)});
        snprintf(buf, sizeof(buf), "SF%u", (unsigned)s.spreading_factor);
        rows.push_back({Setting::RnsSpread, "Spreading factor", buf});
        snprintf(buf, sizeof(buf), "4/%u", (unsigned)s.coding_rate);
        rows.push_back({Setting::RnsCoding, "Coding rate", buf});
        snprintf(buf, sizeof(buf), "%d dBm", (int)s.power_dbm);
        rows.push_back({Setting::RnsPower, "Transmit power", buf});
        rows.push_back({Setting::RnsLoraNetwork, "LoRa network name", s.lora_network[0] ? s.lora_network : "None"});
        rows.push_back({Setting::RnsLoraPassphrase, "LoRa passphrase", s.lora_has_passphrase ? "Set" : "None"});
        rows.push_back({Setting::RnsTransport, "Relay for others", s.transport ? "On" : "Off"});
        rows.push_back({Setting::RnsServer, "Server on Wi-Fi", s.tcp_host[0] ? s.tcp_host : "None"});
        snprintf(buf, sizeof(buf), "%u", (unsigned)s.tcp_port);
        rows.push_back({Setting::RnsPort, "Server port", buf});
        rows.push_back({Setting::RnsTcpNetwork, "Server network name", s.tcp_network[0] ? s.tcp_network : "None"});
        rows.push_back({Setting::RnsTcpPassphrase, "Server passphrase", s.tcp_has_passphrase ? "Set" : "None"});
        break;
    }
    default:
        break;
    }
}

bool KeyboardView_320x240::rnsSetting(const SettingRow &row)
{
    if (!rnsBuild())
        return false;
    jinxmesh_rns_status_t s;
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
    case Setting::PageReticulum:
        rootFocus = settingFocus;
        page = Page::Reticulum;
        settingFocus = settingTop = 0;
        return true;
    case Setting::RnsAddress: {
        if (!have || !s.running) {
            toast("Reticulum is not running");
            return true;
        }
        std::vector<std::string> lines;
        // short lines: the code takes most of the width
        lines.push_back("LXMF address");
        lines.push_back(grouped(s.address, 0, 12));
        lines.push_back(grouped(s.address, 12, 12));
        lines.push_back(grouped(s.address, 24, 8));
        lines.push_back(s.name);
        openInfo("My address", std::move(lines), s.address);
        return true;
    }
    case Setting::RnsName:
        if (have)
            openEditor(Setting::RnsName, "Display name", s.name, 32, "Name", "Sent with every announce. Empty: the device's name");
        return true;
    case Setting::RnsAnnounce:
        toast(jinxmesh_rns_announce && jinxmesh_rns_announce() == 1 ? "Announced" : "Reticulum is not running");
        return true;
    case Setting::RnsAddPeer:
        openEditor(Setting::RnsAddPeer, "LXMF address of the contact", "", 34, "32 letters and digits",
                   "As shown on the other device; spaces are ignored");
        return true;
    case Setting::RnsSharePosition:
        if (have && jinxmesh_rns_set)
            toast(jinxmesh_rns_set("share_position", s.share_position ? "0" : "1") == 1
                      ? (s.share_position ? "Your position is not shared" : "Your position is visible to everyone you message")
                      : "Not saved",
                  3000);
        dirty = true;
        return true;
    case Setting::RnsCollect:
        toast(jinxmesh_rns_collect && jinxmesh_rns_collect() == 1 ? "Contacting the propagation node" : "Reticulum is not running");
        return true;
    case Setting::RnsNode:
        if (have)
            openEditor(Setting::RnsNode, "Propagation node", s.pnode_mode == 2 ? s.pnode : s.pnode_mode == 1 ? "auto" : "none", 34,
                       "auto, none, or an address", "Stores messages for recipients who are offline. Applies after a restart");
        return true;
    case Setting::RnsSync:
        if (!have)
            return true;
        for (uint32_t seconds : c_intervals)
            add(seconds ? intervalName(seconds) : "On request only", seconds, seconds == s.sync_s);
        openPicker(Setting::RnsSync, "Automatic collection", std::move(items), std::move(values), current,
                   "Only from a manually set node. Applies after a restart");
        return true;
    case Setting::RnsStatus: {
        if (!have)
            return true;
        std::vector<std::string> lines;
        lines.push_back(std::string("Link: ") + linkText(s));
        if (s.lora_online || s.lora_heard) {
            if (s.lora_heard)
                snprintf(buf, sizeof(buf), "LoRa: last heard at %d dBm, SNR %d", (int)s.lora_rssi, (int)s.lora_snr);
            else
                snprintf(buf, sizeof(buf), "LoRa: nothing heard yet");
            lines.push_back(buf);
        }
        if (s.tcp_host[0]) {
            snprintf(buf, sizeof(buf), "Server %s:%u %s", s.tcp_host, (unsigned)s.tcp_port, s.tcp_online ? "connected" : "not reached");
            lines.push_back(buf);
        }
        if (s.running) {
            lines.push_back(stampText(s));
            if (!s.stamp_value)
                lines.push_back("Until it is found, Reticulum 1.6.2+ does not hear this device.");
        }
        snprintf(buf, sizeof(buf), "%u heard · %u paths", (unsigned)s.peers, (unsigned)s.paths);
        lines.push_back(buf);
        snprintf(buf, sizeof(buf), "Announces: %u sent · %u received", (unsigned)s.announces_sent, (unsigned)s.announces_received);
        lines.push_back(buf);
        snprintf(buf, sizeof(buf), "Messages: %u in · %u delivered · %u failed", (unsigned)s.received, (unsigned)s.delivered,
                 (unsigned)s.failed);
        lines.push_back(buf);
        if (s.pnode[0]) {
            snprintf(buf, sizeof(buf), "Node %.8s: %u hops, stamp %u bits", s.pnode, (unsigned)s.pnode_hops, (unsigned)s.pnode_cost);
            lines.push_back(buf);
            if (s.pnode_mode == 1 && !s.pnode_proven)
                lines.push_back("Selected from announces; no messages stored yet.");
            snprintf(buf, sizeof(buf), "%u stored there · %u collected", (unsigned)s.held, (unsigned)s.collected);
            lines.push_back(buf);
        }
        if (s.rejected) {
            snprintf(buf, sizeof(buf), "%u rejected (bad signature, malformed, too long)", (unsigned)s.rejected);
            lines.push_back(buf);
        }
        if (s.lora_enabled && s.airtime_limit) {
            snprintf(buf, sizeof(buf), "Airtime: %u%% of %u%% an hour, %u held back", (unsigned)s.airtime_used, (unsigned)s.airtime_limit,
                     (unsigned)s.airtime_held);
            lines.push_back(buf);
        }
        if (s.link_requests_dropped) {
            snprintf(buf, sizeof(buf), "%u link requests declined (too many)", (unsigned)s.link_requests_dropped);
            lines.push_back(buf);
        }
        if (s.queued) {
            snprintf(buf, sizeof(buf), "%u waiting to be sent", (unsigned)s.queued);
            lines.push_back(buf);
        }
        lines.push_back(s.transport ? "This device relays for others, without checking stamps." : "This device does not relay for others.");
        openInfo("Reticulum", std::move(lines));
        return true;
    }
    case Setting::RnsInterval:
        if (!have)
            return true;
        for (uint32_t seconds : c_intervals)
            add(intervalName(seconds), seconds, seconds == s.announce_s);
        openPicker(Setting::RnsInterval, "Automatic announce", std::move(items), std::move(values), current,
                   "An announce makes this device reachable on the network. Applies after a restart");
        return true;
    case Setting::RnsLora:
        if (have)
            openPicker(Setting::RnsLora, "LoRa radio", {"On", "Off"}, {1, 0}, s.lora_enabled ? 0 : 1, "Applies after a restart");
        return true;
    case Setting::RnsTransport:
        if (have)
            openPicker(Setting::RnsTransport, "Relay for others", {"Off", "On"}, {0, 1}, s.transport ? 1 : 0,
                       "On: acts as a transport node and uses more battery. Applies after a restart");
        return true;
    case Setting::RnsFrequency:
        if (!have)
            return true;
        snprintf(buf, sizeof(buf), "%.3f", s.frequency_hz / 1e6);
        openEditor(Setting::RnsFrequency, "Frequency in MHz", buf, 9, "915.000",
                   "Must match on every device in the network. Applies after a restart");
        return true;
    case Setting::RnsBandwidth:
        if (!have)
            return true;
        for (uint32_t hz : c_bandwidths)
            add(kilohertz(hz), hz, hz == s.bandwidth_hz);
        openPicker(Setting::RnsBandwidth, "Bandwidth", std::move(items), std::move(values), current,
                   "Must match on every device in the network. Applies after a restart");
        return true;
    case Setting::RnsSpread:
        if (!have)
            return true;
        for (uint32_t sf = 7; sf <= 12; sf++) {
            snprintf(buf, sizeof(buf), "SF%u", (unsigned)sf);
            add(buf, sf, sf == s.spreading_factor);
        }
        openPicker(Setting::RnsSpread, "Spreading factor", std::move(items), std::move(values), current,
                   "Higher values increase range and reduce speed. Applies after a restart");
        return true;
    case Setting::RnsCoding:
        if (!have)
            return true;
        for (uint32_t cr = 5; cr <= 8; cr++) {
            snprintf(buf, sizeof(buf), "4/%u", (unsigned)cr);
            add(buf, cr, cr == s.coding_rate);
        }
        openPicker(Setting::RnsCoding, "Coding rate", std::move(items), std::move(values), current, "Applies after a restart");
        return true;
    case Setting::RnsPower:
        if (!have)
            return true;
        for (int32_t power : c_powers) {
            snprintf(buf, sizeof(buf), "%d dBm", (int)power);
            add(buf, (uint32_t)power, power == s.power_dbm);
        }
        openPicker(Setting::RnsPower, "Transmit power", std::move(items), std::move(values), current,
                   "Follow local regulations. Applies after a restart");
        return true;
    case Setting::RnsLoraNetwork:
    case Setting::RnsTcpNetwork:
        if (have)
            openEditor(row.id, "Network name", row.id == Setting::RnsLoraNetwork ? s.lora_network : s.tcp_network, 32, "None",
                       "Used with the passphrase to restrict access to the interface. Applies after a restart");
        return true;
    case Setting::RnsLoraPassphrase:
    case Setting::RnsTcpPassphrase:
        // never shown again: typed anew each time
        openEditor(row.id, "Passphrase", "", 64, "None", "Leave empty to remove. It is not shown again. Applies after a restart");
        popup.secret = true; // can be hidden while it is typed, as the Wi-Fi password
        return true;
    case Setting::RnsServer:
        if (have)
            openEditor(Setting::RnsServer, "Reticulum server on Wi-Fi", s.tcp_host, 63, "Address or name",
                       "A TCP server interface of rnsd. Leave empty for none. Applies after a restart");
        return true;
    case Setting::RnsPort:
        if (!have)
            return true;
        snprintf(buf, sizeof(buf), "%u", (unsigned)s.tcp_port);
        openEditor(Setting::RnsPort, "Server port", buf, 5, "4242", "Applies after a restart");
        return true;
    default:
        return false;
    }
}

bool KeyboardView_320x240::rnsPick(Setting what, uint32_t value)
{
    if (!rnsBuild() || !jinxmesh_rns_set)
        return false;
    const char *key = nullptr;
    switch (what) {
    case Setting::RnsInterval:
        key = "announce_s";
        break;
    case Setting::RnsLora:
        key = "lora";
        break;
    case Setting::RnsSync:
        key = "sync_s";
        break;
    case Setting::RnsTransport:
        key = "transport";
        break;
    case Setting::RnsBandwidth:
        key = "bandwidth_hz";
        break;
    case Setting::RnsSpread:
        key = "spreading_factor";
        break;
    case Setting::RnsCoding:
        key = "coding_rate";
        break;
    case Setting::RnsPower:
        key = "power_dbm";
        break;
    default:
        return false;
    }
    char text[16];
    snprintf(text, sizeof(text), "%u", (unsigned)value);
    toast(jinxmesh_rns_set(key, text) == 1 ? "Saved. Applies after a restart" : "Not saved", 3000);
    dirty = true;
    return true;
}

bool KeyboardView_320x240::rnsEdit(Setting what, const std::string &text, uint32_t target)
{
    if (!rnsBuild())
        return false;
    std::string value = text;
    while (!value.empty() && value.back() == ' ')
        value.pop_back();
    while (!value.empty() && value.front() == ' ')
        value.erase(value.begin());

    switch (what) {
    case Setting::RnsName:
        if (jinxmesh_rns_set && jinxmesh_rns_set("name", value.c_str()) == 1)
            toast("Saved and announced");
        else
            toast("Not saved");
        break;
    case Setting::RnsLoraNetwork:
    case Setting::RnsTcpNetwork:
    case Setting::RnsLoraPassphrase:
    case Setting::RnsTcpPassphrase: {
        const char *key = what == Setting::RnsLoraNetwork      ? "lora_network"
                          : what == Setting::RnsTcpNetwork     ? "tcp_network"
                          : what == Setting::RnsLoraPassphrase ? "lora_passphrase"
                                                               : "tcp_passphrase";
        // a passphrase goes in as typed: spaces at its ends are part of it
        const bool secret = what == Setting::RnsLoraPassphrase || what == Setting::RnsTcpPassphrase;
        toast(jinxmesh_rns_set && jinxmesh_rns_set(key, secret ? text.c_str() : value.c_str()) == 1 ? "Saved. Applies after a restart"
                                                                                                   : "Too long",
              3000);
        break;
    }
    case Setting::RnsNode:
        toast(jinxmesh_rns_set && jinxmesh_rns_set("pnode", value.c_str()) == 1 ? "Saved. Applies after a restart"
                                                                               : "Enter auto, none, or a 32-digit address",
              3000);
        break;
    case Setting::RnsServer:
        toast(jinxmesh_rns_set && jinxmesh_rns_set("tcp_host", value.c_str()) == 1 ? "Saved. Applies after a restart" : "Not saved",
              3000);
        break;
    case Setting::RnsPort:
        toast(jinxmesh_rns_set && jinxmesh_rns_set("tcp_port", value.c_str()) == 1 ? "Saved. Applies after a restart"
                                                                                  : "Enter a port from 1 to 65535",
              3000);
        break;
    case Setting::RnsFrequency: {
        char *end = nullptr;
        const double mhz = strtod(value.c_str(), &end);
        char hz[16];
        snprintf(hz, sizeof(hz), "%u", (unsigned)(mhz * 1e6 + 0.5));
        if (end == value.c_str() || mhz < 137.0 || mhz > 1020.0 || !jinxmesh_rns_set || jinxmesh_rns_set("frequency_hz", hz) != 1)
            toast("Enter a frequency in MHz, such as 915.000", 3000);
        else
            toast("Saved. Applies after a restart", 3000);
        break;
    }
    case Setting::RnsPaper: {
        // short on purpose: every letter makes the code denser, and the screen is small
        static char uri[700];
        if (value.empty())
            break;
        if (!jinxmesh_rns_paper || jinxmesh_rns_paper(target, value.c_str(), uri, sizeof(uri)) <= 0) {
            toast("Not available until its announce is received", 3000);
            break;
        }
        openInfo("Paper message", {"For " + chatName(target), "Scan it into", "Sideband or", "another LXMF", "program."}, uri);
        break;
    }
    case Setting::RnsAddPeer: {
        std::string address;
        for (char c : value) {
            if (c != ' ' && c != '<' && c != '>' && c != ':')
                address += (char)tolower((unsigned char)c);
        }
        uint32_t node = 0;
        if (address.size() != 32 || !jinxmesh_rns_add_peer || jinxmesh_rns_add_peer(address.c_str(), "", &node) != 1) {
            toast("An address has 32 characters: digits and letters a-f", 3000);
            break;
        }
        // a contact from the start: it is kept although nothing was heard from it yet
        if (!favorites.count(node)) {
            meshtastic_AdminMessage msg{};
            msg.which_payload_variant = meshtastic_AdminMessage_set_favorite_node_tag;
            msg.set_favorite_node = node;
            favorites.insert(node);
            controller->sendAdminMessage(msg, ownNode);
        }
        toast("Added. The name appears after the first announce", 3000);
        break;
    }
    default:
        return false;
    }
    dirty = true;
    return true;
}


/** What is known of the way to a node, for its details: "Path: 2 hops" or that none is known. */
std::string KeyboardView_320x240::rnsPathOf(uint32_t nodeNum) const
{
    uint8_t hops = 0;
    if (!jinxmesh_rns_path || nodeNum == ownNode)
        return "";
    if (jinxmesh_rns_path(nodeNum, &hops) != 1)
        return "No known path. Hold OK, then Find a path";
    char buf[40];
    snprintf(buf, sizeof(buf), hops <= 1 ? "Path: direct" : "Path: %u hops", (unsigned)hops);
    return buf;
}

bool KeyboardView_320x240::rnsFindPath(uint32_t nodeNum)
{
    return jinxmesh_rns_find_path && jinxmesh_rns_find_path(nodeNum) == 1;
}

#endif
