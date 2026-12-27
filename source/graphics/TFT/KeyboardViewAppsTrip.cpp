#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#include "graphics/view/TFT/KeyboardViewKit.h"
#include "graphics/view/TFT/KeyboardView_320x240.h"
#include "storage/IStorage.h"
#include "util/GeoMath.h"
#include "util/ILog.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

using namespace kbview;

/**
 * Trip: distance and time of this outing and a lifetime odometer, from the fixes of the own GPS as the radio
 * passes them on (about one a minute, so a winding path is measured short).
 *
 * Wardrive: a line in a file on the card for every packet heard without a relay, with where this device was
 * and all that is known of the node. As it comes it only listens. With pings switched on it also asks, every
 * so often and without hops, who can hear it: the radio sends the own position to everyone around and asks
 * for theirs (see jinxmesh_ping() of the firmware), and the answers are rows like any other.
 */

namespace
{

constexpr double c_minStep = 20.0;       // m: less than this is the GPS wandering, it waits for more
constexpr double c_maxSpeed = 200 / 3.6; // m/s: a faster step is a jump of the GPS and is dropped
constexpr uint32_t c_saveInterval = 5 * 60 * 1000; // ms between two saves of a trip that moves
constexpr uint32_t c_satellites = 4;
constexpr uint32_t c_maxGap = 15 * 60;   // s between two fixes; more is a pause or the clock being set, not a step
constexpr uint32_t c_maxStretch = 30 * 86400; // s a trip can run in one go before its start is taken for a wrong clock

const char *const c_logFolder = "/apps/wardrive";
constexpr uint32_t c_nodeInterval = 5000;   // ms between two rows of one node
constexpr uint32_t c_quietInterval = 60000; // ms without a row after which one says that nothing was heard
constexpr uint32_t c_spaceInterval = 60000; // ms between two looks at the free space
constexpr uint32_t c_minFreeMb = 50;
constexpr size_t c_lastKept = 5;
constexpr uint32_t c_rowInterval = 250;  // ms between two rows, whoever they are of
constexpr uint8_t c_maxFailures = 3;     // writes that may fail in a row before logging stops
constexpr uint32_t c_answerWindow = 60000; // ms after a ping in which who is heard counts as having answered
constexpr float c_busyChannel = 25.0f;   // percent of channel use above which no ping goes out
constexpr uint16_t c_pingChoices[] = {0, 60, 120, 300, 600, 900, 1800};

const char *const c_roles[] = {"client",        "client_mute",    "router",      "router_client", "repeater",
                               "tracker",       "sensor",         "tak",         "client_hidden", "lost_and_found",
                               "tak_tracker",   "router_late",    "client_base"};

// wardrive-held-begin
constexpr size_t c_heldBytes = 4096;        // rows kept in RAM between two writes to the card
constexpr uint8_t c_heldRows = 32;
constexpr uint32_t c_flushInterval = 5000;  // ms rows wait at most before they are written

/**
 * The rows of the log that are not on the card yet. A packet only adds a row here; wardriveTask() writes
 * them in one go every few seconds, or sooner when half the room is used, so no card access happens for
 * a packet. The text is allocated once, in PSRAM where there is some.
 */
struct HeldRows {
    char *text = nullptr;
    size_t used = 0;
    uint8_t rows = 0;
    std::string path;     // the file they go to
    std::string cut;      // a file whose last line was cut by a short write: the next append ends it first
    uint32_t since = 0;   // tick of the first of them
    uint32_t tried = 0;   // tick of the last write that failed
    bool failed = false;  // the last write failed; the next waits c_flushInterval

    // false: no room, or no memory; the row is dropped
    bool add(const std::string &file, const std::string &row, uint32_t tick)
    {
        if (!text)
            text = (char *)malloc(c_heldBytes);
        if (!text || row.empty() || (used && file != path) || rows >= c_heldRows || row.size() > c_heldBytes - used)
            return false;
        if (!used) {
            path = file;
            since = tick;
        }
        memcpy(text + used, row.data(), row.size());
        used += row.size();
        rows++;
        return true;
    }
    bool halfFull(void) const { return used >= c_heldBytes / 2 || rows >= c_heldRows / 2; }
    // whether they are to be written now
    bool due(uint32_t elapsedSince, uint32_t elapsedTried) const
    {
        if (!used || (failed && elapsedTried < c_flushInterval))
            return false;
        return elapsedSince >= c_flushInterval || halfFull();
    }
    void clear(void)
    {
        used = 0;
        rows = 0;
    }
};

/**
 * Writes the held rows with one open, append and close. Card: exists(path), mkdirs(), and
 * append(path, header, rows, length, done) which is true when all of it was written, done the bytes that
 * went in. The first line goes in only for a file that is not there; exists() is asked each time, so a
 * file deleted, or a card swapped or erased, gets its folders and first line again.
 */
template <class Card> bool writeHeld(HeldRows &held, Card &card, const char *header)
{
    if (!held.used)
        return true;
    const bool fresh = !card.exists(held.path.c_str());
    if (fresh)
        card.mkdirs();
    // a line left cut by a short write is ended first, so the next row does not run on in it
    const char *first = fresh ? header : held.cut == held.path ? "\n" : "";
    const size_t firstLength = strlen(first);
    size_t done = 0;
    if (!card.append(held.path.c_str(), first, held.text, held.used, done)) {
        if (done > firstLength) {
            // some rows went in (a full card): sent again they would come twice, so they are dropped
            held.cut = held.path;
            held.clear();
        } else if (done == firstLength) {
            if (firstLength)
                held.cut.clear(); // the first line went in whole, and ends with a line break
        } else if (done) {
            held.cut = held.path; // the first line went in cut
        }
        return false;
    }
    if (held.cut == held.path)
        held.cut.clear();
    held.clear();
    held.failed = false;
    return true;
}
// wardrive-held-end

HeldRows held;
std::string heldTown;          // the town of the own position, looked up in wardriveTask(), not for each packet
uint32_t heldTownTick = 0;     // when it was looked up (0: not yet)

const char *const c_logHeader =
    "time_utc,event,mode,lat,lon,alt_m,fix_age_s,node,short_name,long_name,role,hw_model,rssi_dbm,snr_db,channel,"
    "node_lat,node_lon,node_alt_m,distance_m,bearing_deg,node_battery_pct,node_voltage,node_ch_util_pct,"
    "node_air_util_tx_pct,via_mqtt,has_key,since_ping_s,ch_util_pct,air_util_tx_pct,preset,slot,town,mark\n";

std::string pingName(uint16_t seconds)
{
    if (!seconds)
        return "Listen only";
    return "Ping every " + (seconds < 60 ? std::to_string(seconds) + " s" : std::to_string(seconds / 60) + " min");
}

std::string durationClock(uint32_t seconds)
{
    char buf[24];
    if (seconds >= 3600)
        snprintf(buf, sizeof(buf), "%u:%02u:%02u", (unsigned)(seconds / 3600), (unsigned)(seconds % 3600 / 60),
                 (unsigned)(seconds % 60));
    else
        snprintf(buf, sizeof(buf), "%u:%02u", (unsigned)(seconds / 60), (unsigned)(seconds % 60));
    return buf;
}

std::string speedText(double metersPerSecond, bool imperial)
{
    char buf[24];
    if (imperial)
        snprintf(buf, sizeof(buf), "%.1f mph", metersPerSecond * 2.236936);
    else
        snprintf(buf, sizeof(buf), "%.1f km/h", metersPerSecond * 3.6);
    return buf;
}

/**
 * A distance for an odometer: always the larger unit, "0.42 km", "12.3 mi".
 */
std::string tripDistance(double meters, bool imperial)
{
    char buf[24];
    const double value = imperial ? meters / 1609.344 : meters / 1000.0;
    snprintf(buf, sizeof(buf), value < 100 ? "%.2f %s" : "%.1f %s", value, imperial ? "mi" : "km");
    return buf;
}

std::string quoted(const std::string &text)
{
    std::string out = "\"";
    for (const char c : text) {
        // a spreadsheet runs a cell that starts like a formula, and a name comes from the radio: it stays text
        if (out.size() == 1 && (c == '=' || c == '+' || c == '-' || c == '@'))
            out += '\'';
        if (c == '"')
            out += '"';
        if ((unsigned char)c >= 0x20)
            out += c;
    }
    return out + "\"";
}

} // namespace

// -------- Trip --------

/**
 * A fix of the own GPS. The odometer always counts; the trip only while it runs.
 */
void KeyboardView_320x240::tripFix(int32_t latitude, int32_t longitude, uint32_t satellites)
{
    if ((satellites && satellites < c_satellites) || !validTime(now()) || (latitude == 0 && longitude == 0))
        return;
    const uint32_t time = now();
    const uint32_t seconds = time > tripFixTime ? time - tripFixTime : 0;
    const bool first = !tripAnchored;
    tripFixTime = time;
    if (first) {
        tripAnchored = true;
        tripLatitude = latitude;
        tripLongitude = longitude;
        return;
    }
    const double meters = geo::leg(tripLatitude, tripLongitude, latitude, longitude).meters;
    if (meters < c_minStep)
        return; // stays where it measures from; standing still does not add up
    tripLatitude = latitude;
    tripLongitude = longitude;
    if (!seconds || seconds > c_maxGap || meters / seconds > c_maxSpeed)
        return; // a jump, a long gap, or the clock was set in between: measured from here on
    odometerMeters += meters;
    if (tripRunning) {
        tripMeters += meters;
        tripMoving += seconds;
        tripTop = std::max(tripTop, (float)(meters / seconds));
        tripTrack(time, latitude, longitude, meters / seconds);
    }
    tripUnsaved = true;
    if (inApp() && app == App::Trip)
        dirty = true;
}

/**
 * The way of a running trip on the card: /apps/trip/<yyyy-mm-dd>.csv (the day by the local clock), a row per
 * fix that counted, at most one in five seconds. A card that is not there costs nothing but the track.
 */
void KeyboardView_320x240::tripTrack(uint32_t time, int32_t latitude, int32_t longitude, double speed)
{
    if (demoData || (tripTracked && time < tripTracked + 5) || !ensureStorage())
        return;
    tripTracked = time;
    char buf[160];
    const time_t t = time;
    struct tm local, utc;
    localtime_r(&t, &local);
    gmtime_r(&t, &utc);
    snprintf(buf, sizeof(buf), "/apps/trip/%04d-%02d-%02d.csv", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    const std::string path = buf;
    const bool fresh = !storage->exists(path.c_str());
    if (fresh) {
        storage->mkdir("/apps");
        storage->mkdir("/apps/trip");
    }
    std::unique_ptr<IFile> file = storage->open(path.c_str(), OpenMode::Append);
    if (!file)
        return;
    std::string row = fresh ? "time_utc,lat,lon,alt_m,speed_mps,trip_m\n" : "";
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc);
    row += buf;
    const NodeRecord *own = nodeStore.find(ownNode);
    snprintf(buf, sizeof(buf), ",%.6f,%.6f,%d,%.1f,%.0f\n", latitude * 1e-7, longitude * 1e-7,
             own && own->position.hasCoordinates() ? (int)own->position.altitude : 0, speed, tripMeters);
    row += buf;
    if (file->write(row.data(), (uint32_t)row.size()) == (int32_t)row.size())
        tripFile = path;
}

/**
 * A trip that moves is saved every few minutes, so that a flat battery costs little of it.
 */
void KeyboardView_320x240::tripTask(void)
{
    if (tripUnsaved && lv_tick_elaps(tripSaved) >= c_saveInterval) {
        tripUnsaved = false;
        tripSaved = lv_tick_get();
        savePrefs();
    }
    // the clock of a running trip
    if (tripRunning && inApp() && app == App::Trip && !screenOff && lv_tick_elaps(lastRender) >= 1000)
        dirty = true;
}

uint32_t KeyboardView_320x240::tripElapsedNow(void) const
{
    const uint32_t time = now();
    // a stretch of more than a month is the clock having been set while it ran, not a trip
    const uint32_t stretch = tripRunning && validTime(time) && time > tripResumed ? time - tripResumed : 0;
    return tripElapsed + (stretch <= c_maxStretch ? stretch : 0);
}

/**
 * OK: start, pause, go on.
 */
void KeyboardView_320x240::tripToggle(void)
{
    if (!validTime(now())) {
        toast("A trip requires the time. Wait for GPS");
        return;
    }
    if (tripRunning) {
        tripElapsed = tripElapsedNow();
        tripRunning = false;
    } else {
        tripResumed = now();
        tripRunning = true;
    }
    tripUnsaved = false;
    tripSaved = lv_tick_get();
    savePrefs();
}

void KeyboardView_320x240::tripKey(uint32_t key)
{
    if (key == LV_KEY_LEFT)
        closeApp();
    else if (key == LV_KEY_RIGHT)
        activateApp();
}

void KeyboardView_320x240::tripHold(void)
{
    openPicker(Setting::TripMenu, "Trip", {"Reset the trip", "Reset the odometer ...", "Send the track by Bluetooth"}, {0, 1, 2}, -1,
               "An active trip records its track to /apps/trip on the SD card");
}

extern "C" {
// of the firmware; stays null where it has none (the simulator, other firmware)
int jinxmesh_ping(int channel) __attribute__((weak));
// tells the device that is connected by Bluetooth that a file of the card is there to fetch; 0: none listens
int jinxmesh_offer(const char *path) __attribute__((weak));
}

/**
 * A file of the card (or a folder, with a / at its end, to choose from) to whatever is connected by Bluetooth.
 */
void KeyboardView_320x240::offerFile(const char *path)
{
    if (!jinxmesh_offer)
        toast("This radio cannot send files");
    else if (jinxmesh_offer(path))
        toast("Sent to the connected device");
    else
        toast("No connected Bluetooth device accepts files", 3000);
}

bool KeyboardView_320x240::tripPick(Setting what, uint32_t value, uint32_t)
{
    if (what == Setting::WardriveMenu) {
        if (value == 0) {
            wardriveToggle();
        } else if (value == 1) {
            std::vector<std::string> items;
            std::vector<uint32_t> values;
            int32_t current = 0;
            for (uint16_t seconds : c_pingChoices) {
                if (seconds == prefs.wardrivePing)
                    current = (int32_t)items.size();
                items.push_back(pingName(seconds));
                values.push_back(seconds);
            }
            openPicker(Setting::WardriveMode, "Wardrive mode", std::move(items), std::move(values), current,
                       "Nodes answer a ping at most once every 3 minutes");
        } else if (value == 3) {
            // the log of now, or the folder for the other side to choose from; with the rows held so far
            wardriveFlush();
            offerFile(wardriveFile.empty() ? (std::string(c_logFolder) + "/").c_str() : wardriveFile.c_str());
        } else if (value == 4) {
            wardrivePingNow();
        } else if (value == 5) {
            if (!prefs.wardrive) {
                toast("Start logging before adding a mark");
            } else if (wardriveWrite(0, 0, 0, 5)) {
                char text[24];
                snprintf(text, sizeof(text), "Mark %u", (unsigned)wardriveMarks);
                toast(text);
            } else {
                toast(wardriveNote.c_str());
            }
        } else {
            std::vector<std::string> items;
            std::vector<uint32_t> values;
            int32_t current = -1;
            for (uint8_t i = 0; i < c_max_channels; i++) {
                if (!channelInfo[i].enabled)
                    continue;
                if (i == wardrivePingChannel())
                    current = (int32_t)items.size();
                const bool repeats = !mcBuild() && !rnsBuild() && publicKey(i);
                items.push_back("# " + chatName(i) + (repeats ? " (public)" : ""));
                values.push_back(i);
            }
            openPicker(Setting::WardriveChannel, "Ping on the channel", std::move(items), std::move(values), current,
                       "Nodes on the channel answer; responses on a public channel are rare");
        }
        return true;
    }
    if (what == Setting::WardriveMode) {
        prefs.wardrivePing = (uint16_t)value;
        wardrivePingTick = 0;
        savePrefs();
        toast(pingName(prefs.wardrivePing).c_str());
        dirty = true;
        return true;
    }
    if (what == Setting::WardriveChannel) {
        prefs.wardriveChannel = (uint8_t)value;
        savePrefs();
        dirty = true;
        return true;
    }
    if (what == Setting::TripMenu) {
        if (value == 0) {
            tripRunning = false;
            tripMeters = 0;
            tripElapsed = tripMoving = 0;
            tripTop = 0;
            savePrefs();
            toast("Trip reset");
        } else if (value == 2) {
            offerFile(tripFile.empty() ? "/apps/trip/" : tripFile.c_str());
        } else {
            openPicker(Setting::OdometerReset, "Reset the odometer?", {"Cancel", "Reset"}, {0, 1}, 0,
                       tripDistance(odometerMeters, imperialUnits()).c_str());
        }
        return true;
    }
    if (what == Setting::OdometerReset) {
        if (value == 1) {
            odometerMeters = 0;
            savePrefs();
            toast("Odometer reset");
        }
        return true;
    }
    return false;
}

// "running,meters,elapsed,resumed,moving,top in mm/s" as it stands in the file of the view
std::string KeyboardView_320x240::tripLine(void) const
{
    char buf[96];
    snprintf(buf, sizeof(buf), "%u,%.0f,%u,%u,%u,%u", (unsigned)tripRunning, tripMeters, (unsigned)tripElapsed,
             (unsigned)tripResumed, (unsigned)tripMoving, (unsigned)lround(tripTop * 1000.0f));
    return buf;
}

void KeyboardView_320x240::setTripLine(const std::string &line)
{
    unsigned running = 0, elapsed = 0, resumed = 0, moving = 0, top = 0;
    double meters = 0;
    if (sscanf(line.c_str(), "%u,%lf,%u,%u,%u,%u", &running, &meters, &elapsed, &resumed, &moving, &top) != 6)
        return;
    tripRunning = running != 0;
    tripMeters = meters >= 0 && meters < 1e9 ? meters : 0;
    tripElapsed = elapsed;
    tripResumed = resumed;
    tripMoving = moving;
    tripTop = top / 1000.0f;
}

void KeyboardView_320x240::renderTrip(void)
{
    const bool imperial = imperialUnits();
    const bool started = tripRunning || tripElapsed || tripMeters > 0;
    label(content, 8, 6, 150, font12, tripRunning ? c_focus : c_muted, tripRunning ? "Running" : started ? "Paused" : "Not started");
    label(content, 8, 22, c_width - 16, font20, c_text, tripDistance(tripMeters, imperial).c_str());
    label(content, 170, 26, c_width - 178, font16, c_text, durationClock(tripElapsedNow()).c_str(), LV_TEXT_ALIGN_RIGHT);

    const int32_t top = 54;
    int32_t row = 0;
    const auto line = [this, top, &row](const char *name, const std::string &value) {
        settingRow(content, top + row++ * c_settingHeight, false, name, value.c_str(), false);
    };
    line("Moving time", durationClock(tripMoving));
    line("Moving average", tripMoving ? speedText(tripMeters / tripMoving, imperial) : std::string("--"));
    line("Maximum speed", tripTop > 0 ? speedText(tripTop, imperial) : std::string("--"));
    line("Odometer", tripDistance(odometerMeters, imperial));
    const NodeRecord *own = nodeStore.find(ownNode);
    const char *note = !own || !own->position.hasCoordinates() ? "No GPS fix: distance is not recorded"
                                                              : "Updated from GPS about once a minute";
    label(content, 8, 168, c_width - 16, font12, own && own->position.hasCoordinates() ? c_muted : c_focus, note,
          LV_TEXT_ALIGN_CENTER);
    label(content, 8, 196, c_width - 16, font12, c_focusMuted,
          tripRunning ? "OK: pause   Hold OK: reset" : started ? "OK: continue   Hold OK: reset" : "OK: start   Hold OK: reset",
          LV_TEXT_ALIGN_CENTER);
}

KeyboardView_320x240::TileView KeyboardView_320x240::tripTile(void) const
{
    TileView view;
    const bool started = tripRunning || tripElapsed || tripMeters > 0;
    view.value = started ? tripDistance(tripMeters, imperialUnits()) : std::string("--");
    view.sub = tripRunning ? durationClock(tripElapsedNow() / 60 * 60) + " running" : started ? "Paused" : "OK: start a trip";
    view.accent = tripRunning;
    return view;
}

// -------- Wardrive --------

/**
 * A packet came in without a relay.
 */
void KeyboardView_320x240::wardriveHeard(uint32_t nodeNum, int32_t rssi, float snr)
{
    if (!prefs.wardrive || demoData)
        return;
    // for the line of the screen: who was heard, who within a minute of a ping, who from farthest away
    if (wardriveNodes.size() < 500)
        wardriveNodes.insert(nodeNum);
    if (wardrivePingSent && lv_tick_elaps(wardrivePingSent) < c_answerWindow && wardriveAnswered.size() < 500)
        wardriveAnswered.insert(nodeNum);
    const NodeRecord *own = nodeStore.find(ownNode), *node = nodeStore.find(nodeNum);
    if (own && node && own->position.hasCoordinates() && node->position.hasCoordinates()) {
        const double meters =
            geo::leg(own->position.latitude, own->position.longitude, node->position.latitude, node->position.longitude).meters;
        if (meters > wardriveFarMeters) {
            wardriveFarMeters = meters;
            wardriveFarNode = nodeNum;
        }
    }
    if (lv_tick_elaps(wardriveRowTick) < c_rowInterval)
        return; // a burst of packets is not a burst of card writes
    const auto last = wardriveNodeTick.find(nodeNum);
    if (last != wardriveNodeTick.end() && lv_tick_elaps(last->second) < c_nodeInterval)
        return;
    if (wardriveNodeTick.size() > 300)
        wardriveNodeTick.clear();
    wardriveNodeTick[nodeNum] = lv_tick_get();
    // only held here; a row that finds no room counts like one that could not be written
    if (!wardriveWrite(nodeNum, rssi, snr) && validTime(now()))
        wardriveFailed();
}

/**
 * A row that did not reach the card. A card that is gone or full stops the log: every further try would
 * hold the screen up for its timeouts.
 */
void KeyboardView_320x240::wardriveFailed(void)
{
    if (++wardriveFailures < c_maxFailures)
        return;
    wardriveFailures = 0;
    held.clear(); // what is held cannot be written either
    wardriveStop("Stopped: cannot write to the SD card");
}

namespace
{
struct LogCard {
    IStorage &storage;
    bool exists(const char *path) { return storage.exists(path); }
    void mkdirs(void)
    {
        storage.mkdir("/apps");
        storage.mkdir(c_logFolder);
    }
    // done: the bytes that went in, also when it fails part way (a full card keeps what it took)
    bool append(const char *path, const char *header, const char *rows, size_t length, size_t &done)
    {
        done = 0;
        std::unique_ptr<IFile> file = storage.open(path, OpenMode::Append);
        if (!file)
            return false;
        const size_t first = strlen(header);
        if (first) {
            const int32_t n = file->write(header, (uint32_t)first);
            if (n > 0)
                done = (size_t)n;
            if (n != (int32_t)first)
                return false;
        }
        const int32_t n = file->write(rows, (uint32_t)length);
        if (n > 0)
            done += (size_t)n;
        return n == (int32_t)length;
    }
};
} // namespace

/**
 * Writes the rows held so far. false: they are still held (or none could be), and it counts as a failed
 * write.
 */
bool KeyboardView_320x240::wardriveFlush(void)
{
    if (!held.used)
        return true;
    const uint8_t rows = held.rows;
    const std::string path = held.path;
    bool written = false;
    if (!ensureStorage()) {
        wardriveNote = "No SD card";
    } else {
        LogCard card{*storage};
        written = writeHeld(held, card, c_logHeader);
        if (!written)
            wardriveNote = "Cannot write to the SD card";
    }
    if (!written) {
        held.failed = true;
        held.tried = lv_tick_get();
        wardriveFailed();
        return false;
    }
    wardriveNote.clear();
    wardriveFile = path;
    wardriveRows += rows;
    wardriveFailures = 0;
    return true;
}

/**
 * Where nothing was heard is worth knowing too: a row without a node after a quiet minute.
 */
void KeyboardView_320x240::wardriveTask(void)
{
    if (!prefs.wardrive || demoData) {
        held.clear(); // nothing is held while it does not log
        return;
    }
    // the card is written here, every few seconds, not for each packet; at once before a restart
    if (held.used && (restarting || held.due(lv_tick_elaps(held.since), lv_tick_elaps(held.tried))))
        wardriveFlush();
    if (!prefs.wardrive)
        return; // the write stopped the log
    if (!heldTownTick || lv_tick_elaps(heldTownTick) >= c_flushInterval)
        wardriveTown();
    if (lv_tick_elaps(wardriveChecked) >= c_spaceInterval) {
        wardriveChecked = lv_tick_get();
        StorageInfo info;
        if (!ensureStorage() || !storage->info(info)) {
            wardriveNote = "No SD card";
        } else {
            if (info.statsValid)
                wardriveFreeMb = (uint32_t)(info.free / (1024 * 1024));
            if (info.statsValid && wardriveFreeMb < c_minFreeMb) {
                wardriveStop("Stopped: less than 50 MB free on the SD card");
                return;
            }
        }
    }
    if (prefs.wardrivePing && (!wardrivePingTick || lv_tick_elaps(wardrivePingTick) >= prefs.wardrivePing * 1000u)) {
        wardrivePingTick = lv_tick_get() ? lv_tick_get() : 1;
        // a busy channel is left alone; the next turn tries again
        const bool busy = hasAirtime && channelUse > c_busyChannel;
        const bool sent = !busy && jinxmesh_ping && jinxmesh_ping(wardrivePingChannel());
        if (sent) {
            wardrivePings++;
            wardrivePingSent = wardrivePingTick;
        }
        wardriveWrite(0, 0, 0, sent ? 2 : 3);
        return;
    }
    if (lv_tick_elaps(wardriveRowTick) >= c_quietInterval) {
        if (!wardriveWrite(0, 0, 0, 1) && validTime(now()))
            wardriveFailed();
    }
}

/**
 * The town of the own position for the rows; a lookup can read the town data on the card.
 */
void KeyboardView_320x240::wardriveTown(void)
{
    heldTownTick = lv_tick_get() ? lv_tick_get() : 1;
    const NodeRecord *own = nodeStore.find(ownNode);
    heldTown = own && own->position.hasCoordinates() ? townOf(own->position.latitude, own->position.longitude) : std::string();
}

/**
 * One ping at once, whatever the mode; a row of the log when that runs.
 */
void KeyboardView_320x240::wardrivePingNow(void)
{
    if (demoData) {
        toast("Not available with the sample mesh");
        return;
    }
    const bool busy = hasAirtime && channelUse > c_busyChannel;
    const bool sent = !busy && jinxmesh_ping && jinxmesh_ping(wardrivePingChannel());
    if (sent) {
        wardrivePings++;
        wardrivePingTick = wardrivePingSent = lv_tick_get() ? lv_tick_get() : 1; // the next of a row of pings counts from here
    }
    if (prefs.wardrive)
        wardriveWrite(0, 0, 0, sent ? 2 : 3);
    if (sent)
        toast(("Ping sent on # " + chatName(wardrivePingChannel()) +
               (!mcBuild() && !rnsBuild() && publicKey(wardrivePingChannel()) ? " (public: few responses)" : ""))
                  .c_str());
    else
        toast(!jinxmesh_ping ? "This radio cannot ping" : busy ? "Ping not sent: the channel is busy" : "Ping not sent: no position yet", 3000);
    dirty = true;
}

/**
 * Holds a row for the file of the day: /apps/wardrive/<yyyy-mm-dd>-3.csv, the day by the local clock.
 * wardriveFlush() writes it. No card access here, other than when the day changes with rows held.
 */
bool KeyboardView_320x240::wardriveWrite(uint32_t nodeNum, int32_t rssi, float snr, uint8_t event)
{
    wardriveRowTick = lv_tick_get();
    const uint32_t time = now();
    if (!validTime(time)) {
        wardriveNote = "Waiting for the time";
        return false;
    }
    char buf[200];
    const time_t t = time;
    struct tm local, utc;
    localtime_r(&t, &local);
    gmtime_r(&t, &utc);
    // "-3": the columns of these files; the kinds before had fewer
    snprintf(buf, sizeof(buf), "%s/%04d-%02d-%02d-3.csv", c_logFolder, local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    const std::string path = buf;
    // a new day: the rows of the one before go to their own file first
    if (held.used && held.path != path && !wardriveFlush())
        return false;
    std::string row;
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc);
    row += buf;
    static const char *const events[] = {"heard", "quiet", "ping", "ping_not_sent", "start", "mark"};
    row += std::string(",") + events[event < 6 ? event : 0] + (prefs.wardrivePing ? ",active" : ",passive");
    const NodeRecord *own = nodeStore.find(ownNode);
    const bool here = own && own->position.hasCoordinates();
    std::string town;
    if (here) {
        const auto fix = positionTimes.find(ownNode);
        snprintf(buf, sizeof(buf), ",%.6f,%.6f,%d,", own->position.latitude * 1e-7, own->position.longitude * 1e-7,
                 (int)own->position.altitude);
        row += buf;
        if (fix != positionTimes.end() && time >= fix->second)
            row += std::to_string(time - fix->second);
        town = heldTown;
    } else {
        row += ",,,,";
    }
    const NodeRecord *node = nodeNum ? nodeStore.find(nodeNum) : nullptr;
    if (nodeNum) {
        snprintf(buf, sizeof(buf), ",!%08x,", (unsigned)nodeNum);
        row += buf + quoted(shortName(nodeNum)) + ",";
        if (node && node->hasUser) {
            const unsigned role = (unsigned)node->user.role;
            row += quoted(node->user.long_name) + ",";
            row += role < sizeof(c_roles) / sizeof(c_roles[0]) ? std::string(c_roles[role]) : std::to_string(role);
            row += "," + std::to_string((unsigned)node->user.hw_model);
        } else {
            row += ",,";
        }
        snprintf(buf, sizeof(buf), ",%d,%.1f,%u", (int)rssi, snr, node ? (unsigned)node->channel : 0u);
        row += buf;
        // where the node says it is, and how far that is from here
        if (node && node->position.hasCoordinates()) {
            snprintf(buf, sizeof(buf), ",%.6f,%.6f,%d", node->position.latitude * 1e-7, node->position.longitude * 1e-7,
                     (int)node->position.altitude);
            row += buf;
            if (here) {
                const geo::Leg leg = geo::leg(own->position.latitude, own->position.longitude, node->position.latitude,
                                              node->position.longitude);
                snprintf(buf, sizeof(buf), ",%.0f,%.0f", leg.meters, leg.bearing);
                row += buf;
            } else {
                row += ",,";
            }
        } else {
            row += ",,,,,";
        }
        if (node && node->hasDeviceMetrics) {
            snprintf(buf, sizeof(buf), ",%u,%.2f,%.1f,%.1f", (unsigned)node->deviceMetrics.battery_level, node->deviceMetrics.voltage,
                     node->deviceMetrics.channel_utilization, node->deviceMetrics.air_util_tx);
            row += buf;
        } else {
            row += ",,,,";
        }
        row += node ? (node->viaMqtt ? ",1" : ",0") : ",";
        row += node ? (node->hasKey ? ",1" : ",0") : ",";
    } else {
        row += ",,,,,,,,,,,,,,,,,,,"; // the 19 columns of a node, empty
    }
    // an answer to a ping comes within seconds of it
    row += ",";
    if (wardrivePingSent)
        row += std::to_string(lv_tick_elaps(wardrivePingSent) / 1000);
    if (hasAirtime) {
        snprintf(buf, sizeof(buf), ",%.1f,%.1f", channelUse, txUse);
        row += buf;
    } else {
        row += ",,";
    }
    // the radio settings this was heard with: the number of the preset (-1: none, its own values) and the slot
    snprintf(buf, sizeof(buf), ",%d,%u,", lora.use_preset ? (int)lora.modem_preset : -1, (unsigned)activeSlot());
    row += buf + quoted(town) + ",";
    if (event == 5)
        row += std::to_string(wardriveMarks + 1);
    row += "\n";
    if (!held.add(path, row, lv_tick_get())) {
        wardriveNote = held.text ? "Rows skipped: the SD card is too slow" : "Not enough memory for the log";
        return false;
    }
    if (event == 5)
        wardriveMarks++;

    // the same in words, for the screen
    char when[16];
    clockString(time, when, sizeof(when), twelveHour(), false);
    if (nodeNum)
        snprintf(buf, sizeof(buf), "%s  %s  %d dBm  %.1f dB", when, shortName(nodeNum).c_str(), (int)rssi, snr);
    else if (event == 2)
        snprintf(buf, sizeof(buf), "%s  ping sent on # %s", when, chatName(wardrivePingChannel()).c_str());
    else if (event == 3)
        snprintf(buf, sizeof(buf), "%s  ping not sent: %s", when,
                 !jinxmesh_ping ? "not supported by this radio" : hasAirtime && channelUse > c_busyChannel ? "channel busy" : "no position yet");
    else if (event == 4)
        snprintf(buf, sizeof(buf), "%s  logging started", when);
    else if (event == 5)
        snprintf(buf, sizeof(buf), "%s  mark %u", when, (unsigned)wardriveMarks);
    else
        snprintf(buf, sizeof(buf), "%s  nothing heard for a minute", when);
    if (wardriveLast.size() >= c_lastKept)
        wardriveLast.erase(wardriveLast.begin());
    wardriveLast.push_back(buf);
    if (inApp() && app == App::Wardrive)
        dirty = true;
    return true;
}

void KeyboardView_320x240::wardriveStop(const char *why)
{
    prefs.wardrive = false; // first: a failed write in here stops nothing a second time
    if (held.used && !wardriveFlush() && !*why)
        why = "Stopped: the last rows could not be saved";
    held.clear();
    wardriveNote = why;
    savePrefs();
    dirty = true;
}

/**
 * OK: start or stop. Starting needs a card and the time, and writes a first row to show that it can.
 */
void KeyboardView_320x240::wardriveToggle(void)
{
    if (prefs.wardrive) {
        wardriveStop("");
        toast("Logging stopped");
        return;
    }
    if (demoData) {
        toast("Not available with the sample mesh");
        return;
    }
    if (!ensureStorage()) {
        toast("No SD card");
        return;
    }
    if (!validTime(now())) {
        toast("Logging requires the time. Wait for GPS");
        return;
    }
    StorageInfo info;
    if (storage->info(info) && info.statsValid) {
        wardriveFreeMb = (uint32_t)(info.free / (1024 * 1024));
        if (wardriveFreeMb < c_minFreeMb) {
            toast("Less than 50 MB free on the SD card");
            return;
        }
    }
    // the first row is written at once, to show that it can be
    held.clear();
    wardriveFailures = 0;
    wardriveTown();
    if (!wardriveWrite(0, 0, 0, 4) || !wardriveFlush()) {
        held.clear();
        wardriveFailures = 0;
        toast(wardriveNote.c_str());
        return;
    }
    prefs.wardrive = true;
    wardriveChecked = lv_tick_get();
    wardrivePingTick = wardrivePingSent = 0; // the first ping goes out right away
    savePrefs();
    toast(prefs.wardrivePing ? "Logging with pings" : "Logging received signals");
}

/**
 * The channel the ping goes out on: the chosen one, or else the first private one that shares the position,
 * or else the public one (the default key), or else the first. Most nodes around read the public channel, but
 * there the firmware of others (2.8 on) takes a position of a node that has not moved out of its cell for a
 * repeat and drops it without an answer, so a ping on a private channel is the one that gets answers.
 */
uint8_t KeyboardView_320x240::wardrivePingChannel(void) const
{
    if (prefs.wardriveChannel < c_max_channels && channelInfo[prefs.wardriveChannel].enabled)
        return prefs.wardriveChannel;
    for (uint8_t i = 0; i < c_max_channels && !mcBuild() && !rnsBuild(); i++) {
        if (channelInfo[i].enabled && channelInfo[i].precision > 0 && !publicKey(i))
            return i;
    }
    for (uint8_t i = 0; i < c_max_channels; i++) {
        const meshtastic_ChannelSettings &settings = channels[i].settings;
        if (channelInfo[i].enabled && settings.psk.size == 1 && settings.psk.bytes[0] == 1)
            return i;
    }
    return 0;
}

/**
 * Hold OK: start and stop, whether it pings and how often, on which channel, and the log to whatever is
 * connected by Bluetooth (which fetches it; see JinxBle.cpp of the firmware).
 */
void KeyboardView_320x240::wardriveHold(void)
{
    openPicker(Setting::WardriveMenu, "Wardrive",
               {prefs.wardrive ? "Stop logging" : "Start logging", "Mode: " + pingName(prefs.wardrivePing),
                "Ping on: # " + chatName(wardrivePingChannel()), "Ping now", "Mark this place", "Send the log by Bluetooth"},
               {0, 1, 2, 4, 5, 3}, -1, "A ping checks which nodes can hear this device");
}

void KeyboardView_320x240::renderWardrive(void)
{
    char buf[64];
    label(content, 8, 6, 200, font20, prefs.wardrive ? c_focus : c_text, prefs.wardrive ? "Logging" : "Not logging");
    snprintf(buf, sizeof(buf), "%u rows", (unsigned)wardriveRows);
    label(content, 200, 10, c_width - 208, font16, c_text, buf, LV_TEXT_ALIGN_RIGHT);
    std::string state = wardriveNote;
    if (state.empty())
        state = wardriveFile.empty() ? std::string("Writes to ") + c_logFolder + " on the SD card" : wardriveFile;
    label(content, 8, 34, c_width - 16, font12, wardriveNote.empty() ? c_muted : c_focus, state.c_str());
    if (!wardriveNodes.empty()) {
        std::string sum = std::to_string(wardriveNodes.size()) + (wardriveNodes.size() == 1 ? " node" : " nodes");
        if (wardrivePings)
            sum += " · " + std::to_string(wardriveAnswered.size()) + " after a ping";
        if (wardriveFarNode)
            sum += " · farthest " + shortName(wardriveFarNode) + " " + tripDistance(wardriveFarMeters, imperialUnits());
        label(content, 8, 50, c_width - 16, font12, c_text, sum.c_str());
    } else if (wardriveFreeMb) {
        snprintf(buf, sizeof(buf), "%u MB free on the SD card", (unsigned)wardriveFreeMb);
        label(content, 8, 50, c_width - 16, font12, c_muted, buf);
    }
    int32_t y = 72;
    if (wardriveLast.empty())
        label(content, 8, y + 30, c_width - 16, font14, c_muted, "Nothing logged yet", LV_TEXT_ALIGN_CENTER);
    for (auto it = wardriveLast.rbegin(); it != wardriveLast.rend(); ++it, y += 20)
        label(content, 8, y, c_width - 16, font14, it == wardriveLast.rbegin() ? c_text : c_muted, it->c_str());
    std::string mode = "Listen only: nothing is transmitted";
    if (prefs.wardrivePing) {
        mode = pingName(prefs.wardrivePing) + " on # " + chatName(wardrivePingChannel());
        if (wardrivePings)
            mode += " · " + std::to_string(wardrivePings) + " sent";
    }
    label(content, 8, 178, c_width - 16, font12, prefs.wardrivePing ? c_focus : c_muted, mode.c_str(), LV_TEXT_ALIGN_CENTER);
    label(content, 8, 196, c_width - 16, font12, c_focusMuted, prefs.wardrive ? "OK: stop   Hold OK: menu" : "OK: start   Hold OK: menu",
          LV_TEXT_ALIGN_CENTER);
}

#endif
