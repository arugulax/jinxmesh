#include "graphics/map/BlockingQueue.h"
#include "graphics/map/MapRegions.h"
#include "graphics/map/TileRanges.h"
#include "graphics/map/TlsRoots.h"
#include "graphics/map/pmtiles.hpp"
#include "util/ILog.h"
#include "util/MemoryRoom.h"
#include "util/MiniJson.h"
#include "util/MvtArchive.h"
#include "util/Sha256.h"
#include "lvgl.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

#if defined(ARDUINO_ARCH_ESP32)
#include <HTTPClient.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include <new>
#elif defined(ARCH_PORTDUINO)
#include <curl/curl.h>
#include <thread>
#endif

namespace mapregions
{
namespace
{
const char *const c_catalog = "https://github.com/Contournado/contournado/releases/download/catalog/countries.json";
// Contournado's hillshade of one area, where it has made it: the pieces the area is cut into. One short list an
// area, since the list of a whole country grows past what is read here.
const char *const c_hillshadeList = "https://github.com/Contournado/contournado/releases/download/%s-hillshade-v1/%s-hillshade-list.json";
const char *const c_ofmTileJson = "https://tiles.openfreemap.org/planet/latest";
const char *const c_userAgent = "JinxMesh/2.8 (offline map download; https://github.com/arugulax/jinxmesh)";
const char *const c_list = "/maps/regions.json";
const char *const c_noWifi = "Wi-Fi disconnected";
const char *const c_upToDate = ": already up to date";
const char *const c_aroundCode = "here-"; // the code of an area that is a circle around where the device was

IStorage *store = nullptr;

// -------- one HTTP GET, read a piece at a time --------


class Get
{
  public:
    ~Get() { end(); }
    // most: the simulator gives up an answer longer than this (it holds the whole answer in memory)
    // from: only the bytes from there on, to go on with a file that was cut off
    bool begin(const std::string &url, std::string &error, uint64_t most = UINT64_MAX, uint64_t from = 0)
    {
        end();
        // the addresses of files and lists come out of other lists: nothing but https is asked for
        if (url.compare(0, 8, "https://") != 0) {
            error = "Not an https address";
            return false;
        }
#if defined(ARDUINO_ARCH_ESP32)
        if (WiFi.status() != WL_CONNECTED) {
            error = "No Wi-Fi";
            return false;
        }
        (void)most;
        // the server's certificate is checked against the roots of TlsRoots.h, also after a redirect (the same
        // client; HTTPClient follows none that leaves https). No check, no connection: never an unchecked one
        if (!tls)
            tls.reset(new (std::nothrow) tlsroots::Client());
        if (!tls) {
            error = "Out of memory"; // not the server's certificate: the client itself could not be made
            return false;
        }
        if (!tls->useRoots()) {
            error = tlsroots::c_failed;
            return false;
        }
        tls->setHandshakeTimeout(20);
        http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
        http.setReuse(true);
        http.setTimeout(15000);
        for (bool again = false;; again = true) {
            // a line that stayed open from the answer before may have been closed by the server since: that shows only
            // when it is used, and says nothing of the server. Then once more, over a new one
            const bool kept = linked;
            tls->clearError();
            if (!http.begin(*tls, String(url.c_str()))) {
                error = "Cannot reach " + url;
                return false;
            }
            http.setUserAgent(c_userAgent);
            if (from)
                http.addHeader("Range", ("bytes=" + std::to_string(from) + "-").c_str());
            static const char *wanted[] = {"Transfer-Encoding", "Content-Range"};
            http.collectHeaders(wanted, 2);
            linked = true;
            int code = http.GET();
            if (code == (from ? HTTP_CODE_PARTIAL_CONTENT : HTTP_CODE_OK)) {
                if (!from || http.header("Content-Range").startsWith(("bytes " + std::to_string(from) + "-").c_str()))
                    break;
                code = HTTP_CODE_RANGE_NOT_SATISFIABLE; // another piece than the one asked for
            }
            char why[96] = "";
            const int tlsError = code < 0 ? tls->lastError(why, sizeof(why)) : 0;
            if (tlsroots::certificateError(tlsError)) {
                ILOG_WARN("certificate check failed (%d %s)", tlsError, why);
                error = tlsroots::c_failed;
            } else {
                error = "Answer " + std::to_string(code);
            }
            http.end();
            if (code != HTTP_CODE_NO_CONTENT)
                drop(); // the rest of an answer nobody reads would be taken for the next one
            if (code >= 0 || !kept || again)
                return false;
        }
        length = http.getSize();
        chunked = http.header("Transfer-Encoding").equalsIgnoreCase("chunked");
        chunkLeft = 0;
        chunksDone = false;
        stream = http.getStreamPtr();
        open = stream != nullptr;
        idleSince = 0;
        return open;
#elif defined(ARCH_PORTDUINO)
        body.clear();
        at = 0;
        limit = most;
        tooLong = false;
        CURL *curl = curl_easy_init();
        if (!curl) {
            error = "No curl";
            return false;
        }
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_USERAGENT, c_userAgent);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
#if LIBCURL_VERSION_NUM >= 0x075500
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https"); // a redirect does not leave https either
#else
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTPS);
#endif
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
        // as on the device: an answer that stands still for 20 s is given up
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 20L);
        // curl checks the server's certificate and name by default (CURLOPT_SSL_VERIFYPEER, _VERIFYHOST): left so
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char *p, size_t s, size_t n, void *to) -> size_t {
            Get *self = (Get *)to;
            if (self->body.size() + s * n > self->limit) {
                self->tooLong = true;
                return 0; // curl gives up: no answer longer than asked for sits in memory
            }
            self->body.append(p, s * n);
            return s * n;
        });
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, this);
        cut = false;
        if (from)
            curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE, (curl_off_t)from);
        const CURLcode result = curl_easy_perform(curl);
        long code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
        curl_off_t announced = -1;
        curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &announced);
        curl_easy_cleanup(curl);
        const long wanted = from ? 206 : 200;
        if (result != CURLE_OK && !tooLong && code == wanted && !body.empty()) {
            // as on the device: what came before the line broke is handed out, then the read fails
            cut = true;
            length = announced;
            open = true;
            return true;
        }
        if (result != CURLE_OK || code != wanted) {
            error = tooLong ? "Unexpected response size"
                    : result == CURLE_PEER_FAILED_VERIFICATION || result == CURLE_SSL_CACERT_BADFILE ? tlsroots::c_failed
                    : result == CURLE_RANGE_ERROR ? "Answer 200" // all of it instead of the rest, as the device sees it
                    : result != CURLE_OK ? curl_easy_strerror(result)
                                         : "Answer " + std::to_string(code);
            body.clear();
            body.shrink_to_fit();
            return false;
        }
        length = (int64_t)body.size();
        open = true;
        return true;
#else
        error = "No network available";
        return false;
#endif
    }
    int64_t size(void) const { return length; }
    // bytes read; 0: none yet; -1: the end (or a failure: see failed())
    int32_t read(uint8_t *buffer, uint32_t room)
    {
        if (!open)
            return -1;
#if defined(ARDUINO_ARCH_ESP32)
        if (chunked)
            return readChunked(buffer, room);
        if (length >= 0 && got >= length)
            return -1;
        const int available = stream->available();
        if (available <= 0) {
            if (!http.connected() && (length < 0 || got < length)) {
                broken = length >= 0;
                return -1;
            }
            if (!idleSince)
                idleSince = millis();
            else if (millis() - idleSince > 20000) {
                broken = true;
                return -1;
            }
            delay(2); // asleep, so that the tasks below this one run (the watchdog looks at them)
            return 0;
        }
        idleSince = 0;
        int n = stream->read(buffer, std::min<uint32_t>(room, (uint32_t)available));
        if (n < 0) {
            broken = true;
            return -1;
        }
        got += n;
        return n;
#elif defined(ARCH_PORTDUINO)
        if (at >= body.size()) {
            broken = cut;
            return -1;
        }
        const uint32_t n = std::min<uint32_t>(room, (uint32_t)(body.size() - at));
        memcpy(buffer, body.data() + at, n);
        at += n;
        return (int32_t)n;
#else
        return -1;
#endif
    }
    bool failed(void) const { return broken; }
#if defined(ARDUINO_ARCH_ESP32)
    // one byte of the raw answer, waiting (asleep) until 20 s after since; -1: none
    int rawByte(uint32_t since)
    {
        while (stream->available() <= 0) {
            if (!http.connected() || millis() - since > 20000)
                return -1;
            delay(2);
        }
        return stream->read();
    }
    // chunked transfer: "<hex size>\r\n<data>\r\n" ... "0\r\n\r\n"; the line stays open after it
    int32_t readChunked(uint8_t *buffer, uint32_t room)
    {
        if (chunksDone)
            return -1;
        if (chunkLeft == 0) {
            // the size of the next chunk, after the one empty line that ends the chunk before. All of it within
            // 20 s and no longer than such a line is: a server that sends empty lines or bytes without end
            // does not keep this waiting
            char line[20];
            size_t n = 0, seen = 0;
            bool blank = false;
            const uint32_t since = millis();
            for (;;) {
                const int c = rawByte(since);
                if (c < 0 || ++seen > 64) {
                    broken = true;
                    return -1;
                }
                if (c == '\n') {
                    if (n || blank)
                        break;
                    blank = true; // the end of the chunk before
                    continue;
                }
                if (c != '\r' && n + 1 < sizeof(line))
                    line[n++] = (char)c;
            }
            // hex digits, then nothing or an extension (";..."); anything else is not a size, and is not taken
            // for the end of the answer
            size_t digits = 0;
            for (; digits < n && !(chunkLeft >> 28); digits++) {
                const char c = line[digits];
                const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                if (digit < 0)
                    break;
                chunkLeft = chunkLeft << 4 | (uint32_t)digit;
            }
            if (digits == 0 || (digits < n && line[digits] != ';' && line[digits] != ' ')) {
                chunkLeft = 0;
                broken = true;
                return -1;
            }
            if (chunkLeft == 0) {
                chunksDone = true;
                return -1;
            }
        }
        const int available = stream->available();
        if (available <= 0) {
            if (!http.connected()) {
                broken = true;
                return -1;
            }
            if (!idleSince)
                idleSince = millis();
            else if (millis() - idleSince > 20000) {
                broken = true;
                return -1;
            }
            delay(2);
            return 0;
        }
        idleSince = 0;
        const int n = stream->read(buffer, std::min<uint32_t>(std::min<uint32_t>(room, (uint32_t)available), chunkLeft));
        if (n < 0) {
            broken = true;
            return -1;
        }
        chunkLeft -= (uint32_t)n;
        got += n;
        return n;
    }
#endif
    void end(void)
    {
#if defined(ARDUINO_ARCH_ESP32)
        if (open) {
            // the line is used again only when the answer was read to its end: what is left of it would be taken for
            // the next one
            const bool whole = !broken && (chunked ? chunksDone : length >= 0 && got >= length);
            http.end();
            if (!whole)
                drop();
        }
        stream = nullptr;
#elif defined(ARCH_PORTDUINO)
        body.clear();
        body.shrink_to_fit(); // a whole map file may have been in it
        at = 0;
#endif
        open = false;
        broken = false;
        got = 0;
        length = -1;
    }
    // closes the line too, which gives back the memory of its encryption
    void drop(void)
    {
#if defined(ARDUINO_ARCH_ESP32)
        if (linked && tls)
            tls->stop();
        linked = false;
        open = false;
        stream = nullptr;
#else
        end();
#endif
    }
    // the whole answer, for small ones (lists, tiles)
    bool text(const std::string &url, std::string &out, size_t most, std::string &error)
    {
        out.clear();
        return each(url, most, error, [&out, &error](const char *data, size_t n) {
            if (out.size() + n > out.capacity()) {
                // in steps of its own: doubling asks for the most just when there is the least
                const size_t more = out.size() + std::max(n, std::min<size_t>(std::max<size_t>(out.size(), 4096), 64 * 1024));
                if (!memoryRoom(more)) {
                    error = "Out of memory";
                    return false;
                }
                out.reserve(more);
            }
            out.append(data, n);
            return true;
        });
    }
    // the whole answer, a piece at a time to take, which returns false (and says why in error) to end it
    bool each(const std::string &url, size_t most, std::string &error, const std::function<bool(const char *, size_t)> &take)
    {
        if (!begin(url, error, most))
            return false;
        size_t sum = 0;

        uint8_t buffer[1024];
        // a small answer is here within the minute; one that trickles in byte by byte would hold the caller
        // (the display's task, for a list or a part's tile) as long as the server likes
        const uint32_t since = lv_tick_get();
        for (;;) {
            if (lv_tick_elaps(since) > 60000) {
                error = "The server is too slow";
                end();
                return false;
            }
            const int32_t n = read(buffer, sizeof(buffer));
            if (n < 0)
                break;
            if (n == 0)
                continue; // read() slept a little
            sum += (size_t)n;
            if (sum > most) {
                error = "Unexpected response size";
                end();
                return false;
            }
            if (!take((const char *)buffer, (size_t)n)) {
                end();
                return false;
            }
        }
        const bool ok = !failed();
        end();
        if (!ok)
            error = "Connection lost";
        return ok;
    }

  private:
#if defined(ARDUINO_ARCH_ESP32)
    // before http: http stops its client when it goes, so the client must still be there then
    std::unique_ptr<tlsroots::Client> tls;
    HTTPClient http;
    WiFiClient *stream = nullptr;
    uint32_t idleSince = 0;
    bool chunked = false, chunksDone = false;
    bool linked = false; // a line may be open, in use or kept for the next answer
    uint32_t chunkLeft = 0;
#elif defined(ARCH_PORTDUINO)
    std::string body;
    size_t at = 0;
    uint64_t limit = UINT64_MAX;
    bool tooLong = false, cut = false;
#endif
    int64_t length = -1, got = 0;
    bool open = false, broken = false;
};

// -------- the list of regions on the card --------

std::string quoted(const std::string &text)
{
    std::string out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\')
            out += '\\';
        if ((uint8_t)c >= 32)
            out += c;
    }
    return out + "\"";
}

// a count or size out of a list; what is not one (negative, not a number, beyond any file) counts as 0
uint64_t whole(double v, uint64_t most)
{
    return v >= 0 && v <= (double)most ? (uint64_t)v : 0;
}

// a longitude or latitude out of a list; what is not one counts as 0
double latLon(double v, double most)
{
    return v >= -most && v <= most ? v : 0;
}

// a name out of a list that becomes a file's name on the card: letters, digits, '-', '_' and '.', and nothing
// that leads out of the folder it is meant for
bool plainName(const std::string &name)
{
    if (name.empty() || name.size() > 64 || name[0] == '.' || name.find("..") != std::string::npos)
        return false;
    for (char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
            return false;
    return true;
}

bool endsWith(const std::string &text, const char *end)
{
    const size_t n = strlen(end);
    return text.size() > n && text.compare(text.size() - n, n, end) == 0;
}

// what a file of Contournado is, by its name; 0: nothing the device uses
uint8_t kindOf(const std::string &name)
{
    return endsWith(name, "-contours.pmtiles")                                            ? Contours
           : endsWith(name, "-elevation.pmtiles") || endsWith(name, "-hillshade.pmtiles") ? Hillshade
                                                                                          : 0;
}

uint8_t kindsOf(const std::vector<std::string> &paths)
{
    uint8_t kinds = 0;
    for (const std::string &p : paths)
        kinds |= kindOf(p);
    return kinds;
}

// a SHA-256 as the lists give it: 64 hex digits, here in lower case as Sha256 writes them
bool checksum(std::string &sum)
{
    if (sum.size() != 64)
        return false;
    for (char &c : sum) {
        if (c >= 'A' && c <= 'F')
            c = (char)(c - 'A' + 'a');
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return true;
}

constexpr uint64_t c_mostFileBytes = 1ull << 40; // no map file is near this; sums of such sizes do not wrap

std::vector<Installed> readList(void)
{
    std::vector<Installed> out;
    if (!store)
        return out;
    auto file = store->open(c_list, OpenMode::Read);
    if (!file) // the card was pulled or the power went between the old list's end and the new one's arrival
        file = store->open((std::string(c_list) + ".new").c_str(), OpenMode::Read);
    if (!file)
        return out;
    std::string text;
    char buffer[512];
    int32_t n;
    while ((n = file->read(buffer, sizeof(buffer))) > 0 && text.size() < 256 * 1024)
        text.append(buffer, n);
    minijson::Value root;
    if (!minijson::parse(text, root)) {
        ILOG_WARN("%s cannot be read, %u bytes", c_list, (unsigned)text.size());
        return out;
    }
    for (const minijson::Value &r : root["regions"].items) {
        Installed one;
        one.source = r["source"].str();
        one.area = r["area"].str();
        one.name = r["name"].str();
        one.version = r["version"].str();
        one.bytes = whole(r["bytes"].num(), 1ull << 50);
        one.west = latLon(r["west"].num(), 180), one.south = latLon(r["south"].num(), 90);
        one.east = latLon(r["east"].num(), 180), one.north = latLon(r["north"].num(), 90);
        one.nextTile = (uint32_t)whole(r["nextTile"].num(), UINT32_MAX);
        one.tiles = (uint32_t)whole(r["tiles"].num(), UINT32_MAX);
        one.kinds = (uint8_t)whole(r["kinds"].num(), AllKinds);
        if (!one.kinds) // written before there was a choice
            one.kinds = AllKinds;
        for (const minijson::Value &p : r["paths"].items)
            one.paths.push_back(p.str());
        for (const minijson::Value &p : r["sha256"].items)
            one.sha256.push_back(p.str());
        out.push_back(std::move(one));
    }
    return out;
}

bool writeList(const std::vector<Installed> &list)
{
    if (!store)
        return false;
    std::string text = "{\"regions\": [\n";
    for (size_t i = 0; i < list.size(); i++) {
        const Installed &r = list[i];
        // the size not with %llu: the C library of the device has no such thing and writes the letters "lu", which
        // made every list written there one that cannot be read
        char numbers[220];
        snprintf(numbers, sizeof(numbers), "\"west\": %.5f, \"south\": %.5f, \"east\": %.5f, \"north\": %.5f, \"nextTile\": %u, \"tiles\": %u, \"kinds\": %u",
                 r.west, r.south, r.east, r.north, (unsigned)r.nextTile, (unsigned)r.tiles, (unsigned)r.kinds);
        text += "  {\"source\": " + quoted(r.source) + ", \"area\": " + quoted(r.area) + ", \"name\": " + quoted(r.name) +
                ", \"version\": " + quoted(r.version) + ", \"bytes\": " + std::to_string(r.bytes) + ", " + numbers + ", \"paths\": [";
        for (size_t j = 0; j < r.paths.size(); j++)
            text += (j ? ", " : "") + quoted(r.paths[j]);
        text += "], \"sha256\": [";
        for (size_t j = 0; j < r.sha256.size(); j++)
            text += (j ? ", " : "") + quoted(r.sha256[j]);
        text += std::string("]}") + (i + 1 < list.size() ? "," : "") + "\n";
    }
    text += "]}\n";
    store->mkdir("/maps");
    // written beside the old list and then put in its place: a card that is full, or pulled half way, leaves
    // the old list whole and not a cut one that reads as "no regions"
    const std::string fresh = std::string(c_list) + ".new";
    {
        auto file = store->open(fresh.c_str(), OpenMode::Write);
        if (!file || file->write(text.data(), (uint32_t)text.size()) != (int32_t)text.size()) {
            file.reset();
            store->remove(fresh.c_str());
            return false;
        }
    }
    if (store->rename(fresh.c_str(), c_list))
        return true;
    // a card that cannot rename: the list is written where it lies
    store->remove(fresh.c_str());
    auto file = store->open(c_list, OpenMode::Write);
    return file && file->write(text.data(), (uint32_t)text.size()) == (int32_t)text.size();
}

Installed *findIn(std::vector<Installed> &list, const std::string &source, const std::string &area)
{
    for (Installed &r : list)
        if (r.source == source && r.area == area)
            return &r;
    return nullptr;
}


// said(): an error for the person who reads it, see below
std::string said(const std::string &error);

// -------- the task that waits for servers --------
// A secure connection takes the M9 many seconds, most of it arithmetic: on the display's task that is a dead screen. So
// one task makes them, one after the other (the memory holds one, not two), and hands over what came.

struct NetJob {
    enum What : uint8_t { List, Line, Tile } what = List;
    uint32_t id = 0;
    std::string name, url; // a list: its name on the card
    uint64_t most = 0, from = 0;
};
struct NetAnswer {
    uint32_t id = 0;
    NetJob::What what = NetJob::List;
    std::string name, error;
    bool ok = false, changed = false;
    std::unique_ptr<Get> line; // the open answer of a file
    std::string text;          // a tile
};

const char *const c_lists = "/geo/contournado/";
const char *const c_tiles = "openfreemap"; // the list with the address of OpenFreeMap's tiles
const char *const c_listMark = "JXLIST1";

std::string listPath(const std::string &name)
{
    return c_lists + name + ".txt";
}

// a field of a line of a list
std::string field(std::string text)
{
    for (char &c : text)
        if ((uint8_t)c < 32)
            c = ' ';
    return text;
}

std::string fileLine(const minijson::Value &f)
{
    std::string sum = f["sha256"].str();
    checksum(sum); // in lower case; startContournado refuses a file without one
    return "F\t" + field(f["name"].str()) + "\t" + field(f["url"].str()) + "\t" + field(sum) + "\t" +
           std::to_string(whole(f["bytes"].num(), c_mostFileBytes)) + "\n";
}

// a list as its server gives it, in the lines that the card keeps: what the device uses of it, quick to read
bool listLines(const std::string &name, const std::string &text, std::string &out, std::string &error)
{
    minijson::Value root;
    const bool tiles = name == c_tiles;
    error = tiles ? "Invalid response from OpenFreeMap" : "Invalid response from Contournado";
    if (!minijson::parse(text, root))
        return false;
    if (tiles) {
        if (root["tiles"].size() == 0)
            return false;
        // ".../planet/20261214_190122_pt/{z}/{x}/{y}.pbf": the version is the folder before {z}
        const std::string url = root["tiles"].at(0).str();
        const size_t z = url.find("/{z}");
        const size_t slash = z == std::string::npos || !z ? std::string::npos : url.rfind('/', z - 1);
        out = "T\t" + field(url) + "\t" + field(slash == std::string::npos ? "" : url.substr(slash + 1, z - slash - 1)) + "\n";
        return !url.empty();
    }
    if (name == c_countries) {
        if (root.type != minijson::Value::Array)
            return false;
        for (const minijson::Value &c : root.items)
            out += "C\t" + field(c["code"].str()) + "\t" + field(c["name"].str()) + "\t" + field(c["url"].str()) + "\n";
        return !out.empty();
    }
    if (endsWith(name, "-hillshade")) {
        for (const minijson::Value &piece : root["areas"].items)
            for (const minijson::Value &f : piece["files"].items)
                if (endsWith(f["name"].str(), "-hillshade.pmtiles"))
                    out += fileLine(f);
        return true;
    }
    for (const minijson::Value &a : root["areas"].items) {
        const minijson::Value &b = a["bounds"];
        char bounds[80];
        snprintf(bounds, sizeof(bounds), "\t%.5f\t%.5f\t%.5f\t%.5f\n", latLon(b.at(0).num(), 180), latLon(b.at(1).num(), 90), latLon(b.at(2).num(), 180),
                 latLon(b.at(3).num(), 90));
        out += "A\t" + field(a["code"].str()) + "\t" + field(a["name"].str()) + "\t" + field(a["made"].str()) + bounds;
        for (const minijson::Value &f : a["files"].items)
            if (kindOf(f["name"].str()))
                out += fileLine(f);
    }
    return !out.empty();
}

// the seconds since 1970, where the clock is set; else 0
uint32_t clockNow(void)
{
    const time_t now = time(nullptr);
    return now > 1700000000 ? (uint32_t)now : 0;
}

// a list from the card, without its first line; fetched: when, 0 when the clock was not set
bool readLines(const std::string &name, std::string &out, uint32_t *fetched = nullptr)
{
    out.clear();
    if (!store)
        return false;
    auto file = store->open(listPath(name).c_str(), OpenMode::Read);
    if (!file || file->size() < 10 || file->size() > 512 * 1024 || !memoryRoom((size_t)file->size()))
        return false;
    out.resize((size_t)file->size());
    if (file->read((uint8_t *)&out[0], (uint32_t)out.size()) != (int32_t)out.size() || out.compare(0, strlen(c_listMark), c_listMark) != 0) {
        out.clear();
        return false;
    }
    if (fetched)
        *fetched = (uint32_t)strtoul(out.c_str() + strlen(c_listMark), nullptr, 10);
    const size_t line = out.find('\n');
    out.erase(0, line == std::string::npos ? out.size() : line + 1);
    return true;
}

bool writeLines(const std::string &name, const std::string &lines)
{
    if (!store)
        return false;
    store->mkdir("/geo");
    store->mkdir(std::string(c_lists, strlen(c_lists) - 1).c_str());
    const std::string path = listPath(name), part = path + ".part";
    {
        auto file = store->open(part.c_str(), OpenMode::Write);
        const std::string head = std::string(c_listMark) + "\t" + std::to_string(clockNow()) + "\n";
        if (!file || file->write(head.data(), (uint32_t)head.size()) != (int32_t)head.size() ||
            (!lines.empty() && file->write(lines.data(), (uint32_t)lines.size()) != (int32_t)lines.size()))
            return false;
    }
    store->remove(path.c_str());
    return store->rename(part.c_str(), path.c_str());
}

// the fields of the next line; false: no more
bool nextLine(const std::string &text, size_t &at, std::vector<std::string> &fields)
{
    fields.clear();
    if (at >= text.size())
        return false;
    const size_t end = std::min(text.find('\n', at), text.size());
    for (;;) {
        const size_t tab = std::min(text.find('\t', at), end);
        fields.push_back(text.substr(at, tab - at));
        if (tab == end)
            break;
        at = tab + 1;
    }
    at = end + 1;
    return true;
}

bool fileOf(const std::vector<std::string> &fields, File &file)
{
    if (fields.size() < 5 || fields[0] != "F")
        return false;
    file.name = fields[1], file.url = fields[2], file.sha256 = fields[3];
    file.bytes = std::min<uint64_t>(strtoull(fields[4].c_str(), nullptr, 10), c_mostFileBytes);
    return true;
}

class Net
{
  public:
    // 0: not now
    uint32_t ask(NetJob job)
    {
        if (resting)
            return 0;
        job.id = ++last ? last : ++last;
        const uint32_t id = job.id;
        {
            std::lock_guard<std::mutex> guard(lock);
            wanted.push_back(id);
        }
        const bool there = start();
        if (there)
            jobs.push(std::move(job));
        else
            work(job); // no memory for the task: here, as it was before there was one
        return id;
    }
    bool take(uint32_t id, NetAnswer &out)
    {
        std::lock_guard<std::mutex> guard(lock);
        for (auto it = answers.begin(); it != answers.end(); ++it)
            if (it->id == id) {
                out = std::move(*it);
                answers.erase(it);
                wanted.erase(std::remove(wanted.begin(), wanted.end(), id), wanted.end());
                return true;
            }
        return false;
    }
    // nobody waits for it any more: what it brings goes away with it
    void forget(uint32_t id)
    {
        if (!id)
            return;
        std::lock_guard<std::mutex> guard(lock);
        wanted.erase(std::remove(wanted.begin(), wanted.end(), id), wanted.end());
        answers.erase(std::remove_if(answers.begin(), answers.end(), [id](const NetAnswer &a) { return a.id == id; }), answers.end());
    }
    // the connection kept from one tile to the next
    void hangUp(void) { drop = true; }
    void rest(bool on) { resting = on; }
    bool busy(void)
    {
        std::lock_guard<std::mutex> guard(lock);
        return working || kept || !wanted.empty();
    }
    // nothing open and nothing under way
    bool idle(void)
    {
        std::lock_guard<std::mutex> guard(lock);
        return !working && !kept;
    }

  private:
    BlockingQueue<NetJob> jobs;
    std::mutex lock; // of what is below
    std::vector<NetAnswer> answers;
    std::vector<uint32_t> wanted;
    bool working = false, kept = false;
    // the UI task's
    uint32_t last = 0;
    bool resting = false, running = false;
    std::atomic<bool> drop{false};
    std::unique_ptr<Get> tileLine; // the task's own
    uint32_t tileAt = 0;

    bool isWanted(uint32_t id)
    {
        std::lock_guard<std::mutex> guard(lock);
        return std::find(wanted.begin(), wanted.end(), id) != wanted.end();
    }
    void closeTile(void)
    {
        tileLine.reset();
        std::lock_guard<std::mutex> guard(lock);
        kept = false;
    }
    void work(NetJob &job)
    {
        {
            std::lock_guard<std::mutex> guard(lock);
            working = true;
        }
        if (isWanted(job.id)) {
            NetAnswer a;
            a.id = job.id, a.what = job.what, a.name = job.name;
            const uint32_t since = lv_tick_get();
            if (job.what != NetJob::Tile)
                closeTile();
            if (job.what == NetJob::List)
                list(job, a);
            else if (job.what == NetJob::Line) {
                a.line.reset(new (std::nothrow) Get());
                a.error = "Out of memory";
                a.ok = a.line && a.line->begin(job.url, a.error, job.most, job.from);
                if (!a.ok)
                    a.line.reset();
            } else {
                if (!tileLine)
                    tileLine.reset(new (std::nothrow) Get());
                a.error = "Out of memory";
                a.ok = tileLine && tileLine->text(job.url, a.text, (size_t)job.most, a.error);
                if (!a.ok && a.error != "Answer 204" && a.error != "Answer 404")
                    closeTile();
                tileAt = lv_tick_get();
            }
            if (job.what != NetJob::Tile)
                ILOG_DEBUG("%s %s in %u ms", job.what == NetJob::List ? job.name.c_str() : "connection", a.ok ? "came" : a.error.c_str(),
                           (unsigned)lv_tick_elaps(since));
            std::lock_guard<std::mutex> guard(lock);
            kept = tileLine != nullptr;
            if (std::find(wanted.begin(), wanted.end(), job.id) != wanted.end())
                answers.push_back(std::move(a));
        }
        // an answer that nobody wanted has gone by now, and its connection with it
        std::lock_guard<std::mutex> guard(lock);
        working = false;
    }
    void list(const NetJob &job, NetAnswer &a)
    {
        std::string text, lines, before;
        {
            Get get;
            if (!get.text(job.url, text, 512 * 1024, a.error)) {
                // no hillshade yet for this area is no error: its contour lines come without. Any other failure (Wi-Fi,
                // the certificate, a broken list) is not taken as "none"
                if (a.error != "Answer 404" || !endsWith(job.name, "-hillshade")) {
                    a.error = said(a.error);
                    return;
                }
                text = "{}";
            }
        }
        if (!listLines(job.name, text, lines, a.error))
            return;
        std::string().swap(text);
        a.changed = !readLines(job.name, before) || before != lines;
        a.ok = writeLines(job.name, lines);
        a.error = a.ok ? "" : "Cannot write to the SD card";
    }
    void loop(void)
    {
        for (;;) {
            NetJob job;
            const bool any = jobs.pop(job, 200);
            if (tileLine && (drop.exchange(false) || lv_tick_elaps(tileAt) > 5000))
                closeTile();
            drop = false;
            if (any)
                work(job);
        }
    }
    bool start(void)
    {
        if (running)
            return true;
#if defined(ARDUINO_ARCH_ESP32)
        // like the task that fetches tiles: beside the display's processor, its stack in PSRAM (it never writes the flash)
        constexpr uint32_t c_stack = 16384;
#if defined(CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM)
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) > 4 * c_stack)
            running = xTaskCreatePinnedToCoreWithCaps([](void *self) { ((Net *)self)->loop(); }, "mapNet", c_stack, this, 1, nullptr, 0,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
#endif
        if (!running)
            running = xTaskCreatePinnedToCore([](void *self) { ((Net *)self)->loop(); }, "mapNet", c_stack, this, 1, nullptr, 0) == pdPASS;
        if (!running)
            ILOG_WARN("no memory for the task of map downloads");
#else
        std::thread([this]() { loop(); }).detach();
        running = true;
#endif
        return running;
    }
};
// never taken down: its task may be at work when the program ends
Net &net = *new Net();

// a question to the task: forgotten when it goes, or another takes its place
struct Asked {
    uint32_t id = 0;
    Asked() = default;
    Asked(const Asked &) = delete;
    ~Asked() { net.forget(id); }
    Asked &operator=(Asked &&other)
    {
        if (this != &other) {
            net.forget(id);
            id = other.id;
            other.id = 0;
        }
        return *this;
    }
    void ask(NetJob job)
    {
        net.forget(id);
        id = net.ask(std::move(job));
    }
    bool take(NetAnswer &a)
    {
        if (!id || !net.take(id, a))
            return false;
        id = 0;
        return true;
    }
    void forget(void)
    {
        net.forget(id);
        id = 0;
    }
};

// what became of the lists since the start
struct ListState {
    Asked asked;
    bool ok = false, known = false; // known: the one on the card was looked at
    uint32_t at = 0;                // lv tick of the last outcome
    uint32_t fetched = 0;           // clock of the one on the card
    uint8_t tries = 0;              // in a row that failed
    std::string error;
};
std::map<std::string, ListState> lists;
std::vector<News> news;

void takeLists(void)
{
    for (auto &l : lists) {
        NetAnswer a;
        if (!l.second.asked.take(a))
            continue;
        ListState &s = l.second;
        s.at = lv_tick_get();
        s.ok = a.ok;
        s.error = a.error;
        s.tries = a.ok ? 0 : std::min(s.tries + 1, 100);
        if (a.ok)
            s.known = true, s.fetched = clockNow();
        if (news.size() < 40)
            news.push_back({l.first, a.ok ? "" : a.error, a.changed});
    }
}

// the one on the card cannot be read: it is as if there were none
bool unusable(const std::string &name)
{
    ListState &s = lists[name];
    s.ok = false, s.known = true, s.fetched = 0;
    return false;
}

// the one on the card is younger than that
bool young(const std::string &name, uint32_t age)
{
    if (!store || !store->exists(listPath(name).c_str()))
        return false; // another card, or it was deleted
    ListState &s = lists[name];
    if (s.ok)
        return lv_tick_elaps(s.at) < age;
    if (!s.known) {
        std::string lines;
        s.known = true;
        if (!readLines(name, lines, &s.fetched))
            s.fetched = 0;
    }
    const uint32_t now = clockNow();
    return s.fetched && now >= s.fetched && now - s.fetched < age / 1000;
}

// -------- the tiles of an area, for OpenFreeMap: zoom 0 to 14, row by row --------

// -------- the download under way --------

struct Job {
    // a file of Contournado
    std::string url, path, sha256, label;
    uint64_t bytes = 0;
    // a part of OpenFreeMap (url empty)
    std::string tileUrl; // with {z} {x} {y}
    uint32_t first = 0, last = 0; // tiles [first, last)
};

struct Run {
    bool active = false;
    std::unique_ptr<TileRanges> ranges; // the tiles of the area, of OpenFreeMap
    std::string source, area, name, version;
    double west = 0, south = 0, east = 0, north = 0;
    std::vector<Job> jobs;
    size_t job = 0;
    // a file
    std::unique_ptr<IFile> out;
    Sha256 sha;
    uint64_t written = 0;
    bool started = false;
    // trouble with the connection: tried again after a while
    uint8_t tries = 0;
    uint32_t wait = 0, waitSince = 0; // ms
    uint64_t triedAt = 0;             // how far it was at the last trouble
    std::string trouble;
    // the card failed: gone on with once it answers again, from the last place where the file was closed, which is
    // as far as the card surely has it
    bool noCard = false;
    uint32_t askedCard = 0;
    uint64_t safeBytes = 0;
    Sha256 safeSha;
    size_t safeEntries = 0;
    uint32_t safeTile = 0;
    uint32_t files = 0; // of Contournado's area, with those that are on the card already
    uint8_t kinds = AllKinds, asked = AllKinds; // what the area has after this download, and what this one is for
    // a part of OpenFreeMap
    uint32_t tile = 0;
    struct Entry {
        uint64_t id;
        uint64_t offset;
        uint32_t length;
    };
    std::vector<Entry> entries;
    uint64_t dataBytes = 0;
    bool gzipped = false;
    uint8_t minZoom = 255, maxZoom = 0;
    std::string partPath;
    uint32_t partTiles = 0, areaTiles = 0;
    // what is shown
    uint64_t done = 0, total = 0;
    uint64_t kept = 0; // what was on the card before this download: shown as done, so that it goes on and not from 0%
    std::vector<std::string> paths, sums;
    Asked asked_; // its connection, or its next tile
} run;
std::unique_ptr<Get> line; // the connection of the download under way

void hangUp(void)
{
    line.reset();
    run.asked_.forget();
    net.hangUp();
}
// a file that was cut off and could not be ended: gone on with from here, when the same one is asked for again
struct Half {
    std::string path, sha256;
    uint64_t written = 0;
    Sha256 sha;
} half;
constexpr uint8_t c_tries = 8;       // in a row without getting on
constexpr uint64_t c_safeEvery = 8 * 1000 * 1000; // bytes between two places where the file is closed
constexpr uint32_t c_longWait = 60000; // ms, the longest pause between two of them
std::string lastMessage;
std::vector<Area> queue; // the areas still to come
Area current;            // the one under way, from Contournado
bool queueHeld = false;
std::vector<uint8_t> buffer;

void finish(const std::string &message)
{
    hangUp();
    run.out.reset();
    run.active = false;
    run.jobs.clear();
    lastMessage = message;
    ILOG_INFO("map download: %s", message.c_str());
}

void dropHalf(void)
{
    if (!half.path.empty())
        store->remove((half.path + ".part").c_str());
    half = Half();
}

// keep: only the connection was at fault, what came of the file is good
void fail(const std::string &why, bool keep = false)
{
    // a file that was not finished is not left as one that looks whole
    if (!run.partPath.empty())
        store->remove((run.partPath + ".part").c_str());
    if (run.job < run.jobs.size() && !run.jobs[run.job].path.empty()) {
        const Job &job = run.jobs[run.job];
        if (keep && run.out && run.written) {
            half.path = job.path, half.sha256 = job.sha256;
            half.written = run.written, half.sha = run.sha;
        } else if (run.out || half.path == job.path) {
            run.out.reset();
            store->remove((job.path + ".part").c_str());
            half = Half();
        }
    }
    if (run.source == "contournado" && !current.code.empty()) {
        // again when the user says so (goOn), and what comes after it waits as well
        queue.insert(queue.begin(), current);
        current = Area();
        queueHeld = true;
    }
    finish(run.name + ": " + why);
}

// the same for the person who reads it: the numbers are HTTP's, below 0 those of the ESP32's HTTPClient
std::string said(const std::string &error)
{
    if (error.compare(0, 7, "Answer ") != 0)
        return error;
    const int code = atoi(error.c_str() + 7);
    if (code == -1)
        return "No connection to the server";
    if (code == -11)
        return "No response from the server";
    if (code < 0)
        return "Connection lost";
    if (code == 404 || code == 410)
        return "Not found on the server";
    return "Server error " + std::to_string(code);
}

// what is not there will not be there in a minute either
bool lasting(const std::string &error)
{
    return error == "Answer 404" || error == "Answer 410" || error == "Not an https address";
}

// the connection failed: true when it is tried again, after a pause that grows while nothing comes
bool again(const std::string &error)
{
    hangUp();
    run.started = false;
    if (lasting(error))
        return false;
    const uint64_t at = run.done;
    if (at > run.triedAt)
        run.tries = 0;
    run.triedAt = at;
    if (++run.tries > c_tries)
        return false;
    run.wait = std::min<uint32_t>(c_longWait, 1000u << run.tries);
    run.waitSince = lv_tick_get();
    run.trouble = said(error);
#if defined(ARDUINO_ARCH_ESP32)
    ILOG_WARN("map download: %s: %s, again in %u s (Wi-Fi %d dBm, %u bytes of internal RAM free, %u in one piece)", run.name.c_str(),
              error.c_str(), (unsigned)(run.wait / 1000), (int)WiFi.RSSI(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
              (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
#else
    ILOG_WARN("map download: %s: %s, again in %u s", run.name.c_str(), error.c_str(), (unsigned)(run.wait / 1000));
#endif
    return true;
}

// a write failed: true when the download goes on once the card answers, false when the card is full
bool cardFailed(void)
{
    StorageInfo info;
    const bool answers = store->info(info);
    if (answers && info.statsValid && info.free < 2000000)
        return false;
    run.out.reset();
    if (run.source == "openfreemap") {
        run.entries.resize(run.safeEntries);
        run.dataBytes = run.safeBytes;
        run.tile = std::max(run.safeTile, run.jobs[0].first);
        run.done = run.tile - run.jobs[0].first;
    } else {
        const Job &job = run.jobs[run.job];
        half.path = job.path, half.sha256 = job.sha256;
        half.written = run.safeBytes, half.sha = run.safeSha;
        run.done -= std::min(run.done, run.written);
        run.written = 0;
    }
    run.triedAt = run.done;
    if (!again("SD card not responding"))
        return false;
    if (!answers) {
        run.noCard = true;
        run.askedCard = lv_tick_get();
        run.tries = 0;
    }
    return true;
}

// the file is closed and opened again: what came until here is on the card, whatever happens to it next
bool keepSafe(const std::string &part)
{
    run.out.reset();
    run.out = store->open(part.c_str(), OpenMode::Append);
    return run.out != nullptr;
}

// goes on writing at that place; what a failed card has behind it is written over
bool openAt(const std::string &part, uint64_t at)
{
    auto there = store->open(part.c_str(), OpenMode::Read);
    const bool enough = there && there->size() >= at;
    there.reset();
    if (enough)
        run.out = store->open(part.c_str(), OpenMode::Append);
    if (run.out && !run.out->seek(at))
        run.out.reset();
    return run.out != nullptr;
}

bool waiting(void)
{
    if (run.wait && lv_tick_elaps(run.waitSince) < run.wait)
        return true;
    run.wait = 0;
    return false;
}

std::string expand(std::string url, uint8_t z, uint32_t x, uint32_t y)
{
    auto put = [&](const char *key, uint32_t value) {
        const size_t at = url.find(key);
        if (at != std::string::npos)
            url.replace(at, strlen(key), std::to_string(value));
    };
    put("{z}", z);
    put("{x}", x);
    put("{y}", y);
    return url;
}

void varint(std::string &out, uint64_t v)
{
    while (v >= 0x80) {
        out += (char)(v & 0x7F | 0x80);
        v >>= 7;
    }
    out += (char)v;
}

// the part's file: the header first (written last), the tiles, the directory after them
bool closePart(void)
{
    std::sort(run.entries.begin(), run.entries.end(), [](const Run::Entry &a, const Run::Entry &b) { return a.id < b.id; });
    std::string dir;
    varint(dir, run.entries.size());
    uint64_t last = 0;
    for (const auto &e : run.entries) {
        varint(dir, e.id - last);
        last = e.id;
    }
    for (size_t i = 0; i < run.entries.size(); i++)
        varint(dir, 1);
    for (const auto &e : run.entries)
        varint(dir, e.length);
    for (size_t i = 0; i < run.entries.size(); i++) {
        const bool follows = i && run.entries[i].offset == run.entries[i - 1].offset + run.entries[i - 1].length;
        varint(dir, follows ? 0 : run.entries[i].offset + 1);
    }
    const uint64_t dataOffset = pmtiles::HEADER_BYTES, dirOffset = dataOffset + run.dataBytes;
    if (run.out->write(dir.data(), (uint32_t)dir.size()) != (int32_t)dir.size())
        return false;
    // the header
    uint8_t h[pmtiles::HEADER_BYTES] = {};
    memcpy(h, "PMTiles", 7);
    h[7] = 3;
    auto u64 = [&](int at, uint64_t v) {
        for (int i = 0; i < 8; i++)
            h[at + i] = (uint8_t)(v >> (8 * i));
    };
    auto i32 = [&](int at, int32_t v) {
        for (int i = 0; i < 4; i++)
            h[at + i] = (uint8_t)((uint32_t)v >> (8 * i));
    };
    u64(8, dirOffset);
    u64(16, dir.size());
    u64(24, dirOffset + dir.size()); // no metadata
    u64(32, 0);
    u64(40, 0); // no leaf directories
    u64(48, 0);
    u64(56, dataOffset);
    u64(64, run.dataBytes);
    u64(72, run.entries.size());
    u64(80, run.entries.size());
    u64(88, run.entries.size());
    h[96] = 0;                       // not clustered: the tiles lie in the order they came, row by row
    h[97] = pmtiles::COMPRESSION_NONE; // the directory
    h[98] = run.gzipped ? pmtiles::COMPRESSION_GZIP : pmtiles::COMPRESSION_NONE;
    h[99] = pmtiles::TILETYPE_MVT;
    h[100] = run.minZoom;
    h[101] = run.maxZoom;
    i32(102, (int32_t)lround(run.west * 1e7));
    i32(106, (int32_t)lround(run.south * 1e7));
    i32(110, (int32_t)lround(run.east * 1e7));
    i32(114, (int32_t)lround(run.north * 1e7));
    h[118] = run.maxZoom;
    i32(119, (int32_t)lround((run.west + run.east) * 0.5e7));
    i32(123, (int32_t)lround((run.south + run.north) * 0.5e7));
    return run.out->seek(0) && run.out->write(h, sizeof(h)) == (int32_t)sizeof(h);
}

bool saveRegion(bool partDone)
{
    std::vector<Installed> list = readList();
    Installed *r = findIn(list, run.source, run.area);
    if (!r) {
        list.emplace_back();
        r = &list.back();
        r->source = run.source;
        r->area = run.area;
    }
    r->name = run.name;
    r->version = run.version;
    r->west = run.west, r->south = run.south, r->east = run.east, r->north = run.north;
    if (run.source == "openfreemap") {
        if (partDone) {
            if (std::find(r->paths.begin(), r->paths.end(), run.partPath) == r->paths.end())
                r->paths.push_back(run.partPath);
            r->nextTile = run.jobs[0].last;
            r->tiles = run.areaTiles;
        }
    } else {
        std::vector<std::string> paths = run.paths, sums = run.sums;
        // not all here yet: the older files of the area stay its own until the new ones take their place
        if (run.paths.size() < run.files)
            for (size_t i = 0; i < r->paths.size() && i < r->sha256.size(); i++)
                if (std::find(paths.begin(), paths.end(), r->paths[i]) == paths.end()) {
                    paths.push_back(r->paths[i]);
                    sums.push_back(r->sha256[i]);
                }
        r->paths = paths;
        r->sha256 = sums;
        r->nextTile = (uint32_t)run.paths.size();
        r->tiles = run.files;
        r->kinds = run.kinds;
    }
    r->bytes = 0;
    for (const std::string &p : r->paths) {
        auto f = store->open(p.c_str(), OpenMode::Read);
        if (f)
            r->bytes += f->size();
    }
    return writeList(list);
}

// freed: what goes from the card before the download begins
bool enoughRoom(uint64_t bytes, std::string &error, uint64_t freed = 0)
{
    StorageInfo info;
    if (store && store->info(info) && info.statsValid && info.free && info.free + freed < bytes + bytes / 20 + 1000000) {
        char text[96];
        snprintf(text, sizeof(text), "Not enough space on the SD card: %.0f MB needed, %.0f MB free", bytes / 1e6, info.free / 1e6);
        error = text;
        return false;
    }
    return true;
}

// where OpenFreeMap's tiles are, as the card has it
bool tilesAt(std::string &tileUrl, std::string &version)
{
    std::string lines;
    std::vector<std::string> f;
    size_t at = 0;
    if (!readLines(c_tiles, lines) || !nextLine(lines, at, f) || f.size() < 3 || f[0] != "T")
        return unusable(c_tiles);
    tileUrl = f[1], version = f[2];
    return !tileUrl.empty();
}

// fetched here and now, for the map's own tiles, which have a task of their own
bool ofmTemplate(std::string &tileUrl, std::string &error)
{
    Get get;
    std::string text, lines;
    if (!get.text(c_ofmTileJson, text, 64 * 1024, error)) {
        error = said(error);
        return false;
    }
    std::vector<std::string> f;
    size_t at = 0;
    if (!listLines(c_tiles, text, lines, error) || !nextLine(lines, at, f) || f.size() < 3)
        return false;
    tileUrl = f[1];
    return true;
}

// an area's code and bounds come out of a list: the code becomes a file's name (and has to fit it), the bounds
// a count of tiles
bool partUsable(const std::string &area, const std::string &name, double west, double south, double east, double north,
                std::string &error)
{
    if (plainName(area) && area.size() <= 30 && west >= -180 && west < east && east <= 180 && south >= -90 && south < north &&
        north <= 90)
        return true;
    error = name + ": invalid region data";
    return false;
}

bool startPart(const std::string &area, const std::string &name, double west, double south, double east, double north,
               uint32_t first, std::string &error)
{
    if (run.active) {
        error = "A download is already in progress";
        return false;
    }
    if (!partUsable(area, name, west, south, east, north, error))
        return false;
    std::string tileUrl, version;
    if (!tilesAt(tileUrl, version)) {
        error = "Invalid response from OpenFreeMap";
        return false;
    }
    if (!enoughRoom(c_partBytes, error))
        return false;
    const TileRanges ranges(west, south, east, north, area.compare(0, strlen(c_aroundCode), c_aroundCode) == 0);
    if (first >= ranges.count()) {
        error = "This map is already complete";
        return false;
    }
    run = Run();
    run.active = true;
    run.source = "openfreemap";
    run.area = area, run.name = name, run.version = version;
    run.west = west, run.south = south, run.east = east, run.north = north;
    Job job;
    job.tileUrl = tileUrl;
    job.first = first;
    job.last = std::min(ranges.count(), first + c_partTiles);
    run.jobs.push_back(job);
    run.areaTiles = ranges.count();
    run.tile = first;
    char file[64];
    // a part that ended early, at its most bytes, makes the next begin within the same count of tiles: that one is
    // named by its tile, or it would take the place of the part before it
    if (first % c_partTiles == 0)
        snprintf(file, sizeof(file), "/maps/openfreemap/%s-%04u.pmtiles", area.c_str(), (unsigned)(first / c_partTiles + 1));
    else
        snprintf(file, sizeof(file), "/maps/openfreemap/%s-t%06u.pmtiles", area.c_str(), (unsigned)first);
    run.partPath = file;
    store->mkdir("/maps");
    store->mkdir("/maps/openfreemap");
    run.out = store->open((run.partPath + ".part").c_str(), OpenMode::Write);
    if (!run.out) {
        run.active = false;
        error = "Cannot write to the SD card";
        return false;
    }
    uint8_t blank[pmtiles::HEADER_BYTES] = {};
    run.out->write(blank, sizeof(blank));
    run.total = job.last - first;
    run.kept = first % c_partTiles; // of a part that ended early
    run.done = 0;
    return true;
}

bool isAround(const std::string &area)
{
    return area.compare(0, strlen(c_aroundCode), c_aroundCode) == 0;
}

// one tile of the part; false when the part is over
bool stepTile(void)
{
    Job &job = run.jobs[0];
    if (waiting())
        return true;
    if (!run.out) { // the card is back
        if (!openAt(run.partPath + ".part", pmtiles::HEADER_BYTES + run.dataBytes)) {
            const uint8_t blank[pmtiles::HEADER_BYTES] = {};
            run.entries.clear();
            run.dataBytes = run.safeBytes = 0;
            run.safeEntries = 0;
            run.tile = run.safeTile = job.first;
            run.done = 0;
            run.out = store->open((run.partPath + ".part").c_str(), OpenMode::Write);
            if (!run.out || run.out->write(blank, sizeof(blank)) != (int32_t)sizeof(blank)) {
                if (cardFailed())
                    return true;
                fail("the SD card is full or not responding");
                return false;
            }
        }
    }
    // no connection for a long while: the part ends with the tiles it has, and the next one continues there
    const bool early = run.tries > c_tries;
    if (run.tile >= job.last || run.dataBytes >= c_partBytes || early) {
        // done: the part ends here, the next begins where it stopped
        const uint32_t lastTile = job.last;
        job.last = run.tile;
        if (!closePart()) {
            job.last = lastTile;
            if (!early && cardFailed())
                return true;
            fail("could not write to the SD card");
            return false;
        }
        run.out.reset();
        if (!store->rename((run.partPath + ".part").c_str(), run.partPath.c_str()) || !saveRegion(true)) {
            fail("could not write to the SD card");
            return false;
        }
        const bool all = job.last >= run.areaTiles;
        char text[160];
        const unsigned parts = (run.areaTiles + c_partTiles - 1) / c_partTiles;
        if (early)
            snprintf(text, sizeof(text), "%.40s: %.60s. Select Continue to resume", run.name.c_str(), run.trouble.c_str());
        else if (all)
            snprintf(text, sizeof(text), "%s: OpenFreeMap map complete", run.name.c_str());
        else
            snprintf(text, sizeof(text), "%s: OpenFreeMap part %u of about %u done", run.name.c_str(),
                     (unsigned)((job.last + c_partTiles - 1) / c_partTiles), parts);
        finish(text);
        return false;
    }
    uint8_t z;
    uint32_t x, y;
    if (!run.ranges)
        run.ranges.reset(new TileRanges(run.west, run.south, run.east, run.north, isAround(run.area)));
    run.ranges->tile(run.tile, z, x, y);
    NetAnswer answer;
    const auto askFor = [&job, &z, &x, &y]() {
        NetJob next;
        next.what = NetJob::Tile;
        next.url = expand(job.tileUrl, z, x, y);
        next.most = 4u * 1024 * 1024;
        run.asked_.ask(std::move(next));
    };
    if (!run.asked_.id) {
        askFor();
        return true;
    }
    if (!run.asked_.take(answer))
        return true; // on its way
    std::string &error = answer.error, &tile = answer.text;
    if (!answer.ok) {
        // tiles of empty sea and the like are not there: that is no failure
        if (error == "Answer 204" || error == "Answer 404") {
            run.tile++;
            run.done++;
            return true;
        }
        if (again(error))
            return true;
        if (!run.entries.empty()) {
            run.tries = c_tries + 1; // the part ends here, see above
            run.wait = 0;
            run.trouble = said(error);
            return true;
        }
        fail("tile " + std::to_string(z) + "/" + std::to_string(x) + "/" + std::to_string(y) + ": " + said(error));
        return false;
    }
    if (!tile.empty()) {
        const bool gz = tile.size() > 2 && (uint8_t)tile[0] == 0x1f && (uint8_t)tile[1] == 0x8b;
        if (run.entries.empty())
            run.gzipped = gz;
        if (gz != run.gzipped) {
            fail("inconsistent tile compression");
            return false;
        }
        if (run.out->write(tile.data(), (uint32_t)tile.size()) != (int32_t)tile.size()) {
            if (cardFailed())
                return true;
            fail("the SD card is full or not responding");
            return false;
        }
        run.entries.push_back({pmtiles::zxy_to_tileid(z, x, y), run.dataBytes, (uint32_t)tile.size()});
        run.dataBytes += tile.size();
        run.minZoom = std::min(run.minZoom, z);
        run.maxZoom = std::max(run.maxZoom, z);
    }
    run.trouble.clear();
    run.tile++;
    run.done++;
    if (run.tile % 100 == 0) {
        if (!keepSafe(run.partPath + ".part")) {
            if (cardFailed())
                return true;
            fail("the SD card is full or not responding");
            return false;
        }
        run.safeEntries = run.entries.size();
        run.safeBytes = run.dataBytes;
        run.safeTile = run.tile;
    }
    if (run.tile < job.last && run.dataBytes < c_partBytes) {
        run.ranges->tile(run.tile, z, x, y);
        askFor(); // one at a time, as OpenFreeMap asks for, but no pause between them
    }
    return true;
}

// a piece of a Contournado file
bool stepFile(uint32_t budgetMs)
{
    Job &job = run.jobs[run.job];
    if (!run.started) {
        if (waiting())
            return true;
        std::string error;
        if (!run.out) {
            const std::string part = job.path + ".part";
            run.written = 0;
            if (half.path == job.path && half.sha256 == job.sha256 && half.written <= job.bytes) {
                if (half.written && openAt(part, half.written)) {
                    run.sha = half.sha;
                    run.written = half.written;
                    run.done += run.written;
                    run.triedAt = run.done;
                    half = Half();
                }
            }
            if (!run.out) {
                dropHalf();
                const size_t slash = job.path.rfind('/');
                store->mkdir("/maps");
                store->mkdir(job.path.substr(0, slash).c_str());
                run.out = store->open(part.c_str(), OpenMode::Write);
                run.sha.reset();
            }
            if (!run.out) {
                if (cardFailed())
                    return true;
                fail("cannot write to the SD card");
                return false;
            }
            run.safeBytes = run.written;
            run.safeSha = run.sha;
        }
        bool ok = true;
        if (run.written < job.bytes) {
            if (!run.asked_.id) {
                NetJob next;
                next.what = NetJob::Line;
                next.url = job.url;
                next.most = job.bytes - run.written, next.from = run.written;
                run.asked_.ask(std::move(next));
                return true;
            }
            NetAnswer answer;
            if (!run.asked_.take(answer))
                return true; // being made
            ok = answer.ok;
            error = answer.error;
            line = std::move(answer.line);
        }
        if (!ok) {
            const bool whole = run.written && (error == "Answer 416" || error == "Answer 200");
            if (again(error)) {
                if (whole) { // a server that does not give the rest of a file: all of it, then
                    run.out.reset();
                    run.done -= std::min(run.done, run.written);
                    run.triedAt = run.done;
                    run.written = 0;
                }
                return true;
            }
            fail(said(error), !whole);
            return false;
        }
        run.started = true;
    }
    buffer.resize(16 * 1024);
    const uint32_t start = lv_tick_get();
    while (lv_tick_elaps(start) < budgetMs) {
        const int32_t n = line ? line->read(buffer.data(), (uint32_t)buffer.size()) : -1;
        if (n == 0)
            return true; // nothing yet
        if (n < 0) {
            // the end of the file
            line.reset();
            // no file goes in place without its size and checksum (startContournado takes none that has neither)
            if (run.written != job.bytes) {
                if (again("Connection lost"))
                    return true;
                fail(job.label + ": connection lost", true);
                return false;
            }
            run.out.reset();
            if (run.sha.hex() != job.sha256) {
                store->remove((job.path + ".part").c_str());
                fail(job.label + " failed the checksum verification");
                return false;
            }
            if (!store->rename((job.path + ".part").c_str(), job.path.c_str())) {
                fail(job.label + " could not be saved to the SD card");
                return false;
            }
            run.paths.push_back(job.path);
            run.sums.push_back(job.sha256);
            run.started = false;
            if (++run.job >= run.jobs.size()) {
                if (!saveRegion(false)) {
                    fail("the region list could not be saved");
                    return false;
                }
                // hillshade only where one came, ready-made or as elevation to shade from
                const uint8_t came = kindsOf(run.paths) & run.asked;
                current = Area();
                finish(run.name + (came == AllKinds ? ": contour lines and hillshade ready" : came == Hillshade ? ": hillshade ready" : ": contour lines ready"));
                return false;
            }
            // what is here is known as the area's, also when the rest comes another day
            if (!saveRegion(false))
                ILOG_WARN("map download: %s: the region list could not be saved", run.name.c_str());
            return true;
        }
        // more than the list says is not the file: it stops here and not when the card is full
        if (run.written + (uint64_t)n > job.bytes) {
            fail(job.label + " has an unexpected size");
            return false;
        }
        if (run.out->write(buffer.data(), (uint32_t)n) != n) {
            if (cardFailed())
                return true;
            fail("the SD card is full or not responding");
            return false;
        }
        run.sha.update(buffer.data(), (size_t)n);
        run.written += (uint64_t)n;
        run.trouble.clear();
        const uint64_t before = run.done;
        run.done += (uint64_t)n;
        if (run.written - run.safeBytes >= c_safeEvery) {
            if (!keepSafe(job.path + ".part")) {
                if (cardFailed())
                    return true;
                fail("the SD card is full or not responding");
                return false;
            }
            run.safeBytes = run.written;
            run.safeSha = run.sha;
        }
        if (run.total && before * 20 / run.total != run.done * 20 / run.total)
            ILOG_INFO("map download: %s, %s, %u%% of %u MB", run.name.c_str(), job.label.c_str(), (unsigned)((run.kept + run.done) * 100 / (run.kept + run.total)),
                      (unsigned)((run.kept + run.total) >> 20));
    }
    return true;
}
} // namespace

// -------- what the view calls --------

uint64_t Area::mapBytes(uint8_t kinds) const
{
    uint64_t sum = 0;
    for (const File &f : files)
        if (kindOf(f.name) & kinds)
            sum += f.bytes;
    return sum;
}

void setStorage(IStorage *storage)
{
    store = storage;
}

std::string hillshadeList(const std::string &area)
{
    return area + "-hillshade";
}

bool countries(std::vector<Country> &out)
{
    out.clear();
    std::string lines;
    std::vector<std::string> f;
    size_t at = 0;
    if (!readLines(c_countries, lines))
        return unusable(c_countries);
    while (nextLine(lines, at, f))
        if (f.size() >= 4 && f[0] == "C")
            out.push_back({f[1], f[2], f[3]});
    return !out.empty() || unusable(c_countries);
}

bool areas(const std::string &country, std::vector<Area> &out)
{
    out.clear();
    std::string lines;
    std::vector<std::string> f;
    size_t at = 0;
    if (!plainName(country))
        return false;
    if (!readLines(country, lines))
        return unusable(country);
    const bool current = young(country, c_day);
    while (nextLine(lines, at, f)) {
        File file;
        if (f.size() >= 8 && f[0] == "A") {
            out.emplace_back();
            Area &a = out.back();
            a.code = f[1], a.name = f[2], a.made = f[3];
            a.west = latLon(atof(f[4].c_str()), 180), a.south = latLon(atof(f[5].c_str()), 90);
            a.east = latLon(atof(f[6].c_str()), 180), a.north = latLon(atof(f[7].c_str()), 90);
            a.current = current;
        } else if (!out.empty() && fileOf(f, file)) {
            out.back().files.push_back(std::move(file));
        }
    }
    std::sort(out.begin(), out.end(), [](const Area &a, const Area &b) { return a.name < b.name; });
    return !out.empty() || unusable(country);
}

bool hillshade(Area &area)
{
    if (area.shadeAsked)
        return true;
    std::string lines;
    std::vector<std::string> f;
    size_t at = 0;
    if (!plainName(area.code))
        return false;
    if (!readLines(hillshadeList(area.code), lines))
        return unusable(hillshadeList(area.code));
    area.shadeAsked = true;
    area.current = area.current && young(hillshadeList(area.code), c_day);
    while (nextLine(lines, at, f)) {
        File file;
        if (fileOf(f, file))
            area.files.push_back(std::move(file));
    }
    return true;
}

bool fetching(const std::string &list)
{
    const auto it = lists.find(list);
    return it != lists.end() && it->second.asked.id;
}

namespace
{
// where a list comes from; empty: from nowhere
std::string addressOf(const std::string &list)
{
    if (list == c_countries)
        return c_catalog;
    if (list == c_tiles)
        return c_ofmTileJson;
    if (!plainName(list) || list.size() > 45)
        return "";
    if (endsWith(list, "-hillshade")) {
        // the country is the start of the code (us-vt)
        const std::string area = list.substr(0, list.rfind('-')), country = area.substr(0, area.find('-'));
        char url[200];
        snprintf(url, sizeof(url), c_hillshadeList, country.c_str(), area.c_str());
        return url;
    }
    std::vector<Country> all;
    countries(all);
    for (const Country &c : all)
        if (c.code == list)
            return c.catalog;
    return "";
}
} // namespace

bool refresh(const std::string &list, uint32_t age)
{
    takeLists();
    if (!store || fetching(list) || young(list, age))
        return false;
    NetJob job;
    job.name = list;
    job.url = addressOf(list);
    if (job.url.empty())
        return false;
    suspend(); // the memory holds one secure connection, not two; the download goes on after this
    lists[list].asked.ask(std::move(job));
    return fetching(list);
}

bool takeNews(News &out)
{
    takeLists();
    if (news.empty())
        return false;
    out = news.front();
    news.erase(news.begin());
    return true;
}

bool quiet(void)
{
    suspend();
    for (auto &l : lists)
        l.second.asked.forget();
    net.rest(true);
    net.hangUp();
    return net.idle();
}

void wake(void)
{
    net.rest(false);
}

bool netBusy(void)
{
    takeLists();
    return net.busy();
}

namespace
{
// the bounds in the header of an archive, and how many tiles it says it has; false: it is none
bool headerOf(const std::string &path, Installed &region, uint32_t &tiles)
{
    uint8_t h[pmtiles::HEADER_BYTES];
    auto file = store->open(path.c_str(), OpenMode::Read);
    if (!file || file->read(h, sizeof(h)) != (int32_t)sizeof(h) || memcmp(h, "PMTiles", 7) != 0)
        return false;
    auto coordinate = [&h](int at) { return (int32_t)(h[at] | h[at + 1] << 8 | h[at + 2] << 16 | (uint32_t)h[at + 3] << 24) * 1e-7; };
    region.west = coordinate(102), region.south = coordinate(106), region.east = coordinate(110), region.north = coordinate(114);
    tiles = h[72] | h[73] << 8 | h[74] << 16 | (uint32_t)h[75] << 24;
    std::string error;
    return partUsable(region.area, region.area, region.west, region.south, region.east, region.north, error);
}

// the last tiles of a part are there: it was not ended early. (Some may be missing: of the sea there are none)
bool endsWhole(const std::string &path, const TileRanges &ranges, uint32_t first, uint32_t end)
{
    auto file = store->open(path.c_str(), OpenMode::Read);
    IFile *raw = file.get();
    MvtArchive archive;
    if (!raw || !archive.open([raw](uint64_t offset, void *buffer, uint32_t length) { return raw->readAt(offset, buffer, length); }))
        return false;
    std::vector<uint8_t> bytes;
    for (uint32_t i = end; i > first && end - i < 40; i--) {
        uint8_t z;
        uint32_t x, y;
        ranges.tile(i - 1, z, x, y);
        if (archive.tile(z, x, y, bytes))
            return true;
    }
    return false;
}

/**
 * Maps on the card that the list does not have: it was lost, or written by a version that wrote it wrong. A file gets
 * its name only once it is whole, and the names say what they are. Without this a map that is here would be offered
 * again. True: some were added.
 */
bool recognize(std::vector<Installed> &list)
{
    std::vector<std::string> names[4];
    static const char *const folders[] = {"/maps/contours/", "/maps/elevation/", "/maps/hillshade/", "/maps/openfreemap/"};
    static const char *const ends[] = {"-contours.pmtiles", "-elevation.pmtiles", "-hillshade.pmtiles", ".pmtiles"};
    for (int k = 0; k < 4; k++) {
        const std::string folder(folders[k], strlen(folders[k]) - 1);
        store->list(folder.c_str(), [&](const char *name, bool isDir) {
            const std::string path = folders[k] + std::string(name);
            const bool known = std::any_of(list.begin(), list.end(), [&path](const Installed &r) {
                return std::find(r.paths.begin(), r.paths.end(), path) != r.paths.end();
            });
            if (!isDir && !known && plainName(name) && endsWith(name, ends[k]) && names[k].size() < 400)
                names[k].push_back(name);
        });
        std::sort(names[k].begin(), names[k].end());
    }
    const size_t before = list.size();
    auto sizeOf = [](const std::string &path) {
        auto file = store->open(path.c_str(), OpenMode::Read);
        return file ? file->size() : (uint64_t)0;
    };
    // Contournado's, by the contour lines or the elevation, one of which every download of an area brings first:
    // "us-vt-contours", "us-vt-elevation", then "us-vt-1-hillshade" or "ca-ab-north-2-4a-hillshade"
    std::vector<std::pair<int, std::string>> firsts;
    for (int k = 0; k < 2; k++)
        for (const std::string &name : names[k])
            firsts.push_back({k, name});
    for (const auto &[k, name] : firsts) {
        Installed one;
        one.source = "contournado";
        one.area = name.substr(0, name.size() - strlen(ends[k]));
        uint32_t tiles;
        if (one.area.size() < 4 || one.area[2] != '-' || findIn(list, one.source, one.area) || !headerOf(folders[k] + name, one, tiles))
            continue;
        for (const char c : one.area) // the name is in Contournado's list only: until that is read
            one.name += (char)(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
        one.paths.push_back(folders[k] + name);
        const std::string elevation = one.area + ends[1];
        if (k == 0 && std::find(names[1].begin(), names[1].end(), elevation) != names[1].end())
            one.paths.push_back(folders[1] + elevation);
        bool shaded = false;
        for (const std::string &piece : names[2]) {
            if (piece.compare(0, one.area.size(), one.area) != 0)
                continue;
            const std::string middle = piece.substr(one.area.size(), piece.size() - one.area.size() - std::min(piece.size() - one.area.size(), strlen(ends[2])));
            // a number, or one with a letter where a piece was cut once more: "-3", "-4a"
            const size_t digits = middle.find_first_not_of("0123456789", 1);
            const bool cut = middle.size() > 1 && middle[0] == '-' && digits != 1 &&
                             (digits == std::string::npos || (digits + 1 == middle.size() && middle[digits] >= 'a' && middle[digits] <= 'z'));
            if (middle.empty() || cut) {
                one.paths.push_back(folders[2] + piece);
                shaded = true;
            }
        }
        // no checksums: "Update" compares the sizes and puts them in
        one.sha256.resize(one.paths.size());
        for (const std::string &path : one.paths)
            one.bytes += sizeOf(path);
        one.nextTile = (uint32_t)one.paths.size();
        one.kinds = kindsOf(one.paths);
        // elevation without hillshade: it was cut off, or there is none: "Continue" asks. Contour lines alone are a choice
        one.tiles = one.nextTile + (shaded || one.kinds == Contours ? 0 : 1);
        list.push_back(std::move(one));
    }
    // OpenFreeMap's of the places around the device: "here-442n0724w-0001", or "-t002345" for a part that began at that tile
    for (const std::string &name : names[3]) {
        const std::string whole = name.substr(0, name.size() - strlen(ends[3]));
        const size_t dash = whole.rfind('-');
        if (!isAround(name) || dash == std::string::npos || dash <= strlen(c_aroundCode))
            continue;
        const bool byTile = whole[dash + 1] == 't';
        const uint32_t number = (uint32_t)strtoul(whole.c_str() + dash + 1 + byTile, nullptr, 10);
        if (!byTile && !number)
            continue;
        const uint32_t first = byTile ? number : (number - 1) * c_partTiles;
        const std::string path = folders[3] + name;
        Installed read;
        read.source = "openfreemap";
        read.area = whole.substr(0, dash);
        uint32_t tiles = 0;
        if (!headerOf(path, read, tiles))
            continue;
        Installed *r = findIn(list, read.source, read.area);
        if (r && (size_t)(r - list.data()) < before)
            continue; // the list has it: this file is of an older map
        if (!r) {
            char text[48];
            snprintf(text, sizeof(text), "%s%.1f, %.1f", c_aroundName, (read.south + read.north) / 2, (read.west + read.east) / 2);
            read.name = text;
            list.push_back(read);
            r = &list.back();
        }
        r->paths.push_back(path);
        r->bytes += sizeOf(path);
        const TileRanges ranges(read.west, read.south, read.east, read.north, true);
        const uint32_t end = std::min(ranges.count(), first + c_partTiles);
        r->tiles = ranges.count();
        if (first < end) // one that ended early goes on where its tiles do
            r->nextTile = std::max(r->nextTile, endsWhole(path, ranges, first, end) ? end : std::min(end, first + tiles));
    }
    return list.size() > before;
}
} // namespace

std::vector<Installed> installed(void)
{
    std::vector<Installed> list = readList();
    // not while a download writes: its files get into the list one by one
    if (store && !run.active && recognize(list)) {
        ILOG_INFO("the list of map regions: %u on the card", (unsigned)list.size());
        writeList(list);
    }
    return list;
}

bool startContournado(const Area &area, std::string &error)
{
    if (run.active) {
        error = "A download is already in progress";
        return false;
    }
    run = Run();
    run.source = "contournado";
    run.area = area.code, run.name = area.name, run.version = area.made;
    run.west = area.west, run.south = area.south, run.east = area.east, run.north = area.north;
    // what an earlier download of the area brought and is still on the card, unchanged, is not fetched again
    std::vector<Installed> list = readList();
    const Installed *had = findIn(list, "contournado", area.code);
    bool any = false, found = false;
    uint32_t missing = had ? had->tiles - std::min(had->nextTile, had->tiles) : 0; // of the area, as it was asked for before
    for (const File &f : area.files) {
        const uint8_t kind = kindOf(f.name);
        if (!(kind & area.kinds))
            continue;
        const bool contours = kind == Contours, elevation = endsWith(f.name, "-elevation.pmtiles");
        // the name becomes a file on the card, and the size and checksum are all that says the file is the
        // one meant: a list that is wrong in any of them is not followed
        Job job;
        job.sha256 = f.sha256;
        if (!plainName(f.name) || f.bytes == 0 || f.bytes > c_mostFileBytes || !checksum(job.sha256)) {
            error = area.name + ": invalid file information from Contournado";
            return false;
        }
        any = true;
        job.url = f.url;
        job.bytes = f.bytes;
        job.path = std::string(contours ? "/maps/contours/" : elevation ? "/maps/elevation/" : "/maps/hillshade/") + f.name;
        job.label = contours ? "contour lines" : elevation ? "elevation" : "hillshade";
        bool here = had && std::find(had->sha256.begin(), had->sha256.end(), job.sha256) != had->sha256.end() && store->exists(job.path.c_str());
        size_t at = 0;
        while (had && at < had->paths.size() && had->paths[at] != job.path)
            at++;
        if (!here && (!had || at >= had->sha256.size() || had->sha256[at].empty())) {
            // not in the list (or without its checksum, see recognize), yet on the card in its full size: a file gets
            // its name only after its checksum was right, so it is whole, and only the list was lost
            auto file = store->exists(job.path.c_str()) ? store->open(job.path.c_str(), OpenMode::Read) : nullptr;
            here = file && file->size() == job.bytes;
            found = found || here;
        }
        if (missing && at >= had->paths.size() && (kind & had->kinds))
            missing--;
        if (here) {
            run.paths.push_back(job.path);
            run.sums.push_back(job.sha256);
            run.kept += f.bytes;
            continue;
        }
        run.jobs.push_back(job);
        run.total += f.bytes;
    }
    if (!any) {
        error = "No Contournado maps available for " + area.name;
        return false;
    }
    // what the card has of the area beside this stays the area's; what was asked for once and never came does not count
    run.asked = run.kinds = area.kinds;
    uint32_t others = 0;
    for (size_t i = 0; had && i < had->paths.size(); i++)
        if (const uint8_t kind = kindOf(had->paths[i]) & ~area.kinds) {
            run.kinds |= kind;
            run.paths.push_back(had->paths[i]);
            run.sums.push_back(i < had->sha256.size() ? had->sha256[i] : "");
            others++;
        }
    run.files = (uint32_t)(run.paths.size() + run.jobs.size()) + (others ? missing : 0);
    if (found) {
        ILOG_INFO("map download: %s: %u of %u files are on the card already", area.name.c_str(), (unsigned)run.paths.size(), (unsigned)run.files);
        if (!saveRegion(false))
            ILOG_WARN("map download: %s: the region list could not be saved", area.name.c_str());
    }
    if (run.jobs.empty()) {
        if (found)
            lastMessage = area.name + ": found on the SD card";
        else if (had && (had->kinds != run.kinds || had->nextTile != run.paths.size() || had->tiles != run.files))
            saveRegion(false); // all of what is wanted now is here
        error = area.name + c_upToDate;
        return false;
    }
    // what is there of the file that was cut off needs no room again
    uint64_t there = 0;
    for (const Job &job : run.jobs)
        if (half.path == job.path && half.sha256 == job.sha256)
            there = half.written;
    if (!enoughRoom(run.total - std::min(there, run.total), error))
        return false;
    run.active = true;
    current = area;
    return true;
}

void enqueue(const Area &area)
{
    for (Area &a : queue)
        if (a.code == area.code) {
            a.kinds |= area.kinds;
            return;
        }
    if (queue.empty())
        queueHeld = false;
    queue.push_back(area);
}

namespace
{
enum class Ready : uint8_t { Wait, Yes, No };

// a list that is needed: fetched, and again after a failure, with growing pauses, so many times
Ready need(const std::string &name, uint32_t age, uint8_t most, std::string &why)
{
    takeLists();
    if (fetching(name))
        return Ready::Wait;
    if (young(name, age))
        return Ready::Yes;
    ListState &s = lists[name];
    if (s.tries >= most) {
        s.tries = 0;
        why = s.error;
        return Ready::No;
    }
    if (s.tries && lv_tick_elaps(s.at) < std::min<uint32_t>(c_longWait, 1000u << std::min<uint8_t>(s.tries, 6)))
        return Ready::Wait;
    if (addressOf(name).empty()) {
        why = "Not found on the server";
        return Ready::No;
    }
    refresh(name, age);
    return Ready::Wait;
}

// an area as Contournado has it now, with its hillshade when that is wanted
Ready look(const std::string &code, uint8_t kinds, uint32_t age, uint8_t most, Area &out, std::string &why)
{
    const std::string country = code.substr(0, code.find('-'));
    std::vector<Country> all;
    Ready r = Ready::Yes;
    if (!young(country, age) && !fetching(country) && !countries(all))
        r = need(c_countries, age, most, why); // it has the address of the other
    if (r == Ready::Yes)
        r = need(country, age, most, why);
    if (r != Ready::Yes)
        return r;
    const bool shade = kinds & Hillshade;
    if (shade) {
        r = need(hillshadeList(code), age, most, why);
        if (r == Ready::No)
            why = "the hillshade list is not available"; // without it the hillshade would be missing and nobody told
        if (r != Ready::Yes)
            return r;
    }
    std::vector<Area> list;
    areas(country, list);
    for (Area &a : list) {
        if (a.code != code)
            continue;
        if (shade)
            hillshade(a);
        out = std::move(a);
        out.kinds = kinds;
        return Ready::Yes;
    }
    why = "no longer available from Contournado";
    return Ready::No;
}

// what was asked for and waits for a list
struct Pending {
    enum What : uint8_t { None, Part, Update } what = None;
    Installed region;
    uint8_t add = 0;
} pending;
bool lookingUp = false; // for the first of the queue
constexpr uint32_t c_fresh = 10 * 60 * 1000; // ms, for Update: lists older than this are asked for again
constexpr uint8_t c_askTries = 2;            // with somebody waiting for the answer

// Contournado: the area's files as they are now; those that changed come again
void updateNow(const Installed &region, const Area &a)
{
    bool changed = false;
    for (const File &f : a.files)
        if ((kindOf(f.name) & a.kinds) && std::find(region.sha256.begin(), region.sha256.end(), f.sha256) == region.sha256.end())
            changed = true;
    const std::string none = a.name + ": no updates available. Contournado maps change only rarely";
    std::string error;
    if (!changed && region.complete())
        lastMessage = none;
    else if (!startContournado(a, error))
        lastMessage = error == a.name + c_upToDate ? none : error; // all here already, only the list did not have their checksums
}

// OpenFreeMap: a part, or for Update a newer map, which starts over
void partNow(Installed region, bool updating)
{
    std::string error, tileUrl, version;
    if (updating && tilesAt(tileUrl, version)) {
        if (version == region.version && region.complete()) {
            lastMessage = region.name + ": no updates available";
            return;
        }
        if (version != region.version) {
            // a newer map: its parts come again from the first, each started by the user. The old one goes
            // only when the new one can begin: room once the old is gone
            if (!partUsable(region.area, region.name, region.west, region.south, region.east, region.north, error) ||
                !enoughRoom(c_partBytes, error, region.bytes)) {
                lastMessage = error;
                return;
            }
            remove(region);
            region.nextTile = 0;
        }
    }
    if (!startPart(region.area, region.name, region.west, region.south, region.east, region.north, region.nextTile, error))
        lastMessage = error;
}

void servePending(void)
{
    std::string why;
    Area area;
    const bool tiles = pending.region.source == "openfreemap";
    const Ready r = tiles ? need(c_tiles, pending.what == Pending::Update ? c_fresh : c_day, c_askTries, why)
                          : look(pending.region.area, pending.add ? pending.add : pending.region.kinds, c_fresh, c_askTries, area, why);
    if (r == Ready::Wait)
        return;
    const Pending now = pending;
    pending = Pending();
    if (r == Ready::No)
        lastMessage = now.region.name + ": " + why;
    else if (tiles)
        partNow(now.region, now.what == Pending::Update);
    else
        updateNow(now.region, area);
}

bool ask(Pending::What what, const Installed &region, uint8_t add, std::string &error)
{
    if (run.active || pending.what) {
        error = "A download is already in progress";
        return false;
    }
    pending.what = what;
    pending.region = region;
    pending.add = add;
    // what failed before is asked for anew
    for (auto &l : lists)
        l.second.tries = 0;
    return true;
}
} // namespace

bool startNext(std::string &error)
{
    error.clear();
    lookingUp = false;
    if (run.active || pending.what || queue.empty())
        return false;
    Area area = queue.front();
    // its lists may be old ones from the card: with the checksums of then, a file that changed would come for nothing
    if (!area.current || area.files.empty() || (!area.shadeAsked && (area.kinds & Hillshade))) {
        const Ready r = look(queue.front().code, queue.front().kinds, c_day, c_tries, area, error);
        lookingUp = r == Ready::Wait;
        if (r == Ready::No) {
            error = queue.front().name + ": " + error;
            queueHeld = true;
        }
        if (r != Ready::Yes)
            return false;
    }
    queue.erase(queue.begin());
    if (startContournado(area, error))
        return true;
    if (error == area.name + c_upToDate) {
        error.clear(); // nothing to fetch: on with the next
    } else {
        queue.insert(queue.begin(), area);
        queueHeld = true;
    }
    return false;
}

void goOn(void)
{
    queueHeld = false;
}

void dropWaiting(void)
{
    queue.clear();
    queueHeld = lookingUp = false;
    pending = Pending();
    if (store && !run.active)
        dropHalf();
}

uint32_t openFreeMapTiles(double west, double south, double east, double north)
{
    return TileRanges(west, south, east, north).count();
}

bool startOpenFreeMap(const Area &area, std::string &error)
{
    std::vector<Installed> list = readList();
    const Installed *had = findIn(list, "openfreemap", area.code);
    Installed region;
    region.source = "openfreemap";
    region.area = area.code, region.name = area.name;
    region.west = area.west, region.south = area.south, region.east = area.east, region.north = area.north;
    region.nextTile = had ? had->nextTile : 0;
    return nextOpenFreeMapPart(region, error);
}

Area around(double latitude, double longitude, double miles, const std::string &name)
{
    Area area;
    const double pi = 3.14159265358979323846, high = miles * 1.609344 / TileRanges::c_kmPerDegree;
    const double wide = high / std::max(0.01, cos(latitude * pi / 180));
    area.west = std::max(-180.0, longitude - wide), area.east = std::min(180.0, longitude + wide);
    area.south = std::max(-90.0, latitude - high), area.north = std::min(90.0, latitude + high);
    // to a tenth of a degree: asked for again a few miles on, it is the same map
    char code[32];
    snprintf(code, sizeof(code), "%s%03d%c%04d%c", c_aroundCode, (int)lround(fabs(latitude) * 10), latitude < 0 ? 's' : 'n', (int)lround(fabs(longitude) * 10),
             longitude < 0 ? 'w' : 'e');
    area.code = code;
    area.name = name;
    return area;
}

uint32_t aroundTiles(const Area &area)
{
    return TileRanges(area.west, area.south, area.east, area.north, true).count();
}

bool nextOpenFreeMapPart(const Installed &region, std::string &error)
{
    if (!partUsable(region.area, region.name, region.west, region.south, region.east, region.north, error) || !enoughRoom(c_partBytes, error))
        return false;
    if (region.nextTile >= TileRanges(region.west, region.south, region.east, region.north, isAround(region.area)).count()) {
        error = "This map is already complete";
        return false;
    }
    return ask(Pending::Part, region, 0, error);
}

bool update(const Installed &region, std::string &error, uint8_t add)
{
    return ask(Pending::Update, region, add, error);
}

static std::mutex tileLock;
static std::unique_ptr<Get> tileGet;

void closeTiles(void)
{
    // held while a tile is on its way: then the next call does it
    std::unique_lock<std::mutex> guard(tileLock, std::try_to_lock);
    if (guard.owns_lock())
        tileGet.reset();
}

bool fetchTo(IStorage &storage, const std::string &path, const std::string &url, size_t most, std::string &error, bool *gone)
{
    // kept from one call to the next: the tiles of a screen come over one connection, without a handshake each
    std::lock_guard<std::mutex> guard(tileLock);
    std::unique_ptr<Get> &kept = tileGet;
    if (!kept)
        kept.reset(new (std::nothrow) Get());
    if (!kept) {
        error = "Out of memory";
        return false;
    }
    std::unique_ptr<IFile> file;
    const bool ok = kept->each(url, most, error, [&](const char *data, size_t n) {
        if (!file)
            file = storage.open(path.c_str(), OpenMode::Write);
        if (file && file->write(data, (uint32_t)n) == (int32_t)n)
            return true;
        error = "The SD card is full or not responding";
        return false;
    });
    if (ok && !file)
        file = storage.open(path.c_str(), OpenMode::Write); // an empty answer is an empty file
    const bool there = file != nullptr;
    file.reset();
    if (!ok && there)
        storage.remove(path.c_str());
    const bool nothing = !ok && (error == "Answer 204" || error == "Answer 404");
    if (gone)
        *gone = nothing;
    if (!ok && !nothing)
        kept.reset(); // whatever was wrong with the connection, the next one is a new one
    return ok && there;
}

bool fetch(const std::string &url, std::string &out, size_t most, std::string &error, bool *gone)
{
    Get one;
    const bool ok = one.text(url, out, most, error);
    if (gone)
        *gone = !ok && (error == "Answer 204" || error == "Answer 404");
    return ok;
}

std::string expandTile(const std::string &tileUrl, uint8_t z, uint32_t x, uint32_t y)
{
    return expand(tileUrl, z, x, y);
}

bool openFreeMapTiles(std::string &tileUrl, std::string &error)
{
    static std::mutex lock;
    static std::string known;
    static uint32_t askedAt = 0;
    std::lock_guard<std::mutex> guard(lock);
    // asked again after a day: OpenFreeMap's planet changes weekly, old ones stay a while
    if (!known.empty() && lv_tick_elaps(askedAt) < 24u * 3600 * 1000) {
        tileUrl = known;
        return true;
    }
    if (!ofmTemplate(tileUrl, error))
        return false;
    known = tileUrl;
    askedAt = lv_tick_get();
    return true;
}

bool remove(const Installed &region)
{
    if (!store)
        return false;
    // the paths are read from the list on the card: only map files below /maps are deleted on its word
    for (const std::string &p : region.paths)
        if (p.compare(0, 6, "/maps/") == 0 && p.find("..") == std::string::npos && endsWith(p, ".pmtiles"))
            store->remove(p.c_str());
    std::vector<Installed> list = readList();
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const Installed &r) { return r.source == region.source && r.area == region.area; }),
               list.end());
    return writeList(list);
}

void cancel(void)
{
    current = Area(); // it does not come back by itself
    pending = Pending();
    if (run.active)
        fail("stopped");
}

void suspend(bool noWifi)
{
    if (!run.active)
        return;
    if (noWifi && run.trouble != c_noWifi) {
        run.trouble = c_noWifi;
        lastMessage = run.name + ": " + c_noWifi;
        ILOG_INFO("map download: %s", lastMessage.c_str());
    }
    // the file stays open and nothing of it is lost: the next step() asks for the rest
    hangUp();
    run.started = false;
    if (noWifi)
        run.wait = 0, run.tries = 0;
}

bool step(uint32_t budgetMs)
{
    if (!store)
        return false;
    if (!run.active && pending.what)
        servePending();
    if (!run.active)
        return false;
    if (run.noCard) {
        StorageInfo info;
        if (lv_tick_elaps(run.askedCard) < 2000)
            return true;
        run.askedCard = lv_tick_get();
        if (!store->info(info))
            return true;
        run.noCard = false;
        run.wait = 0;
    }
    if (run.source == "openfreemap")
        stepTile();
    else
        stepFile(budgetMs);
    return run.active;
}

Progress progress(void)
{
    Progress p;
    p.running = run.active;
    p.done = run.kept + run.done;
    p.total = run.kept + run.total;
    if (run.active)
        p.what = run.name + (run.source == "openfreemap" ? ": OpenFreeMap" : run.job < run.jobs.size() ? ": " + run.jobs[run.job].label : "");
    p.message = lastMessage;
    if (run.active)
        p.trouble = run.trouble;
    if (pending.what)
        p.preparing = pending.region.name;
    else if (lookingUp && !queue.empty())
        p.preparing = queue.front().name;
    p.waiting = queue.size();
    p.held = queueHeld;
    if (!queue.empty())
        p.next = queue.front().name;
    return p;
}

std::string takeMessage(void)
{
    std::string m;
    m.swap(lastMessage);
    return m;
}
} // namespace mapregions
