#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#include "graphics/view/TFT/KeyboardViewKit.h"
#include "graphics/view/TFT/KeyboardView_320x240.h"
#include "storage/IStorage.h"
#include "util/GeoMath.h"
#include "util/ILog.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>

extern "C" {
#include "../../../lua/lauxlib.h"
#include "../../../lua/lua.h"
#include "../../../lua/lualib.h"
// KeyboardViewLua.c
void jinx_lua_hooks_on(lua_State *L);
int jinx_lua_pcall(lua_State *L, int arguments, int results);
int jinx_lua_load(lua_State *L, const char *text, size_t size, const char *name);
int jinx_lua_close(lua_State *L);
void jinx_lua_spend(lua_State *L, int looks);
size_t jinx_lua_cstack_free(void);
}

#if defined(ARCH_ESP32) || defined(ARDUINO_ARCH_ESP32)
#include <esp_heap_caps.h>
#include <esp_timer.h>
#else
#include <chrono>
#endif

using namespace kbview;

/**
 * Plugins: apps written in Lua. A plugin is one file, /plugins/<id>.lua on the card, or one of those that
 * come with the firmware (KeyboardViewPluginsBuiltin.cpp); a file on the card stands in for a built-in one of
 * the same name. The first lines of the file say what it is:
 *
 *     -- name: Radar
 *     -- about: Nodes around you by direction and distance
 *
 * One plugin runs at a time, on the display's own task and only when the view calls it:
 *
 *     on_open()        once, after the file was run
 *     on_draw()        whenever the screen is drawn: the plugin draws all of it with jinx.ui
 *     on_key(key)      "up", "down", "left", "right", "ok", "hold" (OK held) or a typed character
 *     on_tick()        every jinx.sys.tick(ms) milliseconds
 *     on_back()        Back; true: the plugin stays open
 *     on_close()       before it is closed
 *
 * What keeps a plugin from harming the device: it has no library for files, the system or other code; every
 * call is caught, so an error closes the plugin with its message and nothing else; a call that runs longer
 * than c_budget instructions or c_timeMax milliseconds is an error; and it gets no more than c_memory bytes.
 * What it can reach is the table jinx, described in docs/PLUGINS.md of the JinxMesh repository. It can look
 * at the mesh, not send.
 *
 * For the budget to hold, a few functions of Lua are stood in for: making a coroutine counts as a thousand
 * instructions, and so does collectgarbage(); setmetatable() takes no __gc, and the message function of an
 * xpcall() is called once at most. Inside Lua (lua/README.md), the steps of a pattern count as instructions,
 * the loops of string.rep and the table library have bounds, and the C stack is measured.
 */

namespace
{

constexpr int c_api = 1;                  // jinx.api: raised when the interface gains something
constexpr size_t c_memory = 256 * 1024;   // bytes a plugin may hold
constexpr int c_hookEvery = 1000;         // instructions between two looks at the budget
constexpr int c_budget = 400;             // looks a call may take: 400,000 instructions
constexpr uint32_t c_timeMax = 1500;      // ms a call may take
constexpr size_t c_lostMax = 4 * c_memory; // bytes of plugins left unclosed (see c_lost) before no more may run
constexpr int c_lost = -1;                // JINX_LUA_LOST of KeyboardViewLua.c: Lua could not go on
constexpr size_t c_fileMax = 64 * 1024;   // bytes of a plugin's file
constexpr size_t c_drawMax = 500;         // things a plugin may draw in one pass
constexpr size_t c_storeMax = 2048;       // bytes a plugin may keep
constexpr size_t c_pluginsMax = 32;       // plugins listed
constexpr uint32_t c_tickMin = 50;        // ms, the shortest tick
constexpr int32_t c_tickMax = 86400000;   // ms, the longest
constexpr int32_t c_coordMax = 10000;     // pixels: as far off as a plugin may place or size anything
constexpr size_t c_textMax = 200;         // bytes of one text on the screen
const char *const c_folder = "/plugins";

// the plugin that runs and what it needs while it does; there is only ever one
struct Running {
    lua_State *lua = nullptr;
    size_t used = 0;       // bytes it holds
    int looks = 0;         // of the budget, in the call that runs
    uint32_t started = 0;  // ms, when that call began
    bool lost = false;     // an error nothing caught left the state as it is: it is not closed, but left
    bool drawing = false;  // inside on_draw: the only time jinx.ui may draw
    size_t drawn = 0;
    bool redraw = false, close = false;
    uint32_t tickEvery = 0, tickLast = 0;
    std::string id, title, error;
    std::deque<std::array<lv_point_precise_t, 2>> lines; // an LVGL line keeps a pointer to its points
    std::vector<std::pair<std::string, std::string>> store;
    bool storeChanged = false;
};
Running run;
size_t lostBytes = 0; // what the plugins that were left hold, until the device restarts

uint32_t millisNow()
{
#if defined(ARCH_ESP32) || defined(ARDUINO_ARCH_ESP32)
    return (uint32_t)(esp_timer_get_time() / 1000);
#else
    return (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}

// a call of the plugin begins: the budget and the time are its own
void startCall()
{
    run.looks = 0;
    run.started = millisNow();
}

void *allocate(void *, void *ptr, size_t oldSize, size_t newSize)
{
    if (!ptr)
        oldSize = 0; // for a new block the argument says what kind of object it is for
    if (newSize == 0) {
#if defined(ARCH_ESP32) || defined(ARDUINO_ARCH_ESP32)
        heap_caps_free(ptr);
#else
        free(ptr);
#endif
        run.used -= std::min(run.used, oldSize);
        return nullptr;
    }
    if (newSize > oldSize && run.used + (newSize - oldSize) > c_memory)
        return nullptr; // Lua reports "not enough memory"
#if defined(ARCH_ESP32) || defined(ARDUINO_ARCH_ESP32)
    void *out = heap_caps_realloc(ptr, newSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    void *out = realloc(ptr, newSize);
#endif
    if (out)
        run.used = run.used - std::min(run.used, oldSize) + newSize;
    return out;
}

void budgetHook(lua_State *L, lua_Debug *);

// Takes looks from the budget; past it, or past the time, the call ends with an error.
void spend(lua_State *L, int looks)
{
    run.looks = looks > c_budget - run.looks ? c_budget + 1 : run.looks + looks;
    if (run.looks <= c_budget && millisNow() - run.started <= c_timeMax)
        return;
    // pcall() catches this error like any other, and the plugin could go on. So from here on the thread
    // makes it again with every instruction: whatever catches it gets no further, and the call ends.
    // That holds for the __close functions of a coroutine this ends too, with the hook left on for them.
    run.looks = c_budget + 1;
    lua_sethook(L, budgetHook, LUA_MASKCOUNT, 1);
    jinx_lua_hooks_on(L);
    luaL_error(L, "took too long");
}

void budgetHook(lua_State *L, lua_Debug *)
{
    // a thread that was stopped in an earlier call counts as the others do again
    if (run.looks <= c_budget && lua_gethookcount(L) != c_hookEvery)
        lua_sethook(L, budgetHook, LUA_MASKCOUNT, c_hookEvery);
    spend(L, 1);
}

// A call that Lua could not get back from (c_lost): the state is marked to be left unclosed. Gives what the
// plugin's place on the screen says.
const char *lostText()
{
    run.lost = true;
    return "Lua stopped because of an unhandled error";
}

// The message of the error that is on top of the stack. Not lua_tostring() for all of them: of a number that
// makes a string, which needs memory, and out where this is asked nothing catches the error when there is none.
const char *errorText(lua_State *L)
{
    static char number[32];
    if (lua_type(L, -1) == LUA_TSTRING)
        return lua_tostring(L, -1);
    if (lua_type(L, -1) != LUA_TNUMBER)
        return nullptr;
    if (lua_isinteger(L, -1))
        snprintf(number, sizeof(number), "%ld", (long)lua_tointeger(L, -1));
    else
        snprintf(number, sizeof(number), "%.7g", (double)lua_tonumber(L, -1));
    return number;
}

// An LVGL line keeps a pointer to its points. The lines of the plugin that are still on the screen let go of
// theirs here, before the points are freed: the screen may be drawn once more before the view makes it anew.
void releaseLines(lv_obj_t *parent)
{
    if (!parent || run.lines.empty())
        return;
    const uint32_t count = lv_obj_get_child_count(parent);
    for (uint32_t i = 0; i < count; i++) {
        lv_obj_t *child = lv_obj_get_child(parent, (int32_t)i);
        if (!lv_obj_check_type(child, &lv_line_class))
            continue;
        const lv_point_precise_t *points = lv_line_get_points(child);
        for (const auto &line : run.lines) {
            if (line.data() == points) {
                lv_line_set_points(child, nullptr, 0);
                break;
            }
        }
    }
}

// what a file says about itself in its first lines: "-- <key>: <value>"
std::string headerField(const std::string &text, const char *key)
{
    const std::string mark = std::string("-- ") + key + ":";
    size_t at = 0;
    for (int line = 0; line < 12 && at < text.size(); line++) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        if (text.compare(at, mark.size(), mark) == 0) {
            std::string value = text.substr(at + mark.size(), end - at - mark.size());
            while (!value.empty() && (value.back() == '\r' || value.back() == ' '))
                value.pop_back();
            const size_t first = value.find_first_not_of(' ');
            return first == std::string::npos ? "" : value.substr(first);
        }
        at = end + 1;
    }
    return "";
}

// "radar.lua" -> "radar"; empty when the name is not one a plugin may have
std::string idOf(const char *name)
{
    const size_t length = strlen(name);
    if (length < 5 || length > 28 || strcmp(name + length - 4, ".lua") != 0)
        return "";
    std::string id(name, length - 4);
    for (const char c : id) {
        if (!(isalnum((unsigned char)c) || c == '-' || c == '_'))
            return "";
    }
    return id;
}

const struct {
    const char *name;
    const uint32_t *color;
} c_colorNames[] = {{"text", &c_text},     {"muted", &c_muted},   {"focus", &c_focus},   {"blue", &c_blue},
                    {"ground", &c_ground}, {"surface", &c_surface}, {"raised", &c_raised}, {"border", &c_border}};
// the palette of the tiles and nodes, by name
const char *const c_paletteKeys[] = {"", "red", "orange", "yellow", "green", "teal", "sky", "purple", "pink"};

// a color argument: a number 0xRRGGBB, or a name; the names of the look follow the look
uint32_t colorArg(lua_State *L, int index, uint32_t fallback)
{
    if (lua_isinteger(L, index))
        return (uint32_t)lua_tointeger(L, index) & 0xFFFFFF;
    if (lua_type(L, index) == LUA_TSTRING) {
        const char *name = lua_tostring(L, index);
        for (const auto &entry : c_colorNames) {
            if (!strcmp(name, entry.name))
                return *entry.color;
        }
        for (uint8_t i = 1; i < c_paletteSize; i++) {
            if (!strcmp(name, c_paletteKeys[i]))
                return c_palette[i];
        }
        return luaL_error(L, "no color named '%s'", name);
    }
    return fallback;
}

const lv_font_t *fontOf(lua_Integer size)
{
    return size >= 20 ? font20 : size >= 16 ? font16 : size >= 14 ? font14 : font12;
}

// A whole number of the script, kept between two bounds. Not a plain cast: the numbers of a script are floats,
// and one that is no number at all (0/0), or too large for the type, has no defined value as an integer.
int32_t intArg(lua_State *L, int index, int32_t low = -c_coordMax, int32_t high = c_coordMax)
{
    const lua_Number value = luaL_checknumber(L, index);
    if (!(value > (lua_Number)low))
        return low; // also what is not a number
    return value < (lua_Number)high ? (int32_t)value : high;
}

int32_t intOpt(lua_State *L, int index, int32_t fallback)
{
    return lua_isnoneornil(L, index) ? fallback : intArg(L, index);
}

} // namespace

// the steps of the loops inside Lua that the hook does not see: of a pattern, of a search (KeyboardViewLua.c)
extern "C" void jinx_lua_spend(lua_State *L, int looks)
{
    spend(L, looks);
}

/**
 * The functions of jinx. They are members of this friend of the view, so that they reach what the view holds.
 */
struct PluginApi {
    static KeyboardView_320x240 *view;

    // Lua leaves a function that fails with a jump, past the destructors of whatever C++ objects are alive
    // there. So in these functions nothing that owns memory is alive across a call that can fail: the
    // arguments are checked first, and strings are built only after the last such call.

    // drawing is for on_draw alone, and bounded
    static lv_obj_t *canvas(lua_State *L)
    {
        if (!run.drawing)
            luaL_error(L, "jinx.ui draws only inside on_draw()");
        if (++run.drawn > c_drawMax)
            luaL_error(L, "on_draw() draws too much");
        return view->content;
    }

    // jinx.ui.text(x, y, text [, {size=, color=, width=, align=}])
    static int uiText(lua_State *L)
    {
        lv_obj_t *parent = canvas(L);
        const int32_t x = intArg(L, 1), y = intArg(L, 2);
        size_t length = 0;
        const char *text = luaL_tolstring(L, 3, &length);
        lua_Integer size = 14;
        uint32_t color = c_text;
        int32_t width = 0;
        lv_text_align_t align = LV_TEXT_ALIGN_LEFT;
        if (lua_istable(L, 4)) {
            if (lua_getfield(L, 4, "size") != LUA_TNIL)
                size = intArg(L, -1);
            lua_getfield(L, 4, "color");
            color = colorArg(L, -1, c_text);
            if (lua_getfield(L, 4, "width") != LUA_TNIL)
                width = intArg(L, -1);
            if (lua_getfield(L, 4, "align") == LUA_TSTRING) {
                const char *name = lua_tostring(L, -1);
                align = !strcmp(name, "center") ? LV_TEXT_ALIGN_CENTER : !strcmp(name, "right") ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT;
            }
            lua_pop(L, 4);
        }
        label(parent, x, y, std::max<int32_t>(width, 0), fontOf(size), color, std::string(text, std::min(length, c_textMax)).c_str(), align);
        return 0;
    }

    // jinx.ui.rect(x, y, w, h, color [, radius]): filled
    static int uiRect(lua_State *L)
    {
        lv_obj_t *parent = canvas(L);
        lv_obj_t *obj = box(parent, intArg(L, 1), intArg(L, 2), std::max<int32_t>(intArg(L, 3), 1), std::max<int32_t>(intArg(L, 4), 1),
                            colorArg(L, 5, c_surface));
        lv_obj_set_style_radius(obj, intOpt(L, 6, 0), LV_PART_MAIN);
        return 0;
    }

    // jinx.ui.frame(x, y, w, h, color [, radius]): the outline alone
    static int uiFrame(lua_State *L)
    {
        lv_obj_t *parent = canvas(L);
        lv_obj_t *obj = plain(parent, intArg(L, 1), intArg(L, 2), std::max<int32_t>(intArg(L, 3), 1), std::max<int32_t>(intArg(L, 4), 1));
        outline(obj, colorArg(L, 5, c_border), 1, intOpt(L, 6, 0));
        return 0;
    }

    // jinx.ui.circle(x, y, radius, color [, filled]): around its center
    static int uiCircle(lua_State *L)
    {
        lv_obj_t *parent = canvas(L);
        const int32_t x = intArg(L, 1), y = intArg(L, 2), r = std::max<int32_t>(intArg(L, 3), 1);
        const uint32_t color = colorArg(L, 4, c_text);
        if (lua_toboolean(L, 5)) {
            lv_obj_set_style_radius(box(parent, x - r, y - r, 2 * r + 1, 2 * r + 1, color), LV_RADIUS_CIRCLE, LV_PART_MAIN);
        } else {
            outline(plain(parent, x - r, y - r, 2 * r + 1, 2 * r + 1), color, 1, LV_RADIUS_CIRCLE);
        }
        return 0;
    }

    // jinx.ui.line(x1, y1, x2, y2, color [, width])
    static int uiLine(lua_State *L)
    {
        lv_obj_t *parent = canvas(L);
        run.lines.push_back({{{(lv_value_precise_t)intArg(L, 1), (lv_value_precise_t)intArg(L, 2)},
                              {(lv_value_precise_t)intArg(L, 3), (lv_value_precise_t)intArg(L, 4)}}});
        lv_obj_t *line = lv_line_create(parent);
        lv_obj_remove_style_all(line);
        lv_line_set_points(line, run.lines.back().data(), 2);
        lv_obj_set_style_line_color(line, lv_color_hex(colorArg(L, 5, c_text)), LV_PART_MAIN);
        lv_obj_set_style_line_width(line, std::clamp<int32_t>(intOpt(L, 6, 1), 1, 8), LV_PART_MAIN);
        lv_obj_set_style_line_opa(line, LV_OPA_COVER, LV_PART_MAIN);
        return 0;
    }

    // jinx.ui.row(y, title [, value [, focused]]): a row as the lists of the settings have them; returns its height
    static int uiRow(lua_State *L)
    {
        lv_obj_t *parent = canvas(L);
        const int32_t y = intArg(L, 1);
        size_t titleLength = 0, valueLength = 0;
        const char *title = luaL_checklstring(L, 2, &titleLength);
        const char *value = luaL_optlstring(L, 3, "", &valueLength);
        // cut as jinx.ui.text cuts: a label copies all of its text, and measures it
        settingRow(parent, y, lua_toboolean(L, 4), std::string(title, std::min(titleLength, c_textMax)).c_str(),
                   std::string(value, std::min(valueLength, c_textMax)).c_str(), false);
        lua_pushinteger(L, c_settingHeight);
        return 1;
    }

    // jinx.ui.hint(text): the line at the bottom that says what the keys do
    static int uiHint(lua_State *L)
    {
        lv_obj_t *parent = canvas(L);
        size_t length = 0;
        const char *text = luaL_checklstring(L, 1, &length);
        label(parent, 0, lv_obj_get_height(parent) - 18, c_width, font12, c_focusHint,
              std::string(text, std::min(length, c_textMax)).c_str(), LV_TEXT_ALIGN_CENTER);
        return 0;
    }

    // jinx.ui.size(): width and height of the plugin's area, in pixels
    static int uiSize(lua_State *L)
    {
        lua_pushinteger(L, c_width);
        lua_pushinteger(L, c_height - c_statusHeight);
        return 2;
    }

    static int uiRedraw(lua_State *)
    {
        run.redraw = true;
        return 0;
    }

    static int sysMillis(lua_State *L)
    {
        lua_pushinteger(L, (lua_Integer)(lv_tick_get() & 0x7FFFFFFF));
        return 1;
    }

    // jinx.sys.time(): seconds since 1970, nil while the device does not know the time
    static int sysTime(lua_State *L)
    {
        const uint32_t time = view->now();
        if (validTime(time))
            lua_pushinteger(L, (lua_Integer)time);
        else
            lua_pushnil(L);
        return 1;
    }

    // jinx.sys.clock(): the time of day as the device shows it, "" while it is not known
    static int sysClock(lua_State *L)
    {
        char buf[16] = "";
        if (validTime(view->now()))
            clockString(view->now(), buf, sizeof(buf), view->twelveHour());
        lua_pushstring(L, buf);
        return 1;
    }

    static int sysToast(lua_State *L)
    {
        size_t length = 0;
        const char *text = luaL_checklstring(L, 1, &length);
        view->toast(std::string(text, std::min<size_t>(length, 60)).c_str());
        return 0;
    }

    static int sysClose(lua_State *)
    {
        run.close = true;
        return 0;
    }

    // jinx.sys.tick(ms): on_tick() every so often; 0 stops it
    static int sysTick(lua_State *L)
    {
        const lua_Integer every = intArg(L, 1, 0, c_tickMax);
        run.tickEvery = every <= 0 ? 0 : (uint32_t)std::max<lua_Integer>(every, c_tickMin);
        run.tickLast = lv_tick_get();
        return 0;
    }

    // jinx.sys.title(text): what the top of the screen says
    static int sysTitle(lua_State *L)
    {
        size_t length = 0;
        const char *text = luaL_checklstring(L, 1, &length);
        run.title = std::string(text, std::min<size_t>(length, 24)).c_str();
        return 0;
    }

    // jinx.sys.battery(): percent and whether it charges; nothing when not known
    static int sysBattery(lua_State *L)
    {
        uint8_t percent = 0;
        bool charging = false;
        if (!view->ownBattery(percent, charging))
            return 0;
        lua_pushinteger(L, percent);
        lua_pushboolean(L, charging);
        return 2;
    }

    // jinx.sys.units(): "metric" or "imperial", as the device is set
    static int sysUnits(lua_State *L)
    {
        lua_pushstring(L, view->imperialUnits() ? "imperial" : "metric");
        return 1;
    }

    // a node as a table; with the own position known, how far it is and which way
    static void pushNode(lua_State *L, const NodeRecord &node, const NodeRecord *own)
    {
        char id[12];
        snprintf(id, sizeof(id), "!%08x", (unsigned)node.id);
        lua_createtable(L, 0, 14);
        char brief[12];
        snprintf(brief, sizeof(brief), "%s", view->shortName(node.id).c_str());
        lua_pushstring(L, id);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, brief);
        lua_setfield(L, -2, "short");
        lua_pushstring(L, node.hasUser && node.user.long_name[0] ? node.user.long_name : id);
        lua_setfield(L, -2, "name");
        lua_pushinteger(L, (lua_Integer)node.lastHeard);
        lua_setfield(L, -2, "heard");
        const uint32_t time = view->now();
        if (node.lastHeard && validTime(time) && time >= node.lastHeard) {
            lua_pushinteger(L, (lua_Integer)(time - node.lastHeard));
            lua_setfield(L, -2, "age"); // seconds since it was heard
        }
        if (node.hopsAway >= 0) {
            lua_pushinteger(L, node.hopsAway);
            lua_setfield(L, -2, "hops");
        }
        if (node.rssi != 0 || node.snr != 0.0f) {
            lua_pushnumber(L, node.snr);
            lua_setfield(L, -2, "snr");
            lua_pushinteger(L, node.rssi);
            lua_setfield(L, -2, "rssi");
        }
        lua_pushboolean(L, view->favorites.count(node.id) > 0);
        lua_setfield(L, -2, "favorite");
        lua_pushboolean(L, node.viaMqtt);
        lua_setfield(L, -2, "mqtt");
        const auto [background, ink] = view->colorOf(node.id);
        (void)ink;
        lua_pushinteger(L, (lua_Integer)background);
        lua_setfield(L, -2, "color");
        if (node.hasDeviceMetrics && node.deviceMetrics.battery_level <= 100) {
            lua_pushinteger(L, (lua_Integer)node.deviceMetrics.battery_level);
            lua_setfield(L, -2, "battery");
        }
        if (node.position.hasCoordinates()) {
            // the numbers of a plugin are single precision: degrees are good to about a meter
            lua_pushnumber(L, (lua_Number)(node.position.latitude * 1e-7));
            lua_setfield(L, -2, "lat");
            lua_pushnumber(L, (lua_Number)(node.position.longitude * 1e-7));
            lua_setfield(L, -2, "lon");
            lua_pushinteger(L, node.position.altitude);
            lua_setfield(L, -2, "alt");
            if (own && own->position.hasCoordinates() && own->id != node.id) {
                const geo::Leg leg = geo::leg(own->position.latitude, own->position.longitude, node.position.latitude,
                                              node.position.longitude);
                lua_pushnumber(L, (lua_Number)leg.meters);
                lua_setfield(L, -2, "distance"); // meters
                lua_pushnumber(L, (lua_Number)leg.bearing);
                lua_setfield(L, -2, "bearing"); // degrees from true north
            }
        }
    }

    // jinx.mesh.nodes(): every node but the own one, the last heard first
    static int meshNodes(lua_State *L)
    {
        const NodeRecord *own = view->nodeStore.find(view->ownNode);
        static std::vector<const NodeRecord *> nodes; // static: building the tables can fail
        nodes.clear();
        for (const auto &[id, node] : view->nodeStore.records()) {
            if (id != view->ownNode)
                nodes.push_back(&node);
        }
        std::sort(nodes.begin(), nodes.end(), [](const NodeRecord *a, const NodeRecord *b) { return a->lastHeard > b->lastHeard; });
        if (nodes.size() > 250)
            nodes.resize(250);
        lua_createtable(L, (int)nodes.size(), 0);
        int at = 0;
        for (const NodeRecord *node : nodes) {
            pushNode(L, *node, own);
            lua_rawseti(L, -2, ++at);
        }
        return 1;
    }

    // jinx.mesh.me(): the own node, nil before it is known
    static int meshMe(lua_State *L)
    {
        const NodeRecord *own = view->nodeStore.find(view->ownNode);
        if (!own)
            return 0;
        pushNode(L, *own, nullptr);
        return 1;
    }

    // jinx.mesh.unread(): messages that wait to be read
    static int meshUnread(lua_State *L)
    {
        lua_pushinteger(L, (lua_Integer)view->totalUnread());
        return 1;
    }

    // jinx.format.distance(meters): as the device writes distances, in its units
    static int formatDistance(lua_State *L)
    {
        char buf[24];
        geo::distanceText(luaL_checknumber(L, 1), view->imperialUnits(), buf, sizeof(buf));
        lua_pushstring(L, buf);
        return 1;
    }

    // jinx.store.get(key [, default]): what the plugin kept; numbers come back as numbers
    static int storeGet(lua_State *L)
    {
        const char *key = luaL_checkstring(L, 1);
        for (const auto &[name, value] : run.store) {
            if (name != key)
                continue;
            if (value == "true" || value == "false") {
                lua_pushboolean(L, value == "true");
            } else {
                lua_pushstring(L, value.c_str());
                if (lua_stringtonumber(L, value.c_str()))
                    lua_remove(L, -2);
            }
            return 1;
        }
        lua_settop(L, 2);
        return 1;
    }

    // jinx.store.set(key, value): a string, a number or true/false; nil forgets the key
    static int storeSet(lua_State *L)
    {
        const char *key = luaL_checkstring(L, 1);
        const size_t keyLength = strlen(key);
        if (keyLength == 0 || keyLength > 24 || strpbrk(key, "=\n\r"))
            return luaL_error(L, "jinx.store: a key is 1 to 24 characters without '='");
        const bool forget = lua_isnoneornil(L, 2);
        size_t valueLength = 0;
        const char *value = forget ? "" : lua_isboolean(L, 2) ? (lua_toboolean(L, 2) ? "true" : "false") : luaL_tolstring(L, 2, &valueLength);
        if (lua_isboolean(L, 2))
            valueLength = strlen(value);
        size_t total = keyLength + valueLength + 2;
        for (const auto &[name, kept] : run.store) {
            if (name != key)
                total += name.size() + kept.size() + 2;
        }
        if (!forget && total > c_storeMax)
            return luaL_error(L, "jinx.store is full");
        // nothing below can fail
        run.store.erase(std::remove_if(run.store.begin(), run.store.end(), [key](const auto &entry) { return entry.first == key; }),
                        run.store.end());
        if (!forget) {
            std::string text(value, valueLength);
            std::replace(text.begin(), text.end(), '\n', ' ');
            run.store.emplace_back(key, text);
        }
        run.storeChanged = true;
        return 0;
    }

    // print(...): to the device's log
    static int print(lua_State *L)
    {
        const int count = lua_gettop(L);
        char line[161];
        size_t used = 0;
        for (int i = 1; i <= count; i++) {
            // one text at a time, and off the stack again: a call can have more arguments than the stack has
            // room for their texts as well
            size_t length = 0;
            const char *text = luaL_tolstring(L, i, &length);
            if (i > 1 && used < sizeof(line) - 1)
                line[used++] = ' ';
            length = std::min(length, sizeof(line) - 1 - used);
            memcpy(line + used, text, length);
            used += length;
            lua_pop(L, 1);
        }
        line[used] = '\0';
        ILOG_INFO("plugin %s: %s", run.id.c_str(), line);
        return 0;
    }

    static int results(lua_State *L, int, lua_KContext)
    {
        return lua_gettop(L);
    }

    // hands a call on to the function of Lua that the one called stands in for, which it keeps with it; a
    // coroutine may yield in there
    static int original(lua_State *L)
    {
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_insert(L, 1);
        lua_callk(L, lua_gettop(L) - 1, LUA_MULTRET, 0, results);
        return results(L, LUA_OK, 0);
    }

    // coroutine.create and coroutine.wrap: a thread counts its instructions by itself, from zero. A plugin that
    // kept making threads would never be looked at, so making one is a look at the budget.
    static int newThread(lua_State *L)
    {
        spend(L, 1);
        return original(L);
    }

    // collectgarbage(): a whole collection costs far more than one instruction, so it is a look as well;
    // "count" and "isrunning" only ask
    static int collectGarbage(lua_State *L)
    {
        const char *option = lua_type(L, 1) == LUA_TSTRING ? lua_tostring(L, 1) : nullptr;
        if (!option || (strcmp(option, "count") && strcmp(option, "isrunning")))
            spend(L, 1);
        return original(L);
    }

    // setmetatable: not with __gc. Lua runs that with the hook turned off, so nothing would end it.
    static int setMetatable(lua_State *L)
    {
        if (lua_istable(L, 2)) {
            lua_pushliteral(L, "__gc");
            if (lua_rawget(L, 2) != LUA_TNIL)
                return luaL_error(L, "__gc is not for plugins");
            lua_pop(L, 1);
        }
        return original(L);
    }

    // The message function of an xpcall(): the plugin's own, but not once the budget is spent, and not a second
    // time. Lua calls it inside the failing call, so for an error of its own it would be called again, and
    // again for the next: each call deeper on the stack of the display's task, which is not made for that.
    static int message(lua_State *L)
    {
        if (run.looks > c_budget || lua_toboolean(L, lua_upvalueindex(2)))
            return 1; // the message as it is
        lua_pushboolean(L, true);
        lua_replace(L, lua_upvalueindex(2));
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_insert(L, 1);
        lua_call(L, 1, 1);
        return 1;
    }

    static int xpcall(lua_State *L)
    {
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_pushvalue(L, 2);
        lua_pushboolean(L, false); // whether it was called
        lua_pushcclosure(L, message, 2);
        lua_replace(L, 2);
        return original(L);
    }

    // What the view asks of a plugin, as one call that can fail: to look the function up can run code of the
    // plugin (a metatable of its globals), and that and the text of an argument need memory. On the stack are
    // the arguments and, last, the name; a text among the arguments comes as a pointer and is made a string
    // here. Gives the function's result, and whether there was such a function.
    static int call(lua_State *L)
    {
        const char *name = (const char *)lua_touserdata(L, -1);
        lua_pop(L, 1);
        const int arguments = lua_gettop(L);
        for (int i = 1; i <= arguments; i++) {
            if (lua_islightuserdata(L, i)) {
                lua_pushstring(L, (const char *)lua_touserdata(L, i));
                lua_replace(L, i);
            }
        }
        if (lua_getglobal(L, name) != LUA_TFUNCTION) {
            lua_pushboolean(L, false);
            return 2;
        }
        lua_insert(L, 1);
        lua_call(L, arguments, 1);
        lua_pushboolean(L, true);
        return 2;
    }

    static void table(lua_State *L, const char *name, const luaL_Reg *functions)
    {
        lua_newtable(L);
        luaL_setfuncs(L, functions, 0);
        lua_setfield(L, -2, name);
    }

    // the world of a plugin: the safe part of Lua's own libraries, and jinx
    static void open(lua_State *L)
    {
        static const luaL_Reg libraries[] = {{LUA_GNAME, luaopen_base},        {LUA_TABLIBNAME, luaopen_table},
                                             {LUA_STRLIBNAME, luaopen_string}, {LUA_MATHLIBNAME, luaopen_math},
                                             {LUA_UTF8LIBNAME, luaopen_utf8},  {LUA_COLIBNAME, luaopen_coroutine}};
        for (const luaL_Reg &library : libraries) {
            luaL_requiref(L, library.name, library.func, 1);
            lua_pop(L, 1);
        }
        // the messages of the errors that Lua raises when it is short of C stack, kept, so that raising them
        // needs no memory, and no more stack for an allocation
        for (const char *text : {"error in error handling", "nested too deep"}) {
            lua_pushstring(L, text);
            lua_setfield(L, LUA_REGISTRYINDEX, text);
        }
        // what would run other code, or code that was not checked as text
        for (const char *name : {"dofile", "loadfile", "load", "require"}) {
            lua_pushnil(L);
            lua_setglobal(L, name);
        }
        lua_pushcfunction(L, print);
        lua_setglobal(L, "print");
        // what would get past the budget
        lua_getglobal(L, "setmetatable");
        lua_pushcclosure(L, setMetatable, 1);
        lua_setglobal(L, "setmetatable");
        lua_getglobal(L, "xpcall");
        lua_pushcclosure(L, xpcall, 1);
        lua_setglobal(L, "xpcall");
        lua_getglobal(L, "collectgarbage");
        lua_pushcclosure(L, collectGarbage, 1);
        lua_setglobal(L, "collectgarbage");
        // compiled code: nothing a plugin has could load it
        lua_getglobal(L, LUA_STRLIBNAME);
        lua_pushnil(L);
        lua_setfield(L, -2, "dump");
        lua_pop(L, 1);
        lua_getglobal(L, LUA_COLIBNAME);
        for (const char *name : {"create", "wrap"}) {
            lua_getfield(L, -1, name);
            lua_pushcclosure(L, newThread, 1);
            lua_setfield(L, -2, name);
        }
        lua_pop(L, 1);

        static const luaL_Reg ui[] = {{"text", uiText},     {"rect", uiRect}, {"frame", uiFrame},   {"circle", uiCircle},
                                      {"line", uiLine},     {"row", uiRow},   {"hint", uiHint},     {"size", uiSize},
                                      {"redraw", uiRedraw}, {nullptr, nullptr}};
        static const luaL_Reg sys[] = {{"millis", sysMillis}, {"time", sysTime},   {"clock", sysClock},     {"toast", sysToast},
                                       {"close", sysClose},   {"tick", sysTick},   {"title", sysTitle},     {"battery", sysBattery},
                                       {"units", sysUnits},   {nullptr, nullptr}};
        static const luaL_Reg mesh[] = {{"nodes", meshNodes}, {"me", meshMe}, {"unread", meshUnread}, {nullptr, nullptr}};
        static const luaL_Reg format[] = {{"distance", formatDistance}, {nullptr, nullptr}};
        static const luaL_Reg store[] = {{"get", storeGet}, {"set", storeSet}, {nullptr, nullptr}};
        lua_newtable(L);
        lua_pushinteger(L, c_api);
        lua_setfield(L, -2, "api");
        table(L, "ui", ui);
        table(L, "sys", sys);
        table(L, "mesh", mesh);
        table(L, "format", format);
        table(L, "store", store);
        lua_setglobal(L, "jinx");
    }
};

KeyboardView_320x240 *PluginApi::view = nullptr;

// -------- the list --------

/**
 * Looks for plugins: those of the firmware, then the files of /plugins on the card. Done when the Apps tab is
 * opened, so a card that was put in since is seen.
 */
void KeyboardView_320x240::scanPlugins(void)
{
    plugins.clear();
    for (size_t i = 0; i < builtinPluginCount(); i++) {
        const BuiltinPlugin &builtin = builtinPlugin(i);
        const std::string source = builtin.source;
        const std::string name = headerField(source, "name");
        plugins.push_back(PluginInfo{builtin.id, name.empty() ? builtin.id : name, headerField(source, "about"), false});
    }
    if (!ensureStorage())
        return;
    std::vector<std::string> ids;
    storage->list(c_folder, [&ids](const char *name, bool isDir) {
        const std::string id = isDir ? "" : idOf(name);
        if (!id.empty() && ids.size() < c_pluginsMax)
            ids.push_back(id);
    });
    std::sort(ids.begin(), ids.end());
    for (const std::string &id : ids) {
        std::string head;
        if (std::unique_ptr<IFile> file = storage->open((std::string(c_folder) + "/" + id + ".lua").c_str(), OpenMode::Read)) {
            char buf[512];
            const int32_t got = file->read(buf, sizeof(buf));
            if (got > 0)
                head.assign(buf, (size_t)got);
        }
        const std::string name = headerField(head, "name");
        PluginInfo info{id, name.empty() ? id : name, headerField(head, "about"), true};
        // a file on the card stands in for a built-in plugin of the same name
        auto same = std::find_if(plugins.begin(), plugins.end(), [&id](const PluginInfo &p) { return p.id == id; });
        if (same != plugins.end())
            *same = info;
        else
            plugins.push_back(info);
    }
}

// -------- running one --------

/**
 * Calls a function of the plugin, if it has one by that name, with the arguments that are on the stack. An
 * error ends the plugin; its message is shown in its place. True: the function was there and ran to its end;
 * its result is then on the stack when wantResult says so.
 */
bool KeyboardView_320x240::pluginCall(const char *function, int arguments, bool wantResult)
{
    lua_State *L = run.lua;
    if (!L) {
        return false;
    }
    startCall();
    PluginApi::view = this;
    // nothing out here may fail, for nothing would catch it: these three need no memory and run no code
    lua_pushcfunction(L, PluginApi::call);
    lua_insert(L, -1 - arguments);
    lua_pushlightuserdata(L, (void *)function);
    const int status = jinx_lua_pcall(L, arguments + 1, 2);
    if (status != LUA_OK) {
        pluginFailed(status == c_lost ? lostText() : errorText(L));
        return false;
    }
    const bool found = lua_toboolean(L, -1);
    lua_pop(L, found && wantResult ? 1 : 2);
    return found;
}

/**
 * The plugin made an error: it is closed, and its place says what happened until the user goes back.
 */
void KeyboardView_320x240::pluginFailed(const char *message)
{
    const std::string text = message ? message : "error";
    ILOG_WARN("plugin %s stopped: %s", run.id.c_str(), text.c_str());
    stopPlugin(false);
    run.error = text.substr(0, 300);
    dirty = urgent = true;
}

/**
 * Frees the plugin. Its on_close() runs first, unless it is closed for an error; what it kept is written.
 */
void KeyboardView_320x240::stopPlugin(bool orderly)
{
    if (!run.lua)
        return;
    if (orderly && !run.lost)
        pluginCall("on_close", 0, false);
    if (!run.lua)
        return; // on_close() made an error, which closed it
    if (run.storeChanged && ensureStorage()) {
        storage->mkdir(c_folder);
        std::string out;
        for (const auto &[key, value] : run.store)
            out += key + "=" + value + "\n";
        const std::string path = std::string(c_folder) + "/" + run.id + ".sav";
        if (std::unique_ptr<IFile> file = storage->open(path.c_str(), OpenMode::Write))
            file->write(out.data(), (uint32_t)out.size());
    }
    // a state that was lost is not closed: closing runs code of it, and its order is gone. What it holds is
    // left, as it is when closing it fails the same way.
    if (run.lost || jinx_lua_close(run.lua) != LUA_OK)
        lostBytes += run.used;
    run.lua = nullptr;
    run.lost = false;
    releaseLines(content);
    run.lines.clear();
    run.store.clear();
    run.storeChanged = false;
    run.tickEvery = 0;
    run.used = 0;
}

void KeyboardView_320x240::openPlugin(size_t index)
{
    if (index >= plugins.size())
        return;
    stopPlugin(true);
    const PluginInfo info = plugins[index];
    run.id = info.id;
    run.title = info.name.substr(0, 24);
    run.error.clear();
    run.close = run.redraw = false;
    openApp(App::Plugin);

    // the text of the plugin: from the card, or the one the firmware has
    std::string source;
    if (info.onCard) {
        if (!ensureStorage()) {
            run.error = "No SD card";
            return;
        }
        std::unique_ptr<IFile> file = storage->open((std::string(c_folder) + "/" + info.id + ".lua").c_str(), OpenMode::Read);
        if (!file || file->size() == 0 || file->size() > c_fileMax) {
            run.error = file && file->size() > c_fileMax ? "The file is larger than 64 KB" : "The file cannot be read";
            return;
        }
        source.resize((size_t)file->size());
        const int32_t got = file->read(source.data(), (uint32_t)source.size());
        source.resize(got > 0 ? (size_t)got : 0);
    } else {
        for (size_t i = 0; i < builtinPluginCount(); i++) {
            if (info.id == builtinPlugin(i).id)
                source = builtinPlugin(i).source;
        }
    }

    // what it kept the last time
    if (ensureStorage()) {
        if (std::unique_ptr<IFile> file = storage->open((std::string(c_folder) + "/" + info.id + ".sav").c_str(), OpenMode::Read)) {
            std::string kept((size_t)std::min<uint64_t>(file->size(), c_storeMax), '\0');
            const int32_t got = file->read(kept.data(), (uint32_t)kept.size());
            kept.resize(got > 0 ? (size_t)got : 0);
            for (size_t at = 0; at < kept.size();) {
                size_t end = kept.find('\n', at);
                if (end == std::string::npos)
                    end = kept.size();
                const size_t eq = kept.find('=', at);
                if (eq != std::string::npos && eq < end && eq > at)
                    run.store.emplace_back(kept.substr(at, eq - at), kept.substr(eq + 1, end - eq - 1));
                at = end + 1;
            }
        }
    }

    if (lostBytes > c_lostMax) {
        run.error = "Restart the device to run plugins again";
        return;
    }
    run.used = 0;
    run.lost = false;
    run.lua = lua_newstate(allocate, nullptr);
    if (!run.lua) {
        run.error = "Not enough memory for the plugin";
        return;
    }
    lua_State *L = run.lua;
    PluginApi::view = this;
    if (const size_t stack = jinx_lua_cstack_free(); stack != SIZE_MAX) {
        ILOG_INFO("plugin %s: %u bytes of C stack free", info.id.c_str(), (unsigned)stack);
    }
    lua_sethook(L, budgetHook, LUA_MASKCOUNT, c_hookEvery);
    // opening the libraries can run out of memory too, so it is a call that can fail like any other
    lua_pushcfunction(L, [](lua_State *state) {
        PluginApi::open(state);
        return 0;
    });
    startCall();
    int status = jinx_lua_pcall(L, 0, 0);
    if (status != LUA_OK) {
        pluginFailed(status == c_lost ? lostText() : errorText(L));
        return;
    }
    // text only: a file of compiled code is not checked by Lua and could do anything
    const std::string chunk = "=" + info.id;
    status = jinx_lua_load(L, source.data(), source.size(), chunk.c_str());
    if (status != LUA_OK) {
        pluginFailed(status == c_lost ? lostText() : errorText(L));
        return;
    }
    startCall();
    status = jinx_lua_pcall(L, 0, 0);
    if (status != LUA_OK) {
        pluginFailed(status == c_lost ? lostText() : errorText(L));
        return;
    }
    pluginCall("on_open", 0, false);
}

/**
 * Back in a plugin: the plugin may keep it (on_back() gives true), otherwise it is closed. False: no plugin
 * is open, or it stays.
 */
bool KeyboardView_320x240::pluginBack(void)
{
    if (app != App::Plugin)
        return false;
    if (run.lua && pluginCall("on_back", 0, true)) {
        const bool stays = lua_toboolean(run.lua, -1);
        lua_pop(run.lua, 1);
        if (stays) {
            dirty = true;
            return true;
        }
    }
    stopPlugin(true);
    run.error.clear();
    return false;
}

const char *KeyboardView_320x240::pluginTitle(void) const
{
    return run.title.c_str();
}

void KeyboardView_320x240::pluginKey(uint32_t key, bool held)
{
    if (!run.lua)
        return;
    char text[8] = "";
    const char *name = text;
    if (held)
        name = "hold";
    else if (key == LV_KEY_UP)
        name = "up";
    else if (key == LV_KEY_DOWN)
        name = "down";
    else if (key == LV_KEY_LEFT)
        name = "left";
    else if (key == LV_KEY_RIGHT)
        name = "right";
    else if (key == LV_KEY_ENTER)
        name = "ok";
    else if (key == LV_KEY_BACKSPACE)
        name = "backspace";
    else if (key >= 0x20 && key < 0x7F)
        text[0] = (char)key;
    else
        return;
    lua_pushlightuserdata(run.lua, (void *)name); // made a string inside the call, where having no memory for it is caught
    pluginCall("on_key", 1, false);
    pluginAfter();
    dirty = true;
}

// what a call of the plugin asked the view for
void KeyboardView_320x240::pluginAfter(void)
{
    if (run.redraw) {
        run.redraw = false;
        dirty = true;
    }
    if (run.close && app == App::Plugin) {
        run.close = false;
        stopPlugin(true);
        run.error.clear();
        app = App::None;
        appFromList = false;
        dirty = urgent = true;
    }
}

void KeyboardView_320x240::pluginTask(void)
{
    if (app != App::Plugin) {
        if (run.lua)
            stopPlugin(true); // the view went elsewhere over its head
        return;
    }
    if (!run.lua || !run.tickEvery || screenOff || lv_tick_elaps(run.tickLast) < run.tickEvery)
        return;
    run.tickLast = lv_tick_get();
    pluginCall("on_tick", 0, false);
    pluginAfter();
}

void KeyboardView_320x240::renderPlugin(void)
{
    if (!run.lua) {
        // it stopped: say why, in its place
        label(content, 10, 8, 0, font16, c_focus, run.error.empty() ? "The plugin is closed" : "The plugin stopped");
        lv_obj_t *text = label(content, 10, 34, 0, font12, c_text, run.error.c_str());
        lv_obj_set_width(text, c_width - 20);
        lv_label_set_long_mode(text, LV_LABEL_LONG_MODE_WRAP);
        label(content, 0, lv_obj_get_height(content) - 18, c_width, font12, c_focusHint, "Back: close", LV_TEXT_ALIGN_CENTER);
        return;
    }
    run.lines.clear();
    run.drawn = 0;
    run.drawing = true;
    const bool drew = pluginCall("on_draw", 0, false);
    run.drawing = false;
    if (!drew && run.lua)
        emptyNote(content, "This plugin has no display (no on_draw)");
    if (!run.lua) {
        // the error came while drawing: what was drawn so far goes, the message comes
        lv_obj_clean(content);
        renderPlugin();
    }
}

#endif
