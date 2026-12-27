#include "graphics/map/MapRegions.h"
#include "graphics/map/TileRanges.h"
#include "graphics/map/TlsRoots.h"
#include "graphics/map/pmtiles.hpp"
#include "util/ILog.h"
#include "util/MemoryRoom.h"
#include "util/MiniJson.h"
#include "util/Sha256.h"
#include "lvgl.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>

#if defined(ARDUINO_ARCH_ESP32)
#include <HTTPClient.h>
#include <WiFi.h>
#include <new>
#elif defined(ARCH_PORTDUINO)
#include <curl/curl.h>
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
const char *const c_upToDate = ": the newest maps are on the card";
const char *const c_aroundCode = "here-"; // the code of an area that is a circle around where the device was

IStorage *store = nullptr;

// -------- one HTTP GET, read a piece at a time --------


class Get
{
  public:
    ~Get() { end(); }
    // most: the simulator gives up an answer longer than this (it holds the whole answer in memory)
    bool begin(const std::string &url, std::string &error, uint64_t most = UINT64_MAX)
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
        tls->clearError();
        tls->setHandshakeTimeout(20);
        http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
        http.setReuse(true);
        http.setTimeout(15000);
        if (!http.begin(*tls, String(url.c_str()))) {
            error = "Cannot reach " + url;
            return false;
        }
        http.setUserAgent(c_userAgent);
        static const char *wanted[] = {"Transfer-Encoding"};
        http.collectHeaders(wanted, 1);
        const int code = http.GET();
        if (code != HTTP_CODE_OK) {
            char why[96] = "";
            const int tlsError = code < 0 ? tls->lastError(why, sizeof(why)) : 0;
            if (tlsroots::certificateError(tlsError)) {
                ILOG_WARN("certificate check failed (%d %s)", tlsError, why);
                error = tlsroots::c_failed;
            } else {
                error = "Answer " + std::to_string(code);
            }
            http.end();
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
        const CURLcode result = curl_easy_perform(curl);
        long code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
        curl_easy_cleanup(curl);
        if (result != CURLE_OK || code != 200) {
            error = tooLong ? "Answer too long"
                    : result == CURLE_PEER_FAILED_VERIFICATION || result == CURLE_SSL_CACERT_BADFILE ? tlsroots::c_failed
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
        error = "No network here";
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
        if (at >= body.size())
            return -1;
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
        if (open)
            http.end();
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
                error = "Too slow";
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
                error = "Answer too long";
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
            error = "Cut off";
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
    uint32_t chunkLeft = 0;
#elif defined(ARCH_PORTDUINO)
    std::string body;
    size_t at = 0;
    uint64_t limit = UINT64_MAX;
    bool tooLong = false;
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
    if (!minijson::parse(text, root))
        return out;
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
        char numbers[200];
        snprintf(numbers, sizeof(numbers),
                 "\"bytes\": %llu, \"west\": %.5f, \"south\": %.5f, \"east\": %.5f, \"north\": %.5f, \"nextTile\": %u, \"tiles\": %u",
                 (unsigned long long)r.bytes, r.west, r.south, r.east, r.north, (unsigned)r.nextTile, (unsigned)r.tiles);
        text += "  {\"source\": " + quoted(r.source) + ", \"area\": " + quoted(r.area) + ", \"name\": " + quoted(r.name) +
                ", \"version\": " + quoted(r.version) + ", " + numbers + ", \"paths\": [";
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
    std::vector<std::string> paths, sums;
} run;
Get get; // the connection of the download under way
std::string lastMessage;
std::vector<Area> queue; // the areas still to come
Area current;            // the one under way, from Contournado
bool queueHeld = false;
std::vector<uint8_t> buffer;

void finish(const std::string &message)
{
    get.end();
    run.out.reset();
    run.active = false;
    run.jobs.clear();
    lastMessage = message;
    ILOG_INFO("map download: %s", message.c_str());
}

void fail(const std::string &why)
{
    // a file that was not finished is not left as one that looks whole
    if (!run.partPath.empty())
        store->remove((run.partPath + ".part").c_str());
    if (run.job < run.jobs.size() && !run.jobs[run.job].path.empty())
        store->remove((run.jobs[run.job].path + ".part").c_str());
    if (run.source == "contournado" && !current.code.empty()) {
        // again when the user says so (goOn), and what comes after it waits as well
        queue.insert(queue.begin(), current);
        current = Area();
        queueHeld = true;
    }
    finish(run.name + ": " + why);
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
        r->paths = run.paths;
        r->sha256 = run.sums;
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
        snprintf(text, sizeof(text), "Not enough room on the card: %.0f MB needed, %.0f MB free", bytes / 1e6, info.free / 1e6);
        error = text;
        return false;
    }
    return true;
}

bool ofmTemplate(std::string &tileUrl, std::string &version, std::string &error)
{
    Get get;
    std::string text;
    if (!get.text(c_ofmTileJson, text, 64 * 1024, error))
        return false;
    minijson::Value tj;
    if (!minijson::parse(text, tj) || tj["tiles"].size() == 0) {
        error = "OpenFreeMap's TileJSON was not understood";
        return false;
    }
    tileUrl = tj["tiles"].at(0).str();
    // ".../planet/20261214_190122_pt/{z}/{x}/{y}.pbf": the version is the folder before {z}
    const size_t z = tileUrl.find("/{z}");
    const size_t slash = z == std::string::npos ? std::string::npos : tileUrl.rfind('/', z - 1);
    version = slash == std::string::npos ? "" : tileUrl.substr(slash + 1, z - slash - 1);
    return !tileUrl.empty();
}

// an area's code and bounds come out of a list: the code becomes a file's name (and has to fit it), the bounds
// a count of tiles
bool partUsable(const std::string &area, const std::string &name, double west, double south, double east, double north,
                std::string &error)
{
    if (plainName(area) && area.size() <= 30 && west >= -180 && west < east && east <= 180 && south >= -90 && south < north &&
        north <= 90)
        return true;
    error = name + ": the list's code or bounds of this area cannot be used";
    return false;
}

bool startPart(const std::string &area, const std::string &name, double west, double south, double east, double north,
               uint32_t first, std::string &error)
{
    if (run.active) {
        error = "A download runs already";
        return false;
    }
    if (!partUsable(area, name, west, south, east, north, error))
        return false;
    std::string tileUrl, version;
    if (!ofmTemplate(tileUrl, version, error))
        return false;
    if (!enoughRoom(c_partBytes, error))
        return false;
    const TileRanges ranges(west, south, east, north, area.compare(0, strlen(c_aroundCode), c_aroundCode) == 0);
    if (first >= ranges.count()) {
        error = "This map is complete";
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
        error = "Cannot write to the card";
        return false;
    }
    uint8_t blank[pmtiles::HEADER_BYTES] = {};
    run.out->write(blank, sizeof(blank));
    run.total = job.last - first;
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
    if (run.tile >= job.last || run.dataBytes >= c_partBytes) {
        // done: the part ends here, the next begins where it stopped
        job.last = run.tile;
        if (!closePart()) {
            fail("the part could not be written");
            return false;
        }
        run.out.reset();
        if (!store->rename((run.partPath + ".part").c_str(), run.partPath.c_str()) || !saveRegion(true)) {
            fail("the part could not be written");
            return false;
        }
        const bool all = job.last >= run.areaTiles;
        char text[120];
        const unsigned parts = (run.areaTiles + c_partTiles - 1) / c_partTiles;
        if (all)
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
    std::string error, tile;
    if (!get.text(expand(job.tileUrl, z, x, y), tile, 4u * 1024 * 1024, error)) {
        // tiles of empty sea and the like are not there: that is no failure
        if (error == "Answer 204" || error == "Answer 404") {
            run.tile++;
            run.done++;
            return true;
        }
        fail("tile " + std::to_string(z) + "/" + std::to_string(x) + "/" + std::to_string(y) + ": " + error);
        return false;
    }
    if (!tile.empty()) {
        const bool gz = tile.size() > 2 && (uint8_t)tile[0] == 0x1f && (uint8_t)tile[1] == 0x8b;
        if (run.entries.empty())
            run.gzipped = gz;
        if (gz != run.gzipped) {
            fail("tiles came packed in two ways");
            return false;
        }
        if (run.out->write(tile.data(), (uint32_t)tile.size()) != (int32_t)tile.size()) {
            fail("the card is full or failed");
            return false;
        }
        run.entries.push_back({pmtiles::zxy_to_tileid(z, x, y), run.dataBytes, (uint32_t)tile.size()});
        run.dataBytes += tile.size();
        run.minZoom = std::min(run.minZoom, z);
        run.maxZoom = std::max(run.maxZoom, z);
    }
    run.tile++;
    run.done++;
    return true;
}

// a piece of a Contournado file
bool stepFile(uint32_t budgetMs)
{
    Job &job = run.jobs[run.job];
    if (!run.started) {
        std::string error;
        const size_t slash = job.path.rfind('/');
        store->mkdir("/maps");
        store->mkdir(job.path.substr(0, slash).c_str());
        run.out = store->open((job.path + ".part").c_str(), OpenMode::Write);
        if (!run.out) {
            fail("cannot write to the card");
            return false;
        }
        if (!get.begin(job.url, error, job.bytes)) {
            fail(error);
            return false;
        }
        run.sha.reset();
        run.written = 0;
        run.started = true;
    }
    buffer.resize(16 * 1024);
    const uint32_t start = lv_tick_get();
    while (lv_tick_elaps(start) < budgetMs) {
        const int32_t n = get.read(buffer.data(), (uint32_t)buffer.size());
        if (n == 0)
            return true; // nothing yet
        if (n < 0) {
            // the end of the file
            const bool broken = get.failed();
            get.end();
            run.out.reset();
            // no file goes in place without its size and checksum (startContournado takes none that has neither)
            if (broken || run.written != job.bytes) {
                fail(job.label + " was cut off");
                return false;
            }
            if (run.sha.hex() != job.sha256) {
                fail(job.label + " does not match its checksum");
                return false;
            }
            if (!store->rename((job.path + ".part").c_str(), job.path.c_str())) {
                fail(job.label + " could not be put in its place on the card");
                return false;
            }
            run.paths.push_back(job.path);
            run.sums.push_back(job.sha256);
            run.started = false;
            if (++run.job >= run.jobs.size()) {
                if (!saveRegion(false)) {
                    fail("the list of regions could not be written");
                    return false;
                }
                // hillshade only where one came, ready-made or as elevation to shade from
                bool shaded = false;
                for (const std::string &p : run.paths)
                    if (p.find("/hillshade/") != std::string::npos || p.find("/elevation/") != std::string::npos)
                        shaded = true;
                current = Area();
                finish(run.name + (shaded ? ": contour lines and hillshade ready" : ": contour lines ready"));
                return false;
            }
            return true;
        }
        // more than the list says is not the file: it stops here and not when the card is full
        if (run.written + (uint64_t)n > job.bytes) {
            fail(job.label + " is longer than its list says");
            return false;
        }
        if (run.out->write(buffer.data(), (uint32_t)n) != n) {
            fail("the card is full or failed");
            return false;
        }
        run.sha.update(buffer.data(), (size_t)n);
        run.written += (uint64_t)n;
        const uint64_t before = run.done;
        run.done += (uint64_t)n;
        if (run.total && before * 20 / run.total != run.done * 20 / run.total)
            ILOG_INFO("map download: %s, %s, %u%% of %u MB", run.name.c_str(), job.label.c_str(), (unsigned)(run.done * 100 / run.total),
                      (unsigned)(run.total >> 20));
    }
    return true;
}
} // namespace

// -------- what the view calls --------

uint64_t Area::mapBytes(void) const
{
    uint64_t sum = 0;
    for (const File &f : files)
        if (f.name.size() > 8 && f.name.compare(f.name.size() - 8, 8, ".pmtiles") == 0)
            sum += f.bytes;
    return sum;
}

void setStorage(IStorage *storage)
{
    store = storage;
}

bool countries(std::vector<Country> &out, std::string &error)
{
    out.clear();
    Get get;
    std::string text;
    if (!get.text(c_catalog, text, 64 * 1024, error))
        return false;
    minijson::Value root;
    if (!minijson::parse(text, root) || root.type != minijson::Value::Array) {
        error = "Contournado's list was not understood";
        return false;
    }
    for (const minijson::Value &c : root.items)
        out.push_back({c["code"].str(), c["name"].str(), c["url"].str()});
    return !out.empty();
}

bool areas(const Country &country, std::vector<Area> &out, std::string &error)
{
    out.clear();
    Get get;
    std::string text;
    if (!get.text(country.catalog, text, 512 * 1024, error))
        return false;
    minijson::Value root;
    if (!minijson::parse(text, root)) {
        error = "Contournado's list was not understood";
        return false;
    }
    for (const minijson::Value &a : root["areas"].items) {
        Area area;
        area.code = a["code"].str();
        area.name = a["name"].str();
        area.made = a["made"].str();
        const minijson::Value &b = a["bounds"];
        area.west = latLon(b.at(0).num(), 180), area.south = latLon(b.at(1).num(), 90);
        area.east = latLon(b.at(2).num(), 180), area.north = latLon(b.at(3).num(), 90);
        for (const minijson::Value &f : a["files"].items) {
            File file = {f["name"].str(), f["url"].str(), f["sha256"].str(), f["what"].str(), whole(f["bytes"].num(), c_mostFileBytes)};
            checksum(file.sha256); // in lower case; startContournado refuses a file without one
            area.files.push_back(std::move(file));
        }
        out.push_back(std::move(area));
    }
    // the first list is done with: its text and tree make room for the next
    root = minijson::Value();
    std::string().swap(text);
    std::sort(out.begin(), out.end(), [](const Area &a, const Area &b) { return a.name < b.name; });
    return !out.empty();
}

bool hillshade(Area &area)
{
    if (area.shadeAsked)
        return true;
    // the country is the start of the code (us-vt); both become part of an address
    const std::string country = area.code.substr(0, area.code.find('-'));
    if (!plainName(area.code) || !plainName(country) || area.code.size() > 30) {
        area.shadeAsked = true; // no address can be made for it: there is nothing to ask
        return true;
    }
    char url[200];
    snprintf(url, sizeof(url), c_hillshadeList, country.c_str(), area.code.c_str());
    Get get;
    std::string text, why;
    minijson::Value root;
    // none yet for this area is no error: its contour lines come without. Any other failure (Wi-Fi, the
    // certificate, a broken list) is not taken as "none": it is asked again next time
    if (!get.text(url, text, 512 * 1024, why)) {
        if (why == "Answer 404") {
            area.shadeAsked = true;
            return true;
        }
        return false;
    }
    if (!minijson::parse(text, root))
        return false;
    area.shadeAsked = true;
    for (const minijson::Value &piece : root["areas"].items) {
        for (const minijson::Value &f : piece["files"].items) {
            const std::string name = f["name"].str();
            if (!endsWith(name, "-hillshade.pmtiles"))
                continue;
            File file = {name, f["url"].str(), f["sha256"].str(), f["what"].str(), whole(f["bytes"].num(), c_mostFileBytes)};
            checksum(file.sha256);
            area.files.push_back(std::move(file));
        }
    }
    return true;
}

std::vector<Installed> installed(void)
{
    return readList();
}

bool startContournado(const Area &area, std::string &error)
{
    if (run.active) {
        error = "A download runs already";
        return false;
    }
    run = Run();
    run.source = "contournado";
    run.area = area.code, run.name = area.name, run.version = area.made;
    run.west = area.west, run.south = area.south, run.east = area.east, run.north = area.north;
    // what an earlier download of the area brought and is still on the card, unchanged, is not fetched again
    std::vector<Installed> list = readList();
    const Installed *had = findIn(list, "contournado", area.code);
    bool any = false;
    for (const File &f : area.files) {
        const bool contours = endsWith(f.name, "-contours.pmtiles");
        const bool elevation = endsWith(f.name, "-elevation.pmtiles");
        const bool hillshade = endsWith(f.name, "-hillshade.pmtiles");
        if (!contours && !elevation && !hillshade)
            continue;
        // the name becomes a file on the card, and the size and checksum are all that says the file is the
        // one meant: a list that is wrong in any of them is not followed
        Job job;
        job.sha256 = f.sha256;
        if (!plainName(f.name) || f.bytes == 0 || f.bytes > c_mostFileBytes || !checksum(job.sha256)) {
            error = area.name + ": Contournado's list has no usable name, size or checksum for a file";
            return false;
        }
        any = true;
        job.url = f.url;
        job.bytes = f.bytes;
        job.path = std::string(contours ? "/maps/contours/" : elevation ? "/maps/elevation/" : "/maps/hillshade/") + f.name;
        job.label = contours ? "the contour lines" : elevation ? "the elevation" : "the hillshade";
        if (had && std::find(had->sha256.begin(), had->sha256.end(), job.sha256) != had->sha256.end() &&
            store->exists(job.path.c_str())) {
            run.paths.push_back(job.path);
            run.sums.push_back(job.sha256);
            continue;
        }
        run.jobs.push_back(job);
        run.total += f.bytes;
    }
    if (!any) {
        error = "Contournado has no map files for " + area.name;
        return false;
    }
    if (run.jobs.empty()) {
        error = area.name + c_upToDate;
        return false;
    }
    if (!enoughRoom(run.total, error))
        return false;
    run.active = true;
    current = area;
    return true;
}

void enqueue(const Area &area)
{
    for (const Area &a : queue)
        if (a.code == area.code)
            return;
    if (queue.empty())
        queueHeld = false;
    queue.push_back(area);
}

bool startNext(std::string &error)
{
    error.clear();
    if (run.active || queue.empty())
        return false;
    if (!hillshade(queue.front())) {
        // without its list the hillshade would be missing and nobody told
        error = queue.front().name + ": the hillshade list could not be read";
        queueHeld = true;
        return false;
    }
    const Area area = queue.front();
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
    queueHeld = false;
}

uint32_t openFreeMapTiles(double west, double south, double east, double north)
{
    return TileRanges(west, south, east, north).count();
}

bool startOpenFreeMap(const Area &area, std::string &error)
{
    std::vector<Installed> list = readList();
    const Installed *had = findIn(list, "openfreemap", area.code);
    return startPart(area.code, area.name, area.west, area.south, area.east, area.north, had ? had->nextTile : 0, error);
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
    return startPart(region.area, region.name, region.west, region.south, region.east, region.north, region.nextTile, error);
}

bool update(const Installed &region, std::string &error)
{
    if (region.source == "openfreemap") {
        std::string tileUrl, version;
        if (!ofmTemplate(tileUrl, version, error))
            return false;
        if (version == region.version && region.complete()) {
            error = region.name + ": the newest OpenFreeMap map is on the card";
            return false;
        }
        if (version != region.version) {
            // a newer map: its parts come again from the first, each started by the user. The old one goes
            // only when the new one can begin: no other download under way, and room once the old is gone
            if (run.active) {
                error = "A download runs already";
                return false;
            }
            if (!partUsable(region.area, region.name, region.west, region.south, region.east, region.north, error) ||
                !enoughRoom(c_partBytes, error, region.bytes))
                return false;
            Installed fresh = region;
            remove(region);
            fresh.nextTile = 0;
            return nextOpenFreeMapPart(fresh, error);
        }
        return nextOpenFreeMapPart(region, error);
    }
    // Contournado: the area's files as they are now; those that changed come again
    std::vector<Country> all;
    if (!countries(all, error))
        return false;
    const std::string code = region.area.substr(0, region.area.find('-'));
    for (const Country &c : all) {
        if (c.code != code)
            continue;
        std::vector<Area> list;
        if (!areas(c, list, error))
            return false;
        for (Area &a : list) {
            if (a.code != region.area)
                continue;
            // without the hillshade list, a new download would drop the hillshade on the card from the region
            if (!hillshade(a)) {
                error = region.name + ": the hillshade list could not be read";
                return false;
            }
            bool changed = false;
            for (const File &f : a.files)
                if (f.name.size() > 8 && f.name.compare(f.name.size() - 8, 8, ".pmtiles") == 0 &&
                    std::find(region.sha256.begin(), region.sha256.end(), f.sha256) == region.sha256.end())
                    changed = true;
            if (!changed) {
                error = region.name + ": the newest contour lines are on the card";
                return false;
            }
            return startContournado(a, error);
        }
    }
    error = region.area + " is no longer in Contournado's list";
    return false;
}

bool fetchTo(IStorage &storage, const std::string &path, const std::string &url, size_t most, std::string &error, bool *gone)
{
    // kept from one call to the next: the tiles of a screen come over one connection, without a handshake each
    static std::mutex lock;
    static std::unique_ptr<Get> kept;
    std::lock_guard<std::mutex> guard(lock);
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
        error = "The card is full or failed";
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
    std::string version;
    if (!ofmTemplate(tileUrl, version, error))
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
    if (run.active)
        fail("stopped");
}

void suspend(void)
{
    if (!run.active)
        return;
    const bool back = !current.code.empty();
    fail("Wi-Fi is gone");
    if (back)
        queueHeld = false;
}

bool step(void)
{
    if (!run.active || !store)
        return false;
    if (run.source == "openfreemap")
        stepTile();
    else
        stepFile(30);
    return run.active;
}

Progress progress(void)
{
    Progress p;
    p.running = run.active;
    p.done = run.done;
    p.total = run.total;
    if (run.active)
        p.what = run.name + (run.source == "openfreemap" ? ": OpenFreeMap" : run.job < run.jobs.size() ? ": " + run.jobs[run.job].label : "");
    p.message = lastMessage;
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
