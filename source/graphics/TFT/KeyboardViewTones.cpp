#include "graphics/common/Ringtones.h"
#include "graphics/view/TFT/KeyboardView_320x240.h"
#include "storage/IStorage.h"
#include "util/ILog.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>

/**
 * A tune per kind of notification and per channel. The radio (the firmware) is what sounds the buzzer for a message, with
 * its one ringtone; it asks jinxmesh_tone_copy() here whether this kind of message has another.
 *
 * Tunes are the ones of Ringtones.h and the user's own: files /tones/<name>.rtttl on the card, each one
 * tune as RTTTL text ("name:d=4,o=5,b=120:c,e,g"). The flasher page has an editor that writes them.
 *
 * The radio asks from its own thread, so it gets a copy, taken under a lock that is held here whenever a
 * tune is rewritten; it keeps no pointer into this memory. jinxmesh_play() copies too.
 */
namespace
{
constexpr size_t c_tuneBytes = 400;
constexpr size_t c_maxOwn = 40;
constexpr const char *c_folder = "/tones";
constexpr const char *c_ending = ".rtttl";

// the chosen tunes, each c_tuneBytes and empty for none: direct, emergency, then one per channel.
// Allocated once, so they sit in PSRAM, not in the little internal RAM.
constexpr size_t c_direct = 0, c_emergency = 1, c_channels = 2, c_slots = c_channels + c_max_channels;
char *tunes = nullptr;
std::mutex tunesLock;

char *slot(size_t index)
{
    return tunes ? tunes + index * c_tuneBytes : nullptr;
}

const char *builtIn(const std::string &name)
{
    for (int i = 0; i < numRingtones; i++) {
        if (name == ringtone[i].name)
            return ringtone[i].rtttl;
    }
    return nullptr;
}

// under tunesLock
void keep(size_t index, const std::string &text)
{
    if (char *buffer = slot(index))
        snprintf(buffer, c_tuneBytes, "%s", text.size() < c_tuneBytes ? text.c_str() : "");
}
} // namespace

extern "C" {
// of the firmware; stays null where it has none (the simulator, other firmware)
int jinxmesh_play(const char *rtttl) __attribute__((weak));

/**
 * Copies the tune for a text message that just came in into out (at most capacity, with its 0). Its length,
 * or 0 for the configured ringtone. An emergency message has its tune first, then a direct message, then the
 * channel it came on.
 */
int jinxmesh_tone_copy(int direct, int channel, const char *text, unsigned length, char *out, unsigned capacity)
{
    if (!out || !capacity)
        return 0;
    out[0] = 0;
    std::lock_guard<std::mutex> guard(tunesLock);
    const char *tune = nullptr;
    if (text && length >= 5 && memcmp(text, "MECP/", 5) == 0 && slot(c_emergency) && slot(c_emergency)[0])
        tune = slot(c_emergency);
    else if (direct)
        tune = slot(c_direct);
    else if (channel >= 0 && channel < c_max_channels)
        tune = slot(c_channels + (size_t)channel);
    if (!tune || !tune[0])
        return 0;
    const size_t size = strnlen(tune, c_tuneBytes - 1);
    if (size >= capacity)
        return 0; // a cut tune is no tune: the ringtone instead
    memcpy(out, tune, size);
    out[size] = 0;
    return (int)size;
}
}

/**
 * The names of the tunes in /tones, sorted.
 */
std::vector<std::string> KeyboardView_320x240::ownTones(void)
{
    std::vector<std::string> names;
    if (!ensureStorage())
        return names;
    const size_t ending = strlen(c_ending);
    storage->list(c_folder, [&names, ending](const char *name, bool isDir) {
        const size_t length = strlen(name);
        if (!isDir && length > ending && strcasecmp(name + length - ending, c_ending) == 0 && names.size() < c_maxOwn)
            names.emplace_back(name, length - ending);
    });
    std::sort(names.begin(), names.end());
    return names;
}

namespace
{
/**
 * The defaults of a tune (d=4,o=5,b=100) as the player reads them: each of the three at most once, in that
 * order, with a value it can play. The player divides by the length and the tempo and reads on past what it
 * does not know, so a file with b=0 or with something else here is no tune.
 */
bool soundDefaults(const std::string &defaults)
{
    size_t i = 0;
    for (const char key : {'d', 'o', 'b'}) {
        if (i >= defaults.size() || defaults[i] != key)
            continue;
        if (i + 1 >= defaults.size() || defaults[i + 1] != '=')
            return false;
        i += 2;
        uint32_t value = 0;
        size_t digits = 0;
        for (; i < defaults.size() && defaults[i] >= '0' && defaults[i] <= '9' && digits < 4; i++, digits++)
            value = value * 10 + (uint32_t)(defaults[i] - '0');
        if (!digits)
            return false;
        if (key == 'd' ? !(value == 1 || value == 2 || value == 4 || value == 8 || value == 16 || value == 32)
                       : key == 'o' ? (value < 3 || value > 7) : (value < 10 || value > 900))
            return false;
        if (i < defaults.size()) {
            if (defaults[i] != ',')
                return false;
            i++;
        }
    }
    return i == defaults.size();
}
} // namespace

/**
 * A tune by its name as RTTTL text: one of Ringtones.h, or else the user's own. Empty when there is none.
 */
std::string KeyboardView_320x240::tuneText(const std::string &name)
{
    if (name.empty())
        return "";
    if (const char *tune = builtIn(name))
        return tune;
    if (name.find('/') != std::string::npos || !ensureStorage())
        return "";
    auto file = storage->open((std::string(c_folder) + "/" + name + c_ending).c_str(), OpenMode::Read);
    if (!file)
        return "";
    char buf[c_tuneBytes];
    const int32_t got = file->read(buf, sizeof(buf) - 1);
    std::string text(buf, got > 0 ? (size_t)got : 0);
    // editors leave line ends and blanks; the player wants none
    text.erase(std::remove_if(text.begin(), text.end(), [](char c) { return (uint8_t)c <= ' '; }), text.end());
    // name, defaults, notes
    if (std::count(text.begin(), text.end(), ':') != 2)
        return "";
    const size_t first = text.find(':'), second = text.find(':', first + 1);
    return soundDefaults(text.substr(first + 1, second - first - 1)) ? text : "";
}

void KeyboardView_320x240::applyTones(void)
{
    // read from the card first: the radio waits on the lock, so it is held only for the copies
    std::string direct = tuneText(prefs.toneDirect), emergency = tuneText(prefs.toneEmergency);
    std::vector<std::string> channel(c_max_channels);
    for (uint8_t i = 0; i < c_max_channels; i++)
        channel[i] = tuneText(prefs.toneChannel[i]);
    std::lock_guard<std::mutex> guard(tunesLock);
    if (!tunes)
        tunes = (char *)calloc(c_slots, c_tuneBytes);
    if (!tunes)
        return; // no memory: the radio keeps its one ringtone
    keep(c_direct, direct);
    keep(c_emergency, emergency);
    for (uint8_t i = 0; i < c_max_channels; i++)
        keep(c_channels + i, channel[i]);
}

bool KeyboardView_320x240::playTone(const std::string &name)
{
    // the firmware copies the text, so it need not stay
    const std::string tune = tuneText(name);
    const bool sounds = !tune.empty() && jinxmesh_play && jinxmesh_play(tune.c_str());
    ILOG_INFO("tune %s: %s", name.c_str(), sounds ? "plays" : tune.empty() ? "no such tune" : jinxmesh_play ? "no sound" : "no player");
    return sounds;
}

/**
 * The sound of a warning: the tune of emergencies when one is picked, three short notes and a long one
 * otherwise. None while the device is silent.
 */
void KeyboardView_320x240::playAlarm(void)
{
    if (silent() || !jinxmesh_play)
        return;
    std::string text = tuneText(prefs.toneEmergency);
    if (text.empty())
        text = "warn:d=8,o=6,b=200:c,p,c,p,c,p,2g";
    jinxmesh_play(text.c_str());
}

std::string &KeyboardView_320x240::toneOf(Setting which)
{
    return which == Setting::ToneDirect ? prefs.toneDirect : which == Setting::ToneEmergency ? prefs.toneEmergency : prefs.toneTimer;
}

/**
 * The lists of tunes carry numbers: the tunes of Ringtones.h first, then the user's own as the list found
 * them. The three lists of the kinds of notification have "same" (the timer: "beeps") in front, as 0.
 */
std::string KeyboardView_320x240::toneNameAt(Setting list, uint32_t value) const
{
    if (list != Setting::AlertTone) {
        if (value == 0)
            return "";
        value--;
    }
    if (value < (uint32_t)numRingtones)
        return ringtone[value].name;
    value -= numRingtones;
    return value < pickTones.size() ? pickTones[value] : "";
}
