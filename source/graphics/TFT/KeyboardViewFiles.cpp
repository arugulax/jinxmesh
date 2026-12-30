#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#include "graphics/map/MapCard.h"
#include "graphics/map/MapRegions.h"
#include "comms/UploadServer.h"
#include "graphics/common/ViewController.h"
#include "graphics/driver/DisplayDriver.h"
#include "graphics/view/TFT/KeyboardViewKit.h"
#include "graphics/view/TFT/KeyboardView_320x240.h"
#include "storage/IStorage.h"
#include "util/ILog.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(ARDUINO_ARCH_ESP32)
#include <ESPmDNS.h>
#include <WiFi.h>
#endif

using namespace kbview;

namespace
{

constexpr uint32_t c_wifiInterval = 1000;  // ms between two looks at the connection
constexpr uint32_t c_uploadBudget = 30;    // ms of a pass the upload page may use
constexpr uint32_t c_scanTimeout = 15000;  // ms
constexpr uint32_t c_wifiParkTime = 60000; // ms of dark screen after which an unused Wi-Fi link is dropped
constexpr size_t c_maxEntries = 200;       // of a folder in the file browser
constexpr uint32_t c_fileOpen = 0, c_fileRename = 1, c_fileDelete = 2; // what OK held on a file offers
constexpr size_t c_viewBytes = 24 * 1024;  // of a text file, the beginning that is shown
constexpr size_t c_viewLines = 800;
constexpr int32_t c_viewWidth = 282;       // px of a line on the sheet
constexpr uint32_t c_typeName = UINT32_MAX; // "enter a name" in the list of networks
constexpr uint32_t c_keepIfEmpty = 1;       // target of the password editor: an empty line keeps the stored password
constexpr uint32_t c_consentTarget = 1;     // target of the question whether to take files from a computer
constexpr uint32_t c_consentYes = 3, c_consentNo = 4;
const char *const c_hostName = "m9";
const char *const c_mountAgain = "/mount"; // entry of the file list that mounts the card; no listed name has a slash

// one view, so one of each
UploadServer *server = nullptr;
std::string consentAsked; // computer the question on the screen is about
uint32_t mountedGeneration = 0; // of the storage when it was mounted
bool cardLost = false;          // the storage gave the card up: tried again by cardTask(), or when asked
uint8_t cardTries = 0;
uint32_t cardTriedAt = 0;
constexpr uint32_t c_cardWaits[] = {2000, 5000, 15000, 60000, 300000}; // ms before each try; the last one stays
std::vector<std::string> foundNetworks;
#if defined(ARDUINO_ARCH_ESP32)
std::string activeSsid, activePassword; // what the connection was started with
bool scanning = false;
uint32_t scanStarted = 0;
bool roaming = false;         // the search is the view's own, for a saved network in reach
uint32_t tryStarted = 0;      // tick the connection attempt began at; 0: none
uint32_t roamWait = 15000;    // ms without a connection before the next search; doubles up to two minutes
constexpr uint32_t c_roamFirst = 15000, c_roamMost = 120000;
#endif

std::string sizeText(uint64_t bytes)
{
    char buf[24];
    // thousands, as cards are sold and as the list of maps counts
    if (bytes >= 1000000000ULL)
        snprintf(buf, sizeof(buf), "%.1f GB", (double)bytes / 1e9);
    else if (bytes >= 1000000)
        snprintf(buf, sizeof(buf), "%.1f MB", (double)bytes / 1e6);
    else if (bytes >= 1000)
        snprintf(buf, sizeof(buf), "%u kB", (unsigned)(bytes / 1000));
    else
        snprintf(buf, sizeof(buf), "%u bytes", (unsigned)bytes);
    return buf;
}

// last part of a path
std::string baseName(const std::string &path)
{
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string joined(const std::string &folder, const std::string &name)
{
    return folder == "/" ? "/" + name : folder + "/" + name;
}

// end of a text that is too long for its place
std::string tail(const std::string &text, size_t length)
{
    return text.size() <= length ? text : "..." + text.substr(text.size() - length + 3);
}

} // namespace

bool KeyboardView_320x240::ensureStorage(void)
{
    if (!storage)
        storage = createStorage().release();
    // the storage lets a card go that stopped answering (pulled without Eject); the view follows it
    if (storage && mounted && storage->generation() != mountedGeneration) {
        mounted = false;
        cardLost = true;
        cardTries = 0;
        cardTriedAt = lv_tick_get();
        ILOG_WARN("SD card gone; it is mounted again in a moment");
    }
    // a lost card is mounted again by cardTask() or when asked, not here: each try holds the user interface
    if (storage && !mounted && !cardLost) {
        mounted = storage->mount() == IStorage::Status::Ok;
        mountedGeneration = storage->generation();
    }
    return mounted;
}

/**
 * For a screen the user opened that needs the card: one that was lost gets one more try at once.
 */
bool KeyboardView_320x240::askStorage(void)
{
    if (ensureStorage())
        return true;
    if (!cardLost)
        return false;
    cardLost = false;
    if (ensureStorage())
        return true;
    cardLost = true;
    cardTriedAt = lv_tick_get();
    return false;
}

/**
 * A card gives wrong answers for a moment now and then (when Wi-Fi draws its most, for one) and is fine after that.
 * It is mounted again by itself, less and less often. True when it just came back.
 */
bool KeyboardView_320x240::cardTask(void)
{
    if (storage && mounted && storage->generation() != mountedGeneration)
        ensureStorage(); // notes that it is gone
    if (!cardLost || mounted)
        return false;
    constexpr size_t last = sizeof(c_cardWaits) / sizeof(c_cardWaits[0]) - 1;
    if (lv_tick_elaps(cardTriedAt) < c_cardWaits[std::min<size_t>(cardTries, last)])
        return false;
    if (cardTries < last)
        cardTries++;
    if (!askStorage())
        return false;
    ILOG_INFO("SD card mounted again");
    return true;
}

const char *KeyboardView_320x240::noCardText(void) const
{
    return cardLost ? "The SD card is not responding" : "No SD card";
}

// -------- Wi-Fi --------

void KeyboardView_320x240::updateNetworkConfig(const meshtastic_Config_NetworkConfig &cfg)
{
    network = cfg;
    // start from what the radio knows
    if (prefs.ssid.empty() && cfg.wifi_ssid[0]) {
        prefs.ssid = cfg.wifi_ssid;
        prefs.password = cfg.wifi_psk;
    }
    applyWifi();
}

/**
 * A stored password is not read back: the editor starts empty. What is typed shows, or stars after Up. Where one is
 * stored, an empty line keeps it.
 */
void KeyboardView_320x240::openWifiPassword(bool keepIfEmpty)
{
    openEditor(Setting::WifiPassword, ("Password of " + prefs.ssid).c_str(), "", 64, keepIfEmpty ? "New password" : "Password",
               keepIfEmpty ? "Leave empty to keep the current password" : "Leave empty for an open network", keepIfEmpty ? c_keepIfEmpty : 0);
    popup.secret = true;
}

/**
 * Brings the connection in line with the preferences. A radio that runs Wi-Fi itself is left
 * alone and only used.
 */
void KeyboardView_320x240::applyWifi(void)
{
#if defined(ARDUINO_ARCH_ESP32)
    const bool want = prefs.wifi && !prefs.ssid.empty() && !network.wifi_enabled && !wifiParked;
    wifiAgain = false;
    if (wifiStarted && (!want || prefs.ssid != activeSsid || prefs.password != activePassword)) {
        if (!mapregions::quiet()) {
            wifiAgain = true; // a connection is still being made, see below: once it is through
            return;
        }
        if (uploading)
            toggleUpload();
        // the tile fetchers hold open connections whose buffers belong to the Wi-Fi driver: closed after it is
        // gone, they crash. So they go first.
        mapregions::suspend(true);
        if (wifiUp) {
            wifiUp = false;
            applyTileDownload();
        }
        mapregions::closeTiles(); // the worker that used it has ended
        MDNS.end();
        WiFi.disconnect(true);
        wifiStarted = false;
        ILOG_INFO("Wi-Fi off");
    }
    mapregions::wake();
    if (want && !wifiStarted) {
        WiFi.persistent(false); // or the driver writes the network and its password to its own storage, in clear
        WiFi.mode(WIFI_STA);
        WiFi.setHostname(c_hostName);
        WiFi.setAutoReconnect(true);
        WiFi.begin(prefs.ssid.c_str(), prefs.password.empty() ? nullptr : prefs.password.c_str());
        // no modem sleep: the driver's sleep between beacons crashed on the M9 with little internal memory left
        // (StoreProhibited in esp_timer, from pm_sleep), and a download is faster awake
        WiFi.setSleep(false);
        activeSsid = prefs.ssid;
        activePassword = prefs.password;
        wifiStarted = true;
        tryStarted = lv_tick_get() | 1;
        ILOG_INFO("Wi-Fi connecting to %s", prefs.ssid.c_str());
    }
#else
    if (!prefs.wifi && uploading)
        toggleUpload();
#endif
    wifiChecked = 0;
    dirty = true;
}

bool KeyboardView_320x240::wifiConnected(void) const
{
#if defined(ARDUINO_ARCH_ESP32)
    return (wifiStarted || network.wifi_enabled) && WiFi.status() == WL_CONNECTED;
#elif defined(ARCH_PORTDUINO)
    return prefs.wifi; // the network of the host
#else
    return false;
#endif
}

std::string KeyboardView_320x240::wifiAddress(void) const
{
#if defined(ARDUINO_ARCH_ESP32)
    return WiFi.localIP().toString().c_str();
#else
    return "127.0.0.1";
#endif
}

/**
 * Looks after the connection once a second and serves the upload page in between.
 */
void KeyboardView_320x240::wifiTask(void)
{
    if (mounted && storage && storage->generation() != mountedGeneration)
        ensureStorage(); // the card went away: what shows it learns at once
    if (server) {
        server->poll(c_uploadBudget);
        // a computer that gave the right code waits for a yes; asked on the Receive screen only
        const bool asked = menu == Menu::Pick && popup.what == Setting::Upload && popup.target == c_consentTarget;
        if (!consentAsked.empty() && !asked) {
            // the question went away unanswered (lock, another prompt, Home): the computer stays waiting and is asked
            // again on the Receive screen; only Esc or No is a no
            consentAsked.clear();
        }
        if (consentAsked.empty() && menu == Menu::Info && popup.what == Setting::Upload) {
            const std::string who = server->asking();
            if (!who.empty()) {
                consentAsked = who;
                openPicker(Setting::Upload, ("Accept files from " + who + "?").c_str(), {"Accept", "No"},
                           {c_consentYes, c_consentNo}, 0, "The code is correct. Esc: decline", c_consentTarget);
            }
        }
        // new town data is arriving: the old file must not be read on through a handle that is no longer its own
        // the card does not tell upper case from lower: any spelling of the name is that file
        if (server->busy() && strcasecmp(server->file().c_str(), "/geo/towns.bin") == 0 &&
            towns.state() != TownIndex::State::Closed) {
            towns.close();
            ownTownKnown = false;
            townCache.clear();
        }
    }
    if (wifiChecked && lv_tick_elaps(wifiChecked) < c_wifiInterval)
        return;
    wifiChecked = lv_tick_get();

#if defined(ARDUINO_ARCH_ESP32)
    if (wifiAgain)
        applyWifi();
    // A Wi-Fi link costs more than everything else together and keeps the processor from sleeping. Behind a dark
    // screen only the upload page and a map download use it; without those the link goes and comes back with the screen.
    if (wifiStarted && screenOff && !uploading && !scanning && !mapregions::progress().busy() && !mapregions::netBusy() && lv_tick_elaps(screenOffAt) >= c_wifiParkTime) {
        wifiParked = true;
        applyWifi();
    }
#endif

    const bool up = wifiConnected();
    if (up != wifiUp) {
        wifiUp = up;
        ILOG_INFO("Wi-Fi %s", up ? "connected" : "lost");
#if defined(ARDUINO_ARCH_ESP32)
        if (up && wifiStarted) {
            if (MDNS.begin(c_hostName))
                MDNS.addService("http", "tcp", UploadServer::c_port);
        }
#endif
        applyTileDownload();
        dirty = true;
    }

#if defined(ARDUINO_ARCH_ESP32)
    if (up) {
        tryStarted = 0;
        roamWait = c_roamFirst;
    }
    // no connection for a while and more than one network saved: look which of them is in reach
    if (wifiStarted && !up && !scanning && !uploading && wifiKnown.size() > 1 && tryStarted && menu == Menu::None &&
        lv_tick_elaps(tryStarted) >= roamWait) {
        WiFi.disconnect(false); // a search does not run next to a connection attempt
        WiFi.scanNetworks(true);
        scanning = roaming = true;
        scanStarted = lv_tick_get();
        roamWait = std::min(roamWait * 2, c_roamMost);
    }
    if (scanning) {
        const int16_t found = WiFi.scanComplete();
        if (found != WIFI_SCAN_RUNNING || lv_tick_elaps(scanStarted) > c_scanTimeout) {
            scanning = false;
            foundNetworks.clear();
            std::vector<std::string> items;
            std::vector<uint32_t> values;
            char buf[16];
            const bool own = roaming;
            roaming = false;
            int best = -1000;
            size_t bestKnown = wifiKnown.size();
            for (int16_t i = 0; i < found && foundNetworks.size() < 20; i++) {
                const std::string name = WiFi.SSID(i).c_str();
                if (name.empty() || std::find(foundNetworks.begin(), foundNetworks.end(), name) != foundNetworks.end())
                    continue;
                const auto known = std::find_if(wifiKnown.begin(), wifiKnown.end(),
                                                [&name](const KnownNetwork &k) { return k.ssid == name; });
                if (known != wifiKnown.end() && !known->lost && (int)WiFi.RSSI(i) > best) {
                    best = (int)WiFi.RSSI(i);
                    bestKnown = (size_t)(known - wifiKnown.begin());
                }
                snprintf(buf, sizeof(buf), "  %d dBm", (int)WiFi.RSSI(i));
                values.push_back(foundNetworks.size());
                foundNetworks.push_back(name);
                items.push_back(name + buf + (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "  open" : "") +
                                (known != wifiKnown.end() ? "  saved" : ""));
            }
            WiFi.scanDelete();
            if (own && bestKnown < wifiKnown.size() && wifiKnown[bestKnown].ssid != prefs.ssid) {
                // the strongest saved network in reach becomes the one in use
                ILOG_INFO("Wi-Fi moves to %s", wifiKnown[bestKnown].ssid.c_str());
                prefs.ssid = wifiKnown[bestKnown].ssid;
                prefs.password = wifiKnown[bestKnown].password;
                passwordLost = false;
                roamWait = c_roamFirst;
                savePrefs();
            }
            // the search took the connection attempt down, or switched the radio on
            if (wifiStarted) {
                activeSsid.clear();
                applyWifi();
            } else if (!network.wifi_enabled) {
                WiFi.mode(WIFI_OFF);
            }
            if (!own && menu == Menu::None && tab == Tab::Settings) {
                items.push_back("Enter a name");
                values.push_back(c_typeName);
                openPicker(Setting::WifiNetwork, "Network", std::move(items), std::move(values), -1,
                           foundNetworks.empty() ? "No networks found" : "");
            }
        }
    }
#endif

    if (uploading && menu == Menu::Info && popup.what == Setting::Upload)
        showUpload();
}

/**
 * Lists the networks in reach; one of them or a typed name becomes the network of the view.
 */
void KeyboardView_320x240::openNetworks(void)
{
    if (network.wifi_enabled) {
        toast("Wi-Fi is managed by the radio");
        return;
    }
#if defined(ARDUINO_ARCH_ESP32)
    if (scanning && roaming)
        roaming = false; // the search that is running now ends in the list
    if (scanning) {
        toast("Searching for networks", 4000);
        return;
    }
    if (!wifiStarted) {
        WiFi.persistent(false); // as in applyWifi(): whichever comes first starts the driver
        WiFi.mode(WIFI_STA);
    } else if (!wifiUp)
        WiFi.disconnect(false); // a search does not run next to a connection attempt
    WiFi.scanNetworks(true);
    scanning = true;
    scanStarted = lv_tick_get();
    toast("Searching for networks", 4000);
#else
    foundNetworks = {"Home network", "Workshop", "Guest"};
    openPicker(Setting::WifiNetwork, "Network", {"Home network  -52 dBm", "Workshop  -71 dBm", "Guest  -80 dBm  open", "Enter a name"},
               {0, 1, 2, c_typeName});
#endif
}

/**
 * The network in use goes into the list of saved ones, or its password there is brought up to date. A full list
 * loses its oldest entry.
 */
void KeyboardView_320x240::rememberNetwork(void)
{
    if (prefs.ssid.empty())
        return;
    for (KnownNetwork &known : wifiKnown) {
        if (known.ssid == prefs.ssid) {
            known.password = prefs.password;
            known.lost = false;
            return;
        }
    }
    if (wifiKnown.size() >= c_maxNetworks)
        wifiKnown.erase(wifiKnown.begin());
    KnownNetwork known;
    known.ssid = prefs.ssid;
    known.password = prefs.password;
    wifiKnown.push_back(std::move(known));
}

/**
 * Makes a saved network the one in use and connects to it; one whose password is lost asks for it.
 */
void KeyboardView_320x240::useNetwork(size_t index)
{
    if (index >= wifiKnown.size())
        return;
    prefs.ssid = wifiKnown[index].ssid;
    prefs.password = wifiKnown[index].password;
    passwordLost = wifiKnown[index].lost;
    if (passwordLost) {
        openWifiPassword(false);
        return;
    }
    prefs.wifi = true;
    savePrefs();
    applyWifi();
    toast(("Connecting to " + prefs.ssid).c_str());
}

void KeyboardView_320x240::openSavedNetworks(void)
{
    if (wifiKnown.empty()) {
        toast("No network saved yet");
        return;
    }
    std::vector<std::string> items;
    int32_t current = -1;
    for (size_t i = 0; i < wifiKnown.size(); i++) {
        items.push_back(wifiKnown[i].ssid + (wifiKnown[i].lost ? "  (password required)" : ""));
        if (wifiKnown[i].ssid == prefs.ssid)
            current = (int32_t)i;
    }
    openPicker(Setting::WifiSaved, "Saved networks", std::move(items), {}, current,
               "If one is out of range, the strongest available is used");
}

// -------- upload page --------

/**
 * Esc on the question whether to take files from a computer: a no, as the picker says.
 */
void KeyboardView_320x240::refuseConsent(void)
{
    if (menu == Menu::Pick && popup.what == Setting::Upload && popup.target == c_consentTarget && server &&
        !consentAsked.empty()) {
        server->answer(consentAsked, false);
        consentAsked.clear();
    }
}

void KeyboardView_320x240::toggleUpload(void)
{
    if (uploading) {
        delete server;
        server = nullptr;
        consentAsked.clear();
        uploading = false;
        if (menu == Menu::Info && popup.what == Setting::Upload)
            closeMenu();
        toast("File transfer stopped");
        dirty = true;
        return;
    }
    if (!wifiUp) {
        toast(prefs.wifi || network.wifi_enabled ? "Wi-Fi is not connected yet" : "Turn Wi-Fi on first");
        return;
    }
    if (!ensureStorage()) {
        toast(cardLost ? "The SD card is not responding. Mount it again in Files" : "No SD card");
        return;
    }
    server = new UploadServer(*storage);
    uploading = true; // clockTask() keeps the radio from thinking that the screen went away
    showUpload();
}

/**
 * Where the upload page is, with the code it asks for; the QR code carries both.
 */
void KeyboardView_320x240::showUpload(void)
{
    if (!server)
        return;
    char buf[64];
    const std::string address = wifiAddress();
    std::vector<std::string> lines = {"Open in a browser", address, "port " + std::to_string(UploadServer::c_port), "",
                                      std::string("Code ") + server->code(), "Not encrypted:", "trusted networks only", ""};
    if (server->locked()) {
        lines.push_back("Locked: too many");
        lines.push_back("incorrect codes");
    }
    if (server->busy()) {
        const uint64_t expected = server->expected();
        snprintf(buf, sizeof(buf), "%u%% of %s", (unsigned)(expected ? server->received() * 100 / expected : 0),
                 sizeText(expected).c_str());
        lines.push_back(tail(baseName(server->file()), 17));
        lines.push_back(buf);
    } else if (server->saved() || server->failed()) {
        snprintf(buf, sizeof(buf), server->saved() == 1 ? "%u file saved" : "%u files saved", (unsigned)server->saved());
        lines.push_back(buf);
        if (server->failed()) {
            snprintf(buf, sizeof(buf), "%u failed", (unsigned)server->failed());
            lines.push_back(buf);
        }
    } else {
        lines.push_back(wifiUp ? "Waiting for files" : "Wi-Fi not connected");
    }
    if (menu == Menu::Info && popup.what == Setting::Upload) {
        // already on screen: only what changed
        if (popup.lines != lines) {
            popup.lines = std::move(lines);
            dirty = true;
        }
        return;
    }
    snprintf(buf, sizeof(buf), "http://%s:%u/?c=%s", address.c_str(), (unsigned)UploadServer::c_port, server->code());
    openInfo("Receiving files", std::move(lines), buf);
    popup.what = Setting::Upload;
}

// -------- file browser --------

std::string KeyboardView_320x240::cardSpace(void) const
{
    // the settings are drawn often, and the card is slow to ask
    static std::string text;
    static uint32_t asked = 0, mount = 0;
    if (!storage || !mounted)
        return "No SD card";
    if (text.empty() || mount != storage->generation() || lv_tick_elaps(asked) > 5000) {
        StorageInfo info;
        text = storage->info(info) && info.statsValid && info.size ? sizeText(info.free) + " free of " + sizeText(info.size) : "Not known";
        asked = lv_tick_get();
        mount = storage->generation();
    }
    return text;
}

/**
 * A folder of the card as a list: folders first. OK enters a folder or shows a text; OK held on either asks what to
 * do with it.
 */
void KeyboardView_320x240::openFiles(const std::string &path, size_t focus)
{
    if (!ensureStorage()) {
        filesPath = "/";
        fileNames = {c_mountAgain};
        openPicker(Setting::Files, "SD card", {"Mount the SD card again"}, {}, -1,
                   cardLost ? "The SD card is not responding. Insert it, then mount" : "No SD card");
        return;
    }
    std::vector<std::pair<std::string, bool>> entries;
    bool more = false;
    const bool listed = storage->list(path.c_str(), [&entries, &more](const char *name, bool isDir) {
        if (entries.size() < c_maxEntries)
            entries.emplace_back(name, isDir);
        else
            more = true;
    });
    if (!listed && path != "/") {
        openFiles("/");
        return;
    }
    std::sort(entries.begin(), entries.end(), [](const std::pair<std::string, bool> &a, const std::pair<std::string, bool> &b) {
        return a.second != b.second ? a.second : folded(a.first.c_str()) < folded(b.first.c_str());
    });

    filesPath = path;
    fileNames.clear();
    std::vector<std::string> items;
    if (path != "/") {
        items.push_back(".. (up)");
        fileNames.push_back("..");
    }
    for (const auto &[name, isDir] : entries) {
        if (name.empty() || name == "." || name == ".." || joined(path, name) == mapcard::c_trash)
            continue;
        items.push_back(isDir ? name + "/" : name);
        fileNames.push_back(isDir ? name + "/" : name);
    }
    std::string note = tail(path, 20);
    StorageInfo info;
    if (storage->info(info) && info.statsValid && info.size)
        note += " · " + sizeText(info.free) + " free";
    if (more)
        note += " · first " + std::to_string(c_maxEntries);
    if (items.empty()) {
        items.push_back("(empty)");
        fileNames.push_back("");
    }
    note += ". Hold OK: rename, delete";
    openPicker(Setting::Files, "SD card", std::move(items), {}, -1, note.c_str());
    popup.focus = std::min(focus, popup.items.size() - 1);
}

void KeyboardView_320x240::openFileMenu(size_t index)
{
    if (index >= fileNames.size() || fileNames[index].empty() || fileNames[index] == ".." || fileNames[index] == c_mountAgain)
        return;
    const bool folder = fileNames[index].back() == '/';
    const std::string name = folder ? fileNames[index].substr(0, fileNames[index].size() - 1) : fileNames[index];
    const std::string full = joined(filesPath, name);
    std::string note = folder ? "Folder · " + tail(full, 28) : tail(full, 36);
    if (!folder && ensureStorage()) {
        if (auto file = storage->open(full.c_str(), OpenMode::Read))
            note = sizeText(file->size()) + " · " + tail(full, 24);
    }
    openPicker(Setting::FileMenu, tail(name, 28).c_str(), {"Open", "Rename", "Delete"}, {c_fileOpen, c_fileRename, c_fileDelete}, -1,
               note.c_str(), (uint32_t)index);
}

/**
 * The beginning of a text file on an info sheet, its lines broken to the width.
 */
bool KeyboardView_320x240::viewFile(size_t index)
{
    if (index >= fileNames.size() || !ensureStorage())
        return false;
    const std::string name = fileNames[index];
    auto file = storage->open(joined(filesPath, name).c_str(), OpenMode::Read);
    if (!file)
        return false;
    std::string text(std::min<uint64_t>(file->size(), c_viewBytes), 0);
    const bool more = file->size() > text.size();
    if (!text.empty() && file->read(&text[0], (uint32_t)text.size()) != (int32_t)text.size())
        return false;
    file.reset();
    size_t odd = 0;
    for (const char c : text) {
        if (c == 0)
            return false;
        odd += (uint8_t)c < 32 && c != '\n' && c != '\r' && c != '\t';
    }
    if (odd > text.size() / 50)
        return false;

    std::vector<std::string> lines;
    std::string line;
    int32_t width = 0;
    for (size_t i = 0; i < text.size() && lines.size() < c_viewLines;) {
        const uint8_t c = (uint8_t)text[i];
        // a character of several bytes stays whole
        size_t length = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
        length = std::min(length, text.size() - i);
        if (c == '\n') {
            lines.push_back(std::move(line));
            line.clear();
            width = 0;
        } else if (c >= 32 || c == '\t') {
            const int32_t step = c < 0x80 ? (int32_t)lv_font_get_glyph_width(font12, c == '\t' ? ' ' : c, 0) : 12;
            if (width + step > c_viewWidth) {
                // at the last blank, when there is one not too far back
                const size_t blank = line.rfind(' ');
                std::string rest;
                if (c != ' ' && blank != std::string::npos && blank > line.size() / 2) {
                    rest = line.substr(blank + 1);
                    line.resize(blank);
                }
                lines.push_back(std::move(line));
                line = std::move(rest);
                width = 0;
                for (const char r : line)
                    width += (uint8_t)r < 0x80 ? (int32_t)lv_font_get_glyph_width(font12, (uint8_t)r, 0) : 4;
            }
            if (c == '\t')
                line += ' ';
            else
                line.append(text, i, length);
            width += step;
        }
        i += length;
    }
    if (!line.empty() && lines.size() < c_viewLines)
        lines.push_back(std::move(line));
    if (more || lines.size() >= c_viewLines)
        lines.push_back("... (only the first part is shown)");
    if (lines.empty())
        lines.push_back("(empty)");
    openInfo(tail(name, 34).c_str(), std::move(lines));
    popup.what = Setting::Files;
    popup.target = (uint32_t)index;
    return true;
}

bool KeyboardView_320x240::fileInUse(const std::string &path)
{
    // the card does not tell upper case from lower. inside: the file is this one, or lies in this folder
    const auto inside = [&path](const char *file) {
        return strncasecmp(file, path.c_str(), path.size()) == 0 && (file[path.size()] == '/' || !file[path.size()]);
    };
    // deleted or moved under a write it would damage the card's file system
    if (server && server->busy() && inside(server->file().c_str())) {
        toast("A file is being received in this location");
        return true;
    }
    const bool maps = strncasecmp(path.c_str(), "/maps", 5) == 0 && (path.size() == 5 || path[5] == '/');
    if (maps && mapregions::progress().running) {
        toast("A map download is using this location");
        return true;
    }
    if (inside("/geo/roads.bin") && (routeActive || routeSearching)) {
        toast("In use by navigation. End navigation first");
        return true;
    }
    if (rnsBuild() && strncasecmp(path.c_str(), "/reticulum", 10) == 0) {
        toast("In use by Reticulum");
        return true;
    }
    // data that is read through an open file
    if (inside("/geo/towns.bin")) {
        towns.close();
        ownTownKnown = false;
        townCache.clear();
    }
    if (inside("/geo/roads.bin"))
        roads.close();
    return false;
}

void KeyboardView_320x240::deleteFile(size_t index)
{
    if (index >= fileNames.size() || fileNames[index].empty() || !ensureStorage())
        return;
    const bool folder = fileNames[index].back() == '/';
    const std::string full = joined(filesPath, folder ? fileNames[index].substr(0, fileNames[index].size() - 1) : fileNames[index]);
    if (!fileInUse(full)) {
        const bool maps = strncasecmp(full.c_str(), "/maps", 5) == 0;
        const std::string style = mapStyleShown();
        if (maps)
            releaseMap();
        // a folder may hold thousands of files: it goes at once, they go in the background (regionsTask)
        const bool gone = folder ? mapcard::discard(*storage, full, true) : storage->remove(full.c_str());
        if (maps)
            rechooseMap(style);
        toast(gone ? "Deleted" : "Could not delete");
    }
    openFiles(filesPath, index);
}

void KeyboardView_320x240::renameFile(size_t index, const std::string &name)
{
    if (index >= fileNames.size() || fileNames[index].empty() || !ensureStorage())
        return;
    const bool folder = fileNames[index].back() == '/';
    const std::string old = folder ? fileNames[index].substr(0, fileNames[index].size() - 1) : fileNames[index];
    // what FAT takes, without blanks around it and dots behind it
    std::string to = name;
    while (!to.empty() && (to.back() == ' ' || to.back() == '.'))
        to.pop_back();
    to.erase(0, std::min(to.find_first_not_of(' '), to.size()));
    const std::string from = joined(filesPath, old), target = joined(filesPath, to);
    if (to.empty() || to == old) {
        // nothing to do
    } else if (to.find_first_of("/\\:*?\"<>|") != std::string::npos) {
        toast("Name cannot contain / \\ : * ? \" < > |");
    } else if (strcasecmp(to.c_str(), old.c_str()) != 0 && storage->exists(target.c_str())) {
        toast("This name is already in use"); // rename() would replace it
    } else if (!fileInUse(from)) {
        const bool maps = strncasecmp(from.c_str(), "/maps", 5) == 0;
        const std::string style = mapStyleShown();
        if (maps)
            releaseMap();
        // only the case changes: by way of another name, since for the card the old and the new one are the same
        const std::string between = from + "~";
        const bool done = strcasecmp(to.c_str(), old.c_str()) != 0 ? storage->rename(from.c_str(), target.c_str())
                          : !storage->exists(between.c_str()) && storage->rename(from.c_str(), between.c_str()) &&
                                storage->rename(between.c_str(), target.c_str());
        if (maps)
            rechooseMap(style);
        toast(done ? "Renamed" : "Could not rename");
    }
    openFiles(filesPath);
    for (size_t i = 0; i < fileNames.size() && menu == Menu::Pick; i++) {
        if (fileNames[i] == to || fileNames[i] == to + "/")
            popup.focus = i;
    }
}

// -------- hooks --------

bool KeyboardView_320x240::filesPick(Setting what, uint32_t value, uint32_t target)
{
    switch (what) {
    case Setting::WifiNetwork:
        if (value == c_typeName) {
            openEditor(Setting::WifiSsid, "Network name", prefs.ssid, 32, "Name of the network");
        } else if (value < foundNetworks.size()) {
            const std::string &name = foundNetworks[value];
            const auto known =
                std::find_if(wifiKnown.begin(), wifiKnown.end(), [&name](const KnownNetwork &k) { return k.ssid == name; });
            if (name != prefs.ssid && known != wifiKnown.end()) {
                useNetwork((size_t)(known - wifiKnown.begin())); // its password is known: no question
                return true;
            }
            if (name != prefs.ssid) {
                prefs.ssid = name;
                prefs.password.clear();
                passwordLost = false;
            }
            openWifiPassword(!prefs.password.empty());
        }
        return true;
    case Setting::WifiSaved:
        if (value < wifiKnown.size())
            openPicker(Setting::WifiSavedMenu, wifiKnown[value].ssid.c_str(), {"Connect", "Forget"}, {0, 1}, -1, "", value);
        return true;
    case Setting::WifiSavedMenu:
        if (target >= wifiKnown.size())
            return true;
        if (value == 0) {
            useNetwork(target);
        } else {
            const bool inUse = wifiKnown[target].ssid == prefs.ssid;
            toast((wifiKnown[target].ssid + " forgotten").c_str());
            wifiKnown.erase(wifiKnown.begin() + target);
            if (inUse) {
                // on with the next one, or without a network
                prefs.ssid = wifiKnown.empty() ? "" : wifiKnown.front().ssid;
                prefs.password = wifiKnown.empty() ? "" : wifiKnown.front().password;
                passwordLost = !wifiKnown.empty() && wifiKnown.front().lost;
                if (wifiKnown.empty())
                    prefs.wifi = false;
            }
            savePrefs();
            applyWifi();
        }
        return true;
    case Setting::Upload:
        if (target == c_consentTarget) {
            // the picker is closed already; a yes is the only way past the question
            if (server && !consentAsked.empty())
                server->answer(consentAsked, value == c_consentYes);
            consentAsked.clear();
            showUpload();
            return true;
        }
        if (value == 1)
            showUpload();
        else if (value == 2 && uploading)
            toggleUpload();
        return true;
    case Setting::Files: {
        if (value >= fileNames.size() || fileNames[value].empty())
            return true;
        const std::string name = fileNames[value];
        if (name == c_mountAgain) {
            const bool lost = cardLost;
            cardLost = false; // asked for: one more try
            if (ensureStorage()) {
                openFiles("/");
            } else {
                // not straight into a second try through openFiles()
                cardLost = lost;
                toast("No SD card found");
                fileNames = {c_mountAgain};
                openPicker(Setting::Files, "SD card", {"Mount the SD card again"}, {}, -1, "No SD card");
            }
            return true;
        }
        if (name == "..") {
            const size_t slash = filesPath.rfind('/');
            const std::string left = slash == std::string::npos ? "" : filesPath.substr(slash + 1) + "/";
            openFiles(slash == 0 || slash == std::string::npos ? "/" : filesPath.substr(0, slash));
            const auto at = std::find(fileNames.begin(), fileNames.end(), left);
            if (at != fileNames.end() && menu == Menu::Pick)
                popup.focus = (size_t)(at - fileNames.begin()); // on the folder it came out of
        } else if (name.back() == '/') {
            openFiles(joined(filesPath, name.substr(0, name.size() - 1)));
        } else {
            if (!viewFile(value))
                openFileMenu(value); // nothing to show of it here: what else can be done with it
        }
        return true;
    }
    case Setting::FileMenu:
        if (target >= fileNames.size() || fileNames[target].empty() || !ensureStorage()) {
            openFiles(filesPath);
        } else if (value == c_fileOpen) {
            const std::string name = fileNames[target];
            if (name.back() == '/') {
                openFiles(joined(filesPath, name.substr(0, name.size() - 1)));
            } else if (!viewFile(target)) {
                toast("Not a text file");
                openFiles(filesPath, target);
            }
        } else if (value == c_fileRename) {
            const std::string name = fileNames[target];
            openEditor(Setting::FileRename, "New name", name.back() == '/' ? name.substr(0, name.size() - 1) : name, 80, "Name", "", target);
        } else {
            const std::string name = fileNames[target];
            const bool folder = name.back() == '/';
            openPicker(Setting::FileDelete, ("Delete " + tail(folder ? name.substr(0, name.size() - 1) : name, 26) + "?").c_str(),
                       {"Cancel", folder ? "Delete folder" : "Delete"}, {0, 1}, -1, folder ? "Includes all contents" : "", target);
        }
        return true;
    case Setting::FileDelete:
        if (value == 1)
            deleteFile(target);
        else
            openFiles(filesPath, target);
        return true;
    default:
        return false;
    }
}

bool KeyboardView_320x240::filesEdit(Setting what, const std::string &text, uint32_t target)
{
    switch (what) {
    case Setting::FileRename:
        renameFile(target, text);
        return true;
    case Setting::WifiSsid: {
        const size_t first = text.find_first_not_of(' ');
        if (first == std::string::npos)
            return true;
        const std::string name = text.substr(first, text.find_last_not_of(' ') - first + 1);
        const auto known =
            std::find_if(wifiKnown.begin(), wifiKnown.end(), [&name](const KnownNetwork &k) { return k.ssid == name; });
        if (name != prefs.ssid && known != wifiKnown.end() && !known->lost) {
            useNetwork((size_t)(known - wifiKnown.begin()));
            return true;
        }
        if (name != prefs.ssid) {
            prefs.ssid = name;
            prefs.password.clear();
            passwordLost = false;
        }
        openWifiPassword(!prefs.password.empty());
        return true;
    }
    case Setting::WifiPassword:
        if (prefs.ssid.empty()) {
            toast("Choose a network first");
            return true;
        }
        // the stored password is never put into the editor, so an empty line there leaves it as it is
        if (!(target == c_keepIfEmpty && text.empty()))
            prefs.password = text;
        passwordLost = false;
        prefs.wifi = true;
        rememberNetwork();
        savePrefs();
        applyWifi();
        toast(("Connecting to " + prefs.ssid).c_str());
        return true;
    default:
        return false;
    }
}

bool KeyboardView_320x240::filesSetting(const SettingRow &row)
{
    const bool byRadio = network.wifi_enabled;
    switch (row.id) {
    case Setting::WifiEnabled:
        if (byRadio) {
            toast("Wi-Fi is managed by the radio");
        } else if (!prefs.wifi && prefs.ssid.empty()) {
            openNetworks();
        } else {
            prefs.wifi = !prefs.wifi;
            savePrefs();
            applyWifi();
        }
        return true;
    case Setting::WifiNetwork:
        openNetworks();
        return true;
    case Setting::WifiSaved:
        openSavedNetworks();
        return true;
    case Setting::WifiPassword:
        if (byRadio)
            toast("Wi-Fi is managed by the radio");
        else if (prefs.ssid.empty())
            openNetworks();
        else
            openWifiPassword(!prefs.password.empty());
        return true;
    case Setting::WifiStatus: {
        std::vector<std::string> lines;
        if (wifiUp) {
            lines.push_back("Connected to " + (byRadio ? std::string(network.wifi_ssid) : prefs.ssid));
            lines.push_back("Address " + wifiAddress());
#if defined(ARDUINO_ARCH_ESP32)
            lines.push_back("Signal " + std::to_string((int)WiFi.RSSI()) + " dBm");
            if (!byRadio)
                lines.push_back(std::string("Name ") + c_hostName + ".local");
#endif
        } else if (byRadio) {
            lines.push_back("Wi-Fi is managed by the radio and is not connected");
        } else if (!prefs.wifi) {
            lines.push_back("Wi-Fi is off");
        } else {
            lines.push_back("Connecting to " + prefs.ssid);
#if defined(ARDUINO_ARCH_ESP32)
            const wl_status_t status = WiFi.status();
            if (status == WL_NO_SSID_AVAIL)
                lines.push_back("The network is out of range");
            else if (status == WL_CONNECT_FAILED)
                lines.push_back("Connection refused. Check the password");
#endif
        }
        lines.push_back("");
        lines.push_back(prefs.tileDownload ? "Missing map tiles are downloaded while" : "Map tiles are not downloaded");
        if (prefs.tileDownload)
            lines.push_back("the map is open and saved to the SD card");
        openInfo("Wi-Fi", std::move(lines));
        return true;
    }
    case Setting::TileDownload:
        prefs.tileDownload = !prefs.tileDownload;
        savePrefs();
        applyTileDownload();
        return true;
    case Setting::Upload:
        if (!uploading)
            toggleUpload();
        else
            openPicker(Setting::Upload, "Receiving files", {"Show address and code", "Stop receiving"}, {1, 2});
        return true;
    case Setting::Files:
        openFiles("/");
        return true;
    case Setting::MapRegions:
        openMapRegions();
        return true;
    default:
        return false;
    }
}

void KeyboardView_320x240::filesRows(std::vector<SettingRow> &rows) const
{
    const bool byRadio = network.wifi_enabled;
    rows.push_back({Setting::WifiEnabled, "Wi-Fi", byRadio ? "Managed by the radio" : prefs.wifi ? "On" : "Off"});
    rows.push_back({Setting::WifiNetwork, "Network", byRadio ? network.wifi_ssid : prefs.ssid.empty() ? "Not selected" : prefs.ssid});
    if (!byRadio)
        rows.push_back(
            {Setting::WifiPassword, "Password", passwordLost ? "Enter again" : prefs.password.empty() ? "None" : "Set", 0, passwordLost});
    if (!byRadio)
        rows.push_back({Setting::WifiSaved, "Saved networks", std::to_string(wifiKnown.size())});
    rows.push_back({Setting::WifiStatus, "Status",
                    wifiUp ? wifiAddress() : byRadio || (prefs.wifi && !prefs.ssid.empty()) ? "Connecting" : "Off"});
    rows.push_back({Setting::TileDownload, "Download missing map tiles", prefs.tileDownload ? "On" : "Off"});
    rows.push_back(
        {Setting::Upload, "Receive files", uploading && server ? std::string("Code ") + server->code() : "Off"});
    rows.push_back({Setting::Files, "Browse the SD card", ""});
}

#endif
