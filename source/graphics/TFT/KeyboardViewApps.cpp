#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#include "graphics/common/LoRaPresets.h"
#include "graphics/view/TFT/KeyboardViewKit.h"
#include "graphics/view/TFT/KeyboardView_320x240.h"
#include "util/GeoMath.h"
#include "util/ILog.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>

using namespace kbview;

/**
 * What stands on top of the Home tab: the tiles of Home and their catalog, the Home manager that
 * arranges them, and the list of apps.
 */

namespace
{

struct TileName {
    const char *key;  // in the preferences file
    const char *name; // on screen
    const char *icon;
    uint8_t color; // of the icon while the user has given the tile none: an index into the palette
};

// in the order of KeyboardView_320x240::Tile
const TileName c_tiles[] = {{"time", "Time", KB_ICON_CLOCK, 5},           {"unread", "Inbox", KB_ICON_MESSAGE_SQUARE, 6},
                            {"radio", "Radio", KB_ICON_RADIO_TOWER, 2},   {"gps", "GPS", KB_ICON_SATELLITE, 4},
                            {"battery", "Battery", KB_ICON_BATTERY_MEDIUM, 4}, {"nodes", "Nodes", KB_ICON_USERS, 6},
                            {"nearby", "Nearby", KB_ICON_RADAR, 5},       {"airtime", "Airtime", KB_ICON_ACTIVITY, 3},
                            {"town", "Town", KB_ICON_BUILDING_2, 7},      {"trip", "Trip", KB_ICON_FOOTPRINTS, 4},
                            {"mecp", "MECP", KB_ICON_SIREN, 1},           {"compass", "Compass", KB_ICON_COMPASS, 2},
                            {"wardrive", "Wardrive", KB_ICON_CAR, 8},     {"stopwatch", "Stopwatch", KB_ICON_TIMER, 3},
                            {"timer", "Timer", KB_ICON_HOURGLASS, 2},     {"navigate", "Navigate", KB_ICON_NAVIGATION, 6},
                            {"ch0", "Channel 1", KB_ICON_HASH, 6},        {"ch1", "Channel 2", KB_ICON_HASH, 5},
                            {"ch2", "Channel 3", KB_ICON_HASH, 4},        {"ch3", "Channel 4", KB_ICON_HASH, 3},
                            {"ch4", "Channel 5", KB_ICON_HASH, 2},        {"ch5", "Channel 6", KB_ICON_HASH, 8},
                            {"ch6", "Channel 7", KB_ICON_HASH, 7},        {"ch7", "Channel 8", KB_ICON_HASH, 1},
                            {"team", "Team", KB_ICON_USERS_ROUND, 5},
                            {"maps", "Maps", KB_ICON_MAP, 4},
                            {"empty", "Empty", KB_ICON_PLUS, 0}};

constexpr int32_t c_tileWidth = 76;
constexpr int32_t c_tileHeight = 58;
constexpr int32_t c_tileGap = 3;
constexpr int32_t c_tileRowGap = 5;
constexpr int32_t c_tileRadius = 10;
constexpr uint32_t c_badge = 0xE5484D; // the small number on a tile
constexpr uint32_t c_alarm = 0xA3211B, c_alarmEdge = 0xFF7A6E; // a tile that is lit, and its rim

const char *tileName(uint8_t tile)
{
    return tile < sizeof(c_tiles) / sizeof(c_tiles[0]) ? c_tiles[tile].name : "";
}

} // namespace

// -------- Home tiles --------

std::string KeyboardView_320x240::tileTitle(Tile tile) const
{
    if (isChannelTile(tile) && channelInfo[channelOfTile(tile)].enabled)
        return chatName(channelOfTile(tile));
    return tileName((uint8_t)tile);
}

/**
 * A channel has a tile while it is switched on; Reticulum has no channels at all.
 */
bool KeyboardView_320x240::tileOffered(Tile tile) const
{
    return !isChannelTile(tile) || (!rnsBuild() && channelInfo[channelOfTile(tile)].enabled);
}

/**
 * What a tile says right now. A tile whose data is missing says so in plain words.
 */
KeyboardView_320x240::TileView KeyboardView_320x240::tileView(Tile tile)
{
    TileView view;
    char buf[64];
    const uint32_t time = now();
    const NodeRecord *own = nodeStore.find(ownNode);

    switch (tile) {
    case Tile::Time:
        view.value = "--:--";
        view.sub = "No time yet";
        if (validTime(time)) {
            time_t t = time;
            struct tm tm;
            localtime_r(&t, &tm);
            clockString(tm, buf, sizeof(buf), twelveHour());
            view.value = buf;
            dateString(tm, buf, sizeof(buf), true);
            view.sub = buf;
        }
        break;
    case Tile::Unread: {
        // the number of unread messages is the badge; the tile itself says where the newest one is
        const uint32_t unread = totalUnread();
        view.badge = unread;
        view.value = "All read";
        view.sub = "No new messages";
        view.accent = unread > 0;
        if (!unread)
            break;
        const Chat *newest = nullptr;
        uint32_t newestKey = 0;
        for (const auto &[key, chat] : conversations) {
            if (chat.unread && !chat.messages.empty() && (!newest || chat.lastTime > newest->lastTime)) {
                newest = &chat;
                newestKey = key;
            }
        }
        view.value = std::to_string(unread) + " new";
        if (newest) {
            view.value = chatName(newestKey);
            auto msg = std::find_if(newest->messages.rbegin(), newest->messages.rend(), [](const Message &m) { return !m.own; });
            if (msg != newest->messages.rend())
                view.sub = (newestKey < c_max_channels ? shortName(msg->from) + ": " : "") + oneLine(msg->text.c_str());
        }
        break;
    }
    case Tile::Radio:
        view.value = "--";
        if (rnsBuild()) {
            rnsTile(view);
            break;
        }
        if (mcBuild()) {
            mcTile(view);
            break;
        }
        if (noMeshtasticRegion()) {
            // without a region the radio neither sends nor listens
            view.value = "No region";
            view.sub = "OK: choose a region";
        } else if (hasLora) {
            if (!lora.use_preset)
                view.value = "Custom";
            else if (lora.modem_preset <= _meshtastic_Config_LoRaConfig_ModemPreset_MAX)
                view.value = LoRaPresets::modemPresetToString(lora.modem_preset);
            // the long names do not fit a tile
            for (const auto &[full, brief] : {std::pair<const char *, const char *>{"Medium", "Med"}, {"Moderate", "Mod"}}) {
                const size_t at = view.value.find(full);
                if (at != std::string::npos)
                    view.value.replace(at, strlen(full), brief);
            }
            if (hasSnr)
                snprintf(buf, sizeof(buf), "Slot %u · %.0f dB", (unsigned)activeSlot(), lastSnr);
            else
                snprintf(buf, sizeof(buf), "Slot %u", (unsigned)activeSlot());
            view.sub = buf;
        }
        break;
    case Tile::Gps:
        view.value = "No fix";
        view.sub = "Waiting for GPS";
        if (own && own->position.hasCoordinates()) {
            view.value = "Fix";
            if (own->position.satellites) {
                snprintf(buf, sizeof(buf), "%u satellites", (unsigned)own->position.satellites);
                view.sub = buf;
            } else {
                view.sub = "Position known";
            }
        }
        break;
    case Tile::Battery: {
        // the charge, also while it charges; "Power" only when no battery is known
        view.value = "--";
        uint8_t percent = 0;
        bool charging = false;
        const bool known = ownBattery(percent, charging);
        if (known) {
            snprintf(buf, sizeof(buf), "%u%%", (unsigned)percent);
            view.value = buf;
        } else if (own && own->hasDeviceMetrics) {
            view.value = "Power";
        }
        if (own && own->hasDeviceMetrics) {
            snprintf(buf, sizeof(buf), known && charging ? "Charging · %.2f V" : "%.2f V", own->deviceMetrics.voltage);
            view.sub = buf;
        } else if (known && charging) {
            view.sub = "Charging";
        }
        break;
    }
    case Tile::Nodes: {
        size_t total = 0, online = 0;
        for (const auto &[id, node] : nodeStore.records()) {
            if (id == ownNode)
                continue;
            total++;
            if (node.lastHeard && time - node.lastHeard <= c_onlineSecs)
                online++;
        }
        view.value = std::to_string(online);
        snprintf(buf, sizeof(buf), "of %u known", (unsigned)total);
        view.sub = buf;
        break;
    }
    case Tile::Mecp: {
        const std::string state = appState(App::Mecp);
        view.value = state.empty() ? "0" : state.substr(0, state.find(' '));
        view.sub = "Emergency";
        view.accent = !state.empty();
        // an emergency message of someone else keeps the tile lit until the list was opened or it was answered
        std::string newest;
        const size_t waiting = mecpWaiting(&newest);
        if (waiting) {
            view.alarm = true;
            view.badge = (uint32_t)waiting;
            view.value = waiting == 1 ? "1 new" : std::to_string(waiting) + " new";
            view.sub = newest;
        }
        break;
    }
    case Tile::Compass: {
        float heading = 0;
        view.value = "--";
        view.sub = "OK: open";
        if (compassHeading(heading)) {
            snprintf(buf, sizeof(buf), "%.0f°", heading);
            view.value = buf;
            view.sub = geo::cardinal(heading);
        }
        break;
    }
    case Tile::Wardrive:
        view.value = prefs.wardrive ? std::to_string(wardriveRows) : "Off";
        view.sub = prefs.wardrive ? "rows logged" : "OK: open";
        view.accent = prefs.wardrive;
        break;
    case Tile::Stopwatch:
        return clockTile(false);
    case Tile::Timer:
        return clockTile(true);
    case Tile::Navigate:
        return routeTile();
    case Tile::Nearby:
        return nearbyTile();
    case Tile::Airtime:
        return airtimeTile();
    case Tile::Town:
        return townTile();
    case Tile::Trip:
        return tripTile();
    case Tile::Team:
        return teamTile();
    case Tile::Maps:
        mapRegionsTile(view.value, view.sub, view.accent);
        break;
    default:
        if (isChannelTile(tile)) {
            // a channel: who wrote last and what, and how much of it is unread
            const uint8_t channel = channelOfTile(tile);
            view.value = "Quiet";
            view.sub = channelInfo[channel].enabled ? "No messages yet" : "Channel is off";
            const auto chat = conversations.find(channel);
            if (chat != conversations.end() && !chat->second.messages.empty()) {
                const Message &last = chat->second.messages.back();
                view.badge = chat->second.unread;
                view.accent = chat->second.unread > 0;
                view.value = last.own ? "You" : shortName(last.from);
                view.sub = oneLine(last.text.c_str());
            }
        }
        break;
    }
    return view;
}

/**
 * OK on a tile.
 */
void KeyboardView_320x240::openTile(Tile tile)
{
    switch (tile) {
    case Tile::Time:
        openSettings(Page::Device, Setting::TimeZone);
        break;
    case Tile::Unread:
        switchTab(Tab::Chats); // the list of chats, not one of them: which to read is the user's choice
        break;
    case Tile::Radio:
        openSettings(Page::Radio, Setting::Region);
        break;
    case Tile::Gps:
        switchTab(Tab::Map);
        break;
    case Tile::Battery:
        if (nodeStore.find(ownNode))
            openNodeDetail(ownNode);
        else
            toast("Nothing known about this device yet");
        break;
    case Tile::Nodes:
        switchTab(Tab::Nodes);
        break;
    case Tile::Mecp:
        openApp(App::Mecp);
        break;
    case Tile::Compass:
        openApp(App::Compass);
        break;
    case Tile::Wardrive:
        openApp(App::Wardrive);
        break;
    case Tile::Stopwatch:
        openApp(App::Stopwatch);
        break;
    case Tile::Timer:
        openApp(App::Timer);
        break;
    case Tile::Navigate:
        openApp(App::Navigate);
        break;
    case Tile::Empty:
        openApp(App::Arrange); // on the place that is free
        break;
    case Tile::Team:
        openApp(App::Team);
        break;
    case Tile::Maps:
        openMapRegions();
        break;
    case Tile::Channel0: case Tile::Channel1: case Tile::Channel2: case Tile::Channel3:
    case Tile::Channel4: case Tile::Channel5: case Tile::Channel6: case Tile::Channel7:
        if (channelInfo[channelOfTile(tile)].enabled)
            openChat(channelOfTile(tile));
        else
            toast("This channel is switched off");
        break;
    case Tile::Nearby:
        openApp(App::Nearby);
        break;
    case Tile::Airtime:
        openApp(App::Radio);
        break;
    case Tile::Town:
        openApp(App::Town);
        break;
    case Tile::Trip:
        openApp(App::Trip);
        break;
    default:
        break;
    }
}

/**
 * The grid of four by three, on Home and in the Home manager. A tile that is being carried stands out of the row.
 */
void KeyboardView_320x240::renderTiles(int32_t focus, bool carried)
{
    for (size_t i = 0; i < c_homeSlots; i++) {
        const TileView view = tileView(homeTiles[i]);
        const bool focused = (int32_t)i == focus, lifted = focused && carried;
        const bool empty = homeTiles[i] == Tile::Empty;
        lv_obj_t *tile = glass(content, 4 + (int32_t)(i % c_homeColumns) * (c_tileWidth + c_tileGap) - (lifted ? 2 : 0),
                               5 + (int32_t)(i / c_homeColumns) * (c_tileHeight + c_tileRowGap) - (lifted ? 3 : 0), c_tileWidth,
                               c_tileHeight, c_surface, c_tileRadius);
        if (empty)
            lv_obj_set_style_bg_opa(tile, focused ? c_glass : 40, LV_PART_MAIN);
        if (focused)
            focusFrame(tile, true, c_tileRadius);
        // the color the user gave the tile shades it; without one only the icon has a color, its own
        const uint8_t given = empty ? 0 : tileColors[(size_t)homeTiles[i]];
        const uint8_t own = c_tiles[(uint8_t)homeTiles[i]].color;
        const uint32_t ink = given > 0 && given < c_paletteSize ? c_palette[given] : own ? c_palette[own] : c_muted;
        if (given > 0 && given < c_paletteSize) {
            lv_obj_set_style_bg_color(tile, lv_color_hex(mixColor(focused ? c_focusTint : c_surface, c_palette[given], 28)),
                                      LV_PART_MAIN);
            if (!focused)
                outline(tile, c_palette[given], 1, c_tileRadius);
        }
        if (view.alarm) {
            // lit: red and solid, whatever color the tile was given
            lv_obj_set_style_bg_color(tile, lv_color_hex(c_alarm), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, LV_PART_MAIN);
            if (!focused)
                outline(tile, c_alarmEdge, 2, c_tileRadius);
        }
        if (lifted) {
            lv_obj_set_style_shadow_width(tile, 8, LV_PART_MAIN);
            lv_obj_set_style_shadow_color(tile, lv_color_hex(c_focus), LV_PART_MAIN);
            lv_obj_set_style_shadow_opa(tile, LV_OPA_50, LV_PART_MAIN);
        }
        if (empty) {
            if (focused)
                label(tile, 0, (c_tileHeight - 16) / 2 - 2, c_tileWidth - 4, icons16, c_focusHint, KB_ICON_PLUS,
                      LV_TEXT_ALIGN_CENTER);
            continue;
        }
        const int32_t room = c_tileWidth - 10;
        // what waits to be read, as a small number in the corner; the name gives way to it
        int32_t badgeWidth = 0;
        if (view.badge) {
            char count[8];
            snprintf(count, sizeof(count), view.badge > 99 ? "99+" : "%u", (unsigned)view.badge);
            lv_obj_t *badge = box(tile, 0, 3, LV_SIZE_CONTENT, 15, c_badge);
            lv_obj_set_style_radius(badge, 7, LV_PART_MAIN);
            lv_obj_set_style_pad_hor(badge, 4, LV_PART_MAIN);
            lv_obj_set_style_min_width(badge, 15, LV_PART_MAIN);
            lv_obj_t *number = label(badge, 0, 0, 0, font12, 0xFFFFFF, count);
            lv_obj_set_align(number, LV_ALIGN_CENTER);
            lv_obj_update_layout(badge);
            badgeWidth = lv_obj_get_width(badge);
            lv_obj_set_x(badge, c_tileWidth - badgeWidth - (focused ? 4 : 3));
        }
        // on a lit tile everything is written in white
        const uint32_t quiet = view.alarm ? 0xFFD9D4 : focused ? c_focusMuted : c_muted;
        label(tile, 4, 4, 0, icons16, view.alarm ? 0xFFFFFF : ink, c_tiles[(uint8_t)homeTiles[i]].icon);
        // a name that is too long ends at the tile's edge; dots would cost it two more letters
        const std::string name = tileTitle(homeTiles[i]);
        lv_obj_t *title = label(tile, 22, 4, c_tileWidth - (badgeWidth ? 26 + badgeWidth : 25), font12,
                                quiet, name.c_str());
        lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_CLIP);
        // long values such as preset names step down a size instead of being cut
        const size_t length = view.value.size();
        const lv_font_t *valueFont = length > 7 ? font12 : length > 5 ? font14 : font16;
        lv_obj_t *value = label(tile, 5, length > 7 ? 24 : length > 5 ? 22 : 20, room, valueFont, view.alarm ? 0xFFFFFF : view.accent ? c_blue : c_text,
                                view.value.c_str());
        lv_obj_set_height(value, lv_font_get_line_height(valueFont));
        lv_label_set_long_mode(value, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_t *sub = label(tile, 5, 40, room, font12, quiet, view.sub.c_str());
        lv_obj_set_height(sub, lv_font_get_line_height(font12));
        lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_DOTS);
        // on the tile that has the focus, what does not fit scrolls through
        if (focused) {
            marquee(title);
            marquee(value);
            marquee(sub);
        }
    }
}

/**
 * The tiles of Home from their line in the preferences. A name that is not known, or that came before in the
 * line, leaves its slot to the default layout; no tile stands on Home twice.
 */
void KeyboardView_320x240::setHomeTiles(const std::string &line)
{
    std::array<bool, (size_t)Tile::Count> used{};
    std::array<bool, c_homeSlots> set{};
    size_t at = 0;
    for (size_t slot = 0; slot < c_homeSlots && at <= line.size(); slot++) {
        size_t end = line.find(',', at);
        if (end == std::string::npos)
            end = line.size();
        const std::string name = line.substr(at, end - at);
        at = end + 1;
        for (uint8_t tile = 0; tile < (uint8_t)Tile::Count; tile++) {
            if (name == c_tiles[tile].key && (!used[tile] || (Tile)tile == Tile::Empty) && !set[slot]) {
                homeTiles[slot] = (Tile)tile;
                used[tile] = set[slot] = true;
            }
        }
    }
    for (size_t slot = 0; slot < c_homeSlots; slot++) {
        if (set[slot])
            continue;
        uint8_t tile = (uint8_t)c_defaultHome[slot];
        // the default of the slot may stand elsewhere by now: then the place stays free
        if (used[tile])
            tile = (uint8_t)Tile::Empty;
        homeTiles[slot] = (Tile)tile;
        used[tile] = true;
    }
}

std::string KeyboardView_320x240::homeLine(void) const
{
    std::string line;
    for (size_t slot = 0; slot < c_homeSlots; slot++) {
        if (slot)
            line += ',';
        line += c_tiles[(uint8_t)homeTiles[slot]].key;
    }
    return line;
}

// -------- screens on top of Home --------

/**
 * OK held on Home. The Apps tile can be taken off Home, this menu cannot.
 */
void KeyboardView_320x240::openHomeMenu(void)
{
    const Tile tile = homeTiles[std::min<size_t>(homeFocus, c_homeSlots - 1)];
    std::vector<std::string> items = {"Arrange tiles", "Apps"};
    std::vector<uint32_t> values = {1, 0};
    if (tile != Tile::Empty) {
        items.insert(items.begin(), "Color of " + tileTitle(tile));
        values.insert(values.begin(), 2);
    }
    openPicker(Setting::HomeMenu, "Home", std::move(items), std::move(values), -1, "", (uint32_t)tile);
}

void KeyboardView_320x240::openApp(App which, bool fromList)
{
    closeMenu();
    if (which == App::Mecp && rnsBuild()) {
        // MECP sends on a channel, and Reticulum has none: the message would go nowhere
        toast("Not on Reticulum: MECP needs a channel", 3000);
        return;
    }
    if (which == App::List) {
        switchTab(Tab::Apps); // the list is a tab of its own
        dirty = urgent = true;
        return;
    }
    inConversation = false;
    barFocus = false;
    if (tab != Tab::Home && tab != Tab::Apps) {
        trail.push_back(tab);
        if (trail.size() > c_maxTrail)
            trail.erase(trail.begin());
        tab = Tab::Home;
    }
    app = which;
    appFromList = tab == Tab::Apps;
    carrying = false;
    if (which == App::Arrange)
        arrangeFocus = std::min<size_t>(homeFocus, c_homeSlots - 1);
    if (which == App::Nearby)
        nearbyFilter.clear();
    if (which == App::Mecp) {
        mecpListFocus = mecpListTop = 0;
        mecpAcknowledge(); // seeing the list is what puts the tile's light out
    }
    if (which == App::Team)
        teamFocus = teamTop = 0;
    if (which == App::Town) {
        townSearch.clear();
        townHits.clear();
        townFocus = townTop = 0;
        if (towns.state() != TownIndex::State::Ok)
            townsTried = 0; // look for the file again: the card may have been put in since
    }
    if (which == App::Radio) {
        radioFocus = radioTop = 0;
        statsAsked = lv_tick_get() - 60000; // ask on the next round of the task
    }
    dirty = urgent = true;
}

/**
 * Back: first out of what is going on in the screen, then to where it was opened from.
 */
void KeyboardView_320x240::closeApp(void)
{
    if (app == App::Arrange && carrying) {
        carrying = false; // the tile stays where it was carried to
        return;
    }
    if (nearbyBack() || mecpBack() || townBack() || routeBack() || pluginBack())
        return;
    if (app == App::Timer)
        timerRinging = false; // leaving the notice is as good as a key on it
    app = App::None; // the tiles of Home, or the list of the Apps tab
    appFromList = false;
}

const char *KeyboardView_320x240::appTitle(void) const
{
    switch (app) {
    case App::Arrange:
        return "Arrange tiles";
    case App::Nearby:
        return "Nearby";
    case App::Pointer:
        return "Pointer";
    case App::Radio:
        return "RF monitor";
    case App::Mecp:
        return "Emergency messages";
    case App::MecpNew:
        return mecpDrill ? "DRILL message" : "Emergency message";
    case App::Town:
        return "Town locator";
    case App::Trip:
        return "Trip";
    case App::Wardrive:
        return "Wardrive";
    case App::Compass:
        return "Compass";
    case App::Stopwatch:
        return "Stopwatch";
    case App::Timer:
        return "Timer";
    case App::Navigate:
        return "Navigate";
    case App::Plugin:
        return pluginTitle();
    case App::Team:
        return "Team";
    default:
        return "Apps";
    }
}

namespace
{

struct AppRow {
    uint8_t app; // KeyboardView_320x240::App, which is not open to this file's helpers
    const char *name;
    const char *about; // shown while the app has nothing to say
};

constexpr uint8_t c_appArrange = 2, c_appNearby = 3, c_appRadio = 5, c_appMecp = 6, c_appTown = 8, c_appTrip = 9,
                  c_appWardrive = 10, c_appCompass = 11, c_appStopwatch = 12,
                  c_appTimer = 13, c_appNavigate = 14, c_appTeam = 16;

// the Apps list, in its order
const AppRow c_apps[] = {{c_appMecp, "MECP", "Emergency messages in plain words"},
                         {c_appTeam, "Team", "TAK mode: your team on the mesh"},
                         {c_appNearby, "Nearby", "Who is close, how far, which way"},
                         {c_appNavigate, "Navigate", "By road or trail to a node, turn by turn"},
                         {c_appTown, "Town locator", "Which town this is, and the towns around"},
                         {c_appCompass, "Compass", "Which way the device points"},
                         {c_appTrip, "Trip", "Distance and time of this outing"},
                         {c_appWardrive, "Wardrive", "Log where the mesh is heard, to the card"},
                         {c_appStopwatch, "Stopwatch", "Elapsed time with splits"},
                         {c_appTimer, "Timer", "Counts down and says when it is over"},
                         {c_appRadio, "RF monitor", "Channel use, counters, who is heard"},
                         {c_appArrange, "Home manager", "Choose and order the tiles"}};

constexpr size_t c_appRows = 7; // rows of the Apps list on screen

// the tile an app has for Home; Tile::Count for none
uint8_t tileOfApp(uint8_t app)
{
    // in the order of KeyboardView_320x240::Tile: ..., Nearby 6, Airtime 7, Town 8, Trip 9, MECP 10, Compass 11,
    // Wardrive 12, Stopwatch 13, Timer 14
    switch (app) {
    case c_appNearby:
        return 6;
    case c_appRadio:
        return 7;
    case c_appTown:
        return 8;
    case c_appTrip:
        return 9;
    case c_appMecp:
        return 10;
    case c_appCompass:
        return 11;
    case c_appWardrive:
        return 12;
    case c_appStopwatch:
        return 13;
    case c_appTimer:
        return 14;
    case c_appTeam:
        return 24; // behind the eight tiles of the channels
    case c_appNavigate:
        return 15;
    default:
        return 0xFF;
    }
}

} // namespace

/**
 * The keys of the Apps tab: a list like the others, left and right walk the tabs.
 */
void KeyboardView_320x240::appsKey(uint32_t key)
{
    // the apps of the firmware, then the plugins
    const size_t apps = sizeof(c_apps) / sizeof(c_apps[0]), count = apps + plugins.size();
    appsFocus = std::min(appsFocus, count - 1);
    const auto nameOf = [this, apps](size_t at) { return at < apps ? c_apps[at].name : plugins[at - apps].name.c_str(); };
    if (key == LV_KEY_ENTER) {
        if (appsFocus < apps)
            openApp((App)c_apps[appsFocus].app, true);
        else
            openPlugin(appsFocus - apps);
    } else if (printable(key) && isalpha((int)key)) {
        // a letter jumps to the next app that starts with it
        for (size_t i = 1; i <= count; i++) {
            const size_t at = (appsFocus + i) % count;
            if (tolower((unsigned char)nameOf(at)[0]) == tolower((int)key)) {
                appsFocus = at;
                break;
            }
        }
    } else if (key == LV_KEY_UP) {
        if (appsFocus > 0)
            appsFocus--;
    } else if (key == LV_KEY_DOWN) {
        if (appsFocus + 1 < count)
            appsFocus++;
    } else if (key == LV_KEY_LEFT) {
        walkTabs(-1);
    } else if (key == LV_KEY_RIGHT) {
        walkTabs(1);
    }
}

/**
 * OK held on an app of the list: onto Home with it, or off it.
 */
void KeyboardView_320x240::openAppMenu(void)
{
    const size_t count = sizeof(c_apps) / sizeof(c_apps[0]);
    if (appsFocus >= count) {
        // a plugin: it has no tile yet
        if (appsFocus - count < plugins.size()) {
            const PluginInfo &plugin = plugins[appsFocus - count];
            openInfo(plugin.name.c_str(), {plugin.about.empty() ? "A plugin" : plugin.about,
                                           plugin.onCard ? "From /plugins/" + plugin.id + ".lua on the card" : "Comes with the firmware"});
        }
        return;
    }
    const uint8_t tile = tileOfApp(c_apps[appsFocus].app);
    std::vector<std::string> items = {"Open"};
    std::vector<uint32_t> values = {0};
    if (tile < (uint8_t)Tile::Count) {
        const bool onHome = std::find(homeTiles.begin(), homeTiles.end(), (Tile)tile) != homeTiles.end();
        items.push_back(onHome ? "Remove from Home" : "Add to Home");
        values.push_back(onHome ? 2 : 1);
    }
    openPicker(Setting::AppMenu, c_apps[appsFocus].name, std::move(items), std::move(values), -1, "", tile);
}

/**
 * Puts a tile on Home: on the first free place, and when there is none the user says which tile makes room.
 */
void KeyboardView_320x240::addTile(Tile tile)
{
    if (std::find(homeTiles.begin(), homeTiles.end(), tile) != homeTiles.end()) {
        toast("Already on Home");
        return;
    }
    const auto free = std::find(homeTiles.begin(), homeTiles.end(), Tile::Empty);
    if (free != homeTiles.end()) {
        *free = tile;
        savePrefs();
        toast((tileTitle(tile) + " is on Home now").c_str());
        return;
    }
    std::vector<std::string> items;
    for (size_t slot = 0; slot < c_homeSlots; slot++)
        items.push_back(tileTitle(homeTiles[slot]));
    openPicker(Setting::TileSlot, "Home is full. Replace which tile?", std::move(items), {}, -1, "", (uint32_t)tile);
}

void KeyboardView_320x240::handleAppKey(uint32_t key)
{
    switch (app) {
    case App::Arrange: {
        const size_t rows = c_homeSlots / c_homeColumns;
        if (arrangeFocus >= c_homeSlots) {
            // the row below the tiles
            if (key == LV_KEY_UP)
                arrangeFocus = c_homeSlots - c_homeColumns;
            break;
        }
        size_t to = arrangeFocus;
        if (key == LV_KEY_LEFT && arrangeFocus % c_homeColumns > 0)
            to--;
        else if (key == LV_KEY_RIGHT && arrangeFocus % c_homeColumns + 1 < c_homeColumns)
            to++;
        else if (key == LV_KEY_UP && arrangeFocus >= c_homeColumns)
            to -= c_homeColumns;
        else if (key == LV_KEY_DOWN && arrangeFocus / c_homeColumns + 1 < rows)
            to += c_homeColumns;
        else if (key == LV_KEY_DOWN && !carrying)
            to = c_arrangeReset;
        if (to == arrangeFocus)
            break;
        if (carrying) {
            std::swap(homeTiles[arrangeFocus], homeTiles[to]);
            savePrefs();
        }
        arrangeFocus = to;
        break;
    }
    case App::Nearby:
    case App::Pointer:
        nearbyKey(key);
        break;
    case App::Radio:
        radioKey(key);
        break;
    case App::Mecp:
    case App::MecpNew:
        mecpKey(key);
        break;
    case App::Town:
        townKey(key);
        break;
    case App::Trip:
    case App::Wardrive:
        tripKey(key);
        break;
    case App::Compass:
        compassKey(key);
        break;
    case App::Stopwatch:
    case App::Timer:
        clockKey(key);
        break;
    case App::Navigate:
        routeKey(key);
        break;
    case App::Plugin:
        pluginKey(key);
        break;
    case App::Team:
        teamKey(key);
        break;
    default:
        break;
    }
}

void KeyboardView_320x240::activateApp(void)
{
    switch (app) {
    case App::Plugin:
        pluginKey(LV_KEY_ENTER);
        break;
    case App::Team:
        teamActivate();
        break;
    case App::Arrange:
        if (carrying) {
            carrying = false;
        } else if (arrangeFocus >= c_homeSlots) {
            homeTiles = c_defaultHome;
            savePrefs();
            toast("Default layout");
        } else {
            // every tile there is, and one for each channel that is switched on
            std::vector<std::string> items;
            std::vector<uint32_t> values;
            int32_t current = -1;
            for (uint8_t tile = 0; tile < (uint8_t)Tile::Count; tile++) {
                if (!tileOffered((Tile)tile))
                    continue;
                if ((Tile)tile == homeTiles[arrangeFocus])
                    current = (int32_t)items.size();
                items.push_back(isChannelTile((Tile)tile) ? "# " + tileTitle((Tile)tile) : tileTitle((Tile)tile));
                values.push_back(tile);
            }
            openPicker(Setting::TilePick, "Tile for this place", std::move(items), std::move(values), current,
                       "A tile that is on Home swaps places", (uint32_t)arrangeFocus);
        }
        break;
    case App::Nearby:
    case App::Pointer:
        nearbyActivate();
        break;
    case App::Radio:
        radioActivate();
        break;
    case App::Mecp:
    case App::MecpNew:
        mecpActivate();
        break;
    case App::Town:
        townActivate();
        break;
    case App::Trip:
        tripToggle();
        break;
    case App::Wardrive:
        wardriveToggle();
        break;
    case App::Compass:
        compassHold();
        break;
    case App::Stopwatch:
    case App::Timer:
        clockActivate();
        break;
    case App::Navigate:
        routeActivate();
        break;
    default:
        break;
    }
}

void KeyboardView_320x240::holdApp(void)
{
    // the Home manager: pick the tile up, or put it down
    if (app == App::Arrange && arrangeFocus < c_homeSlots)
        carrying = !carrying;
    else if (app == App::Nearby || app == App::Pointer)
        nearbyHold();
    else if (app == App::Radio)
        radioActivate();
    else if (app == App::Mecp || app == App::MecpNew)
        mecpHold();
    else if (app == App::Plugin)
        pluginKey(0, true);
    else if (app == App::Town)
        townActivate();
    else if (app == App::Trip)
        tripHold();
    else if (app == App::Wardrive)
        wardriveHold();
    else if (app == App::Compass)
        compassHold();
    else if (app == App::Stopwatch || app == App::Timer)
        clockHold();
    else if (app == App::Navigate)
        routeHold();
}

/**
 * What an app has to say in its row of the Apps list; empty while it has nothing.
 */
std::string KeyboardView_320x240::appState(App which) const
{
    if (which == App::Mecp && rnsBuild())
        return "Off: it needs a channel, Reticulum has none"; // the Home tile shows the first word
    switch (which) {
    case App::Team: {
        if (!prefs.takMode)
            return "";
        const size_t alerts = takAlerts();
        if (alerts)
            return std::to_string(alerts) + (alerts == 1 ? " alert" : " alerts");
        return takMembers.empty() ? "TAK mode on, no one heard" : std::to_string(takMembers.size()) + " on the team";
    }
    case App::Nearby: {
        const TileView tile = nearbyTile();
        const NodeRecord *own = nodeStore.find(ownNode);
        if (!own || !own->position.hasCoordinates())
            return "No GPS fix";
        return tile.value == "--" ? "" : tile.value + " to " + tile.sub;
    }
    case App::Radio: {
        if (!hasAirtime)
            return "";
        char buf[32];
        snprintf(buf, sizeof(buf), "Channel %.1f%%", channelUse);
        return buf;
    }
    case App::Trip: {
        const TileView tile = tripTile();
        return tile.value == "--" ? "" : tile.value + " · " + tile.sub;
    }
    case App::Wardrive:
        return prefs.wardrive ? std::to_string(wardriveRows) + " rows logged" : "";
    case App::Stopwatch:
        return stopwatchRunning ? "Running" : stopwatchNow() ? "Stopped" : "";
    case App::Timer:
        return timerRinging ? "Time is up" : timerRunning ? "Running" : "";
    case App::Navigate: {
        const TileView tile = routeTile();
        return routeActive || routeSearching ? tile.value + " · " + tile.sub : "";
    }
    case App::Town:
        return ownTownKnown && ownTown.town.valid() ? ownTown.town.name + ", " + ownTown.town.area : "";
    case App::Mecp: {
        // counted at most every few seconds: the list of apps is drawn often, and counting reads every chat
        static uint32_t counted = 0;
        static size_t count = 0;
        if (!counted || lv_tick_elaps(counted) >= 3000) {
            counted = lv_tick_get() | 1;
            count = mecpMessages().size();
        }
        return count ? std::to_string(count) + (count == 1 ? " message" : " messages") : "";
    }
    default:
        return "";
    }
}

bool KeyboardView_320x240::appsPick(Setting what, uint32_t value, uint32_t target)
{
    switch (what) {
    case Setting::HomeMenu:
        if (value == 2 && target < (uint32_t)Tile::Count) {
            std::vector<std::string> colors(std::begin(c_paletteNames), std::end(c_paletteNames));
            openPicker(Setting::TileColor, ("Color of " + tileTitle((Tile)target)).c_str(), std::move(colors), {},
                       tileColors[target], "A border in the color, the tile in a shade of it", target);
        } else {
            openApp(value == 0 ? App::List : App::Arrange);
        }
        return true;
    case Setting::TileColor:
        if (target < (uint32_t)Tile::Count && value < c_paletteSize) {
            tileColors[target] = (uint8_t)value;
            savePrefs();
        }
        return true;
    case Setting::AppMenu:
        if (value == 0) {
            appsKey(LV_KEY_ENTER);
        } else if (target < (uint32_t)Tile::Count && value == 1) {
            addTile((Tile)target);
        } else if (target < (uint32_t)Tile::Count) {
            std::replace(homeTiles.begin(), homeTiles.end(), (Tile)target, Tile::Empty);
            savePrefs();
            toast("Taken off Home");
        }
        return true;
    case Setting::TileSlot:
        if (value < c_homeSlots && target < (uint32_t)Tile::Count &&
            std::find(homeTiles.begin(), homeTiles.end(), (Tile)target) == homeTiles.end()) {
            homeTiles[value] = (Tile)target;
            savePrefs();
            toast((tileTitle((Tile)target) + " is on Home now").c_str());
        }
        return true;
    case Setting::TilePick: {
        if (target >= c_homeSlots || value >= (uint32_t)Tile::Count)
            return true;
        const Tile tile = (Tile)value;
        const auto other = tile == Tile::Empty ? homeTiles.end() : std::find(homeTiles.begin(), homeTiles.end(), tile);
        if (other != homeTiles.end())
            *other = homeTiles[target];
        homeTiles[target] = tile;
        savePrefs();
        return true;
    }
    default:
        return false;
    }
}

void KeyboardView_320x240::renderApp(void)
{
    static_assert((uint8_t)Tile::Count == sizeof(c_tiles) / sizeof(c_tiles[0]), "a name for every tile");
    static_assert((uint8_t)Tile::Nearby == 6 && (uint8_t)Tile::Airtime == 7 && (uint8_t)Tile::Town == 8 &&
                      (uint8_t)Tile::Trip == 9 && (uint8_t)Tile::Mecp == 10 && (uint8_t)Tile::Compass == 11 &&
                      (uint8_t)Tile::Wardrive == 12 && (uint8_t)Tile::Stopwatch == 13 && (uint8_t)Tile::Timer == 14 &&
                      (uint8_t)Tile::Navigate == 15 && (uint8_t)App::Navigate == c_appNavigate,
                  "tileOfApp() names the tiles by number");
    static_assert((uint8_t)App::Arrange == c_appArrange && (uint8_t)App::Nearby == c_appNearby &&
                      (uint8_t)App::Radio == c_appRadio && (uint8_t)App::Mecp == c_appMecp && (uint8_t)App::Town == c_appTown &&
                      (uint8_t)App::Trip == c_appTrip && (uint8_t)App::Wardrive == c_appWardrive && (uint8_t)App::Compass == c_appCompass &&
                      (uint8_t)App::Stopwatch == c_appStopwatch && (uint8_t)App::Timer == c_appTimer,
                  "the Apps list names the screens by number");
    if (app == App::Plugin) {
        renderPlugin();
        return;
    }
    if (app == App::Team) {
        renderTeam();
        return;
    }
    static_assert((uint8_t)App::Team == c_appTeam && (uint8_t)Tile::Team == 24, "the Team app and its tile, by number");
    switch (app) {
    case App::Arrange:
        renderArrange();
        break;
    case App::Nearby:
        renderNearby();
        break;
    case App::Pointer:
        renderPointer();
        break;
    case App::Radio:
        renderRadio();
        break;
    case App::Mecp:
        renderMecpList();
        break;
    case App::MecpNew:
        renderMecpComposer();
        break;
    case App::Town:
        renderTown();
        break;
    case App::Trip:
        renderTrip();
        break;
    case App::Wardrive:
        renderWardrive();
        break;
    case App::Compass:
        renderCompass();
        break;
    case App::Stopwatch:
        renderStopwatch();
        break;
    case App::Timer:
        renderTimer();
        break;
    case App::Navigate:
        renderRoute();
        break;
    default:
        renderAppList();
        break;
    }
}

void KeyboardView_320x240::renderAppList(void)
{
    const size_t apps = sizeof(c_apps) / sizeof(c_apps[0]), count = apps + plugins.size();
    appsFocus = std::min(appsFocus, count - 1);
    appsTop = scrollTop(appsTop, appsFocus, count, c_appRows);
    for (size_t i = appsTop; i < count && i < appsTop + c_appRows; i++) {
        const int32_t y = 2 + (int32_t)(i - appsTop) * c_settingHeight;
        if (i >= apps) {
            const PluginInfo &plugin = plugins[i - apps];
            settingRow(content, y, i == appsFocus, plugin.name.c_str(), plugin.about.empty() ? "Plugin" : plugin.about.c_str(), false);
            continue;
        }
        const std::string state = appState((App)c_apps[i].app);
        settingRow(content, y, i == appsFocus, c_apps[i].name, state.empty() ? c_apps[i].about : state.c_str(), false);
    }
    listScrollbar(content, 2, appsTop, count, c_appRows, c_settingHeight);
}

/**
 * The Home manager shows Home as it will be, and below it what the keys do right now.
 */
void KeyboardView_320x240::renderArrange(void)
{
    const bool onReset = arrangeFocus >= c_homeSlots;
    renderTiles(onReset ? -1 : (int32_t)arrangeFocus, carrying);
    settingRow(content, 3 * (c_tileHeight + c_tileRowGap) + 3, onReset, "Default layout",
               onReset ? "OK: back to the default" : carrying ? "Arrows move, OK drops" : "OK: change  Hold OK: move",
               false);
}

#endif
