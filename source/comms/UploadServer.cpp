#if HAS_TFT && defined(USE_KEYBOARD_VIEW) && (defined(ARCH_PORTDUINO) || defined(ARDUINO_ARCH_ESP32))

#include "comms/UploadServer.h"
#include "storage/IStorage.h"
#include "util/ILog.h"
#include <Arduino.h>
#include <WiFi.h>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#if defined(ARCH_PORTDUINO)
#include <WiFiClient.h>
#include <WiFiServer.h>
#include <random>
#else
#include "esp_random.h"
#endif

namespace
{

constexpr size_t c_headerMax = 2048; // bytes of a request before its body
constexpr size_t c_chunk = 4096;     // bytes written to the card at once
constexpr size_t c_pathMax = 200;
constexpr size_t c_slots = 3;              // connections that may send their requests at once
constexpr uint32_t c_firstByte = 3000;     // ms a new connection has to start its request
constexpr uint32_t c_headerTotal = 10000;  // ms a request may take to send its headers, however it trickles
constexpr uint32_t c_bodyTimeout = 15000;  // ms without data in a body
constexpr uint32_t c_rateWindow = 30000;   // ms over which a body has to keep up
constexpr uint64_t c_rateMin = 1024;       // bytes per second it has to average in that time
constexpr uint32_t c_drainTimeout = 3000;  // ms without data,
constexpr uint32_t c_drainTotal = 8000;    // ms and
constexpr uint64_t c_drainMax = 1 << 20;   // bytes of a refused body that are read at all
constexpr uint32_t c_wrongCodes = 20;      // then the server stops listening to codes,
constexpr uint32_t c_forgiveTime = 30000;  // and forgives one of them every so many ms
constexpr size_t c_senders = 8;            // computers asked about in one session
constexpr uint32_t c_askFresh = 10000;     // ms after its last request that a computer is still asked about; the page asks again every 1.5 s

const char c_page[] = R"HTML(<!doctype html><meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1"><title>M9 files</title>
<style>body{font:16px system-ui,sans-serif;max-width:34em;margin:1em auto;padding:0 1em;background:#0b0f14;color:#eef2f6}
input,button{font:inherit;padding:.4em;margin:.2em 0;border-radius:6px;border:1px solid #5a6878;background:#1e2630;color:inherit}
input{width:100%;box-sizing:border-box}button{background:#ffb02e;color:#000;border:0;padding:.6em 1.4em}
label{display:block;margin-top:.8em;color:#9fb0c3}progress{width:100%}#log{white-space:pre-wrap;font-size:14px;margin-top:1em}
.n{color:#9fb0c3;font-size:14px}</style>
<h2>Send files to the radio</h2>
<p class=n>Not encrypted: the code and the files can be read by others on this network. Use it only on a network you trust.</p>
<label>Code shown on the radio<input id=c inputmode=numeric maxlength=6></label>
<label>Folder on the SD card<input id=d value="/maps"></label>
<label>Files<input id=f type=file multiple></label>
<label>or a whole folder<input id=g type=file webkitdirectory></label>
<p><button id=b>Send</button></p><progress id=p value=0 max=1></progress><div id=log></div>
<p class=n>A .pmtiles map sent to /maps gets its own folder and shows up as a map style. The first time, the radio asks whether to take files from this computer: answer there.</p>
<script>
const $=i=>document.getElementById(i),L=$('log');
$('c').value=new URLSearchParams(location.search).get('c')||'';
function target(f){let d=$('d').value.trim().replace(/\/+$/,'');if(d[0]!='/')d='/'+d;
let n=f.webkitRelativePath||f.name;
if(!f.webkitRelativePath&&d=='/maps'&&/\.pmtiles$/i.test(n))n=n.replace(/\.pmtiles$/i,'')+'/'+n;
return(d=='/'?'':d)+'/'+n}
function put(f,path,done,all){return new Promise((ok,no)=>{const x=new XMLHttpRequest();
x.open('PUT','/upload?code='+encodeURIComponent($('c').value)+'&path='+encodeURIComponent(path));
x.upload.onprogress=e=>{$('p').value=(done+e.loaded)/all};
x.onload=()=>x.status==200?ok():no(x.responseText||x.status);x.onerror=()=>no('connection lost');x.send(f)})}
async function check(){for(let i=0;i<120;i++){
const r=await fetch('/check?code='+encodeURIComponent($('c').value)).catch(()=>null);
if(!r)return'The radio does not answer';if(r.ok)return'';const t=await r.text().catch(()=>'');
if(r.status!=428)return t||'Refused';L.textContent=t;await new Promise(z=>setTimeout(z,1500))}
return'No answer on the radio'}
$('b').onclick=async()=>{const fs=[...$('f').files,...$('g').files];if(!fs.length){L.textContent='Choose files first';return}
$('b').disabled=true;const e=await check();if(e){L.textContent=e;$('b').disabled=false;return}
const all=fs.reduce((s,f)=>s+f.size,0)||1;let done=0,n=0;L.textContent='';
for(const f of fs){const p=target(f);L.textContent+=p+' ... ';
try{await put(f,p,done,all);L.textContent+='saved\n';n++}catch(e){L.textContent+='FAILED: '+e+'\n'}
done+=f.size;$('p').value=done/all}
L.textContent+=n+' of '+fs.length+' files saved';$('b').disabled=false}
</script>
)HTML";

const char c_asking[] = "Confirm on the M9: it asks whether to take files from this computer";
const char c_refused[] = "The M9 said no to this computer. Start receiving again on the radio to be asked anew";
const char c_crowded[] = "Too many computers asked this time. Start receiving again on the radio";
const char c_busy[] = "The radio is taking another file. Try again when that is done";

/**
 * Bytes waiting on the connection: more than 0 read, 0 nothing there yet, less the other side is gone.
 */
int receive(WiFiClient &client, uint8_t *buf, size_t size)
{
#if defined(ARCH_PORTDUINO)
    errno = 0;
    const int got = client.read(buf, size);
    if (got > 0)
        return got;
    if (got == 0)
        return -1;
    return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -1;
#else
    const int waiting = client.available();
    if (waiting <= 0)
        return client.connected() ? 0 : -1;
    const int got = client.read(buf, std::min<size_t>(size, (size_t)waiting));
    return got > 0 ? got : 0;
#endif
}

void reply(WiFiClient &client, int status, const char *text, const char *type = "text/plain; charset=utf-8", size_t size = 0)
{
    static const struct {
        int status;
        const char *name;
    } names[] = {{200, "OK"},          {400, "Bad Request"},     {403, "Forbidden"},      {404, "Not Found"},
                 {405, "Not Allowed"}, {408, "Too Slow"},        {411, "Length Required"}, {428, "Confirm On The Device"},
                 {431, "Header Too Big"}, {500, "Server Error"}, {503, "Busy"},            {507, "No Space"}};
    const char *name = "Error";
    for (const auto &known : names) {
        if (known.status == status)
            name = known.name;
    }
    if (!size)
        size = strlen(text);
    char head[160];
    const int len = snprintf(head, sizeof(head),
                             "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nCache-Control: no-store\r\n"
                             "Connection: close\r\n\r\n",
                             status, name, type, (unsigned)size);
    if (len <= 0 || (size_t)len >= sizeof(head))
        return;
    client.write((const uint8_t *)head, (size_t)len);
    // in pieces: a slow link takes only so much at once
    for (size_t at = 0; at < size;) {
        const size_t part = std::min<size_t>(size - at, 1024);
        const size_t sent = client.write((const uint8_t *)text + at, part);
        if (!sent || sent > part)
            break;
        at += sent;
    }
}

std::string addressOf(WiFiClient &client)
{
#if defined(ARCH_PORTDUINO)
    const IPAddress ip = client.remoteIP();
    char buf[16];
    snprintf(buf, sizeof(buf), "%u.%u.%u.%u", (unsigned)ip[0], (unsigned)ip[1], (unsigned)ip[2], (unsigned)ip[3]);
    return buf;
#else
    return client.remoteIP().toString().c_str();
#endif
}

int hexValue(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

std::string urlDecoded(const std::string &text)
{
    std::string out;
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == '%' && i + 2 < text.size() && hexValue(text[i + 1]) >= 0 && hexValue(text[i + 2]) >= 0) {
            out += (char)(hexValue(text[i + 1]) * 16 + hexValue(text[i + 2]));
            i += 2;
        } else {
            out += text[i] == '+' ? ' ' : text[i];
        }
    }
    return out;
}

// value of a parameter of a query string, decoded
std::string parameter(const std::string &query, const char *name)
{
    const std::string key = std::string(name) + "=";
    for (size_t at = 0; at < query.size();) {
        size_t end = query.find('&', at);
        if (end == std::string::npos)
            end = query.size();
        if (query.compare(at, key.size(), key) == 0)
            return urlDecoded(query.substr(at + key.size(), end - at - key.size()));
        at = end + 1;
    }
    return "";
}

/**
 * Makes a path of the storage out of what the browser asked for. Returns why it will not do, or nullptr.
 */
const char *cleanPath(const std::string &asked, std::string &out)
{
    out.clear();
    size_t at = 0;
    while (at < asked.size()) {
        size_t end = asked.find('/', at);
        if (end == std::string::npos)
            end = asked.size();
        const std::string part = asked.substr(at, end - at);
        at = end + 1;
        if (part.empty() || part == ".")
            continue;
        if (part == "..")
            return "That path is not allowed";
        // the card drops dots and blanks at the end of a name: the file written would not be the one the path names
        if (part.back() == '.' || part.back() == ' ')
            return "That path is not allowed";
        for (unsigned char c : part) {
            if (c < 0x20 || c == 0x7F || strchr("\\:*?\"<>|", c))
                return "That path is not allowed";
        }
        // "VERMON~1.PMT" is the card's short name of a long one: written that way it reaches a file that a check by
        // name does not see
        for (size_t i = 0; i + 1 < part.size(); i++) {
            if (part[i] == '~' && part[i + 1] >= '0' && part[i + 1] <= '9')
                return "Names with ~ and a digit are not taken: the card could read them as another file's short name";
        }
        out += "/" + part;
    }
    if (asked.empty() || asked.back() == '/' || out.empty() || out.size() >= c_pathMax) {
        out.clear();
        return "That path is not allowed";
    }
    return nullptr;
}

// value of a header line, lower case name with the colon
std::string headerValue(const std::string &header, const char *name)
{
    std::string lower = header;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)tolower(c); });
    size_t at = lower.find(std::string("\r\n") + name);
    if (at == std::string::npos)
        return "";
    at += 2 + strlen(name);
    size_t end = header.find("\r\n", at);
    if (end == std::string::npos)
        end = header.size();
    while (at < end && header[at] == ' ')
        at++;
    return header.substr(at, end - at);
}

} // namespace

struct UploadServer::Impl {
    enum class State { Free, Header, Drain };
    // a connection that sends its request, or the rest of a refused body
    struct Conn {
        WiFiClient client;
        State state = State::Free;
        std::string header;
        std::string address;
        uint32_t opened = 0; // when it came, or when the drain began
        uint32_t lastData = 0;
        bool spoke = false; // sent anything yet
        uint64_t drain = 0; // bytes of a refused body still to throw away
    };
    enum class Consent { Asking, Yes, No };
    struct Sender {
        std::string address;
        Consent consent;
        uint32_t lastAsked; // so that the device asks only about a page that is waiting now
    };
    enum class Code { Right, Wrong, Locked };

    explicit Impl(IStorage &storage) : storage(storage), server(c_port) {}

    IStorage &storage;
    WiFiServer server;
    Conn conns[c_slots];
    // the one upload whose body is arriving
    WiFiClient bodyClient;
    bool receiving = false;
    std::unique_ptr<IFile> out;
    std::string path;    // of the file arriving or arrived last
    uint64_t length = 0; // of the body
    uint64_t got = 0;
    uint32_t bodyData = 0; // when the body last brought data
    uint32_t windowAt = 0; // start of the time over which the rate is measured
    uint64_t windowGot = 0;
    std::vector<Sender> senders;
    uint32_t saved = 0;
    uint32_t failed = 0;
    uint32_t wrongCodes = 0;
    uint32_t forgivenAt = 0; // the next wrong code is forgiven c_forgiveTime after this
    char code[8] = "";
    char refusal[128] = "";
    uint8_t chunk[c_chunk];

    void closeConn(Conn &conn)
    {
        conn.client.stop();
        conn.client = WiFiClient();
        conn.header.clear();
        conn.address.clear();
        conn.state = State::Free;
    }

    // an upload broke off: nothing half written stays on the card
    void abandon(const char *why, int status = 0, const char *text = nullptr)
    {
        if (out) {
            out.reset();
            storage.remove(path.c_str());
            failed++;
            ILOG_WARN("upload of %s abandoned: %s", path.c_str(), why);
        }
        if (receiving) {
            if (status)
                reply(bodyClient, status, text);
            bodyClient.stop();
            bodyClient = WiFiClient();
            receiving = false;
        }
    }

    void forgive(void)
    {
        const uint32_t now = millis();
        while (wrongCodes && now - forgivenAt >= c_forgiveTime) {
            wrongCodes--;
            forgivenAt += c_forgiveTime;
        }
    }

    Code checkCode(const std::string &given)
    {
        forgive();
        if (wrongCodes >= c_wrongCodes)
            return Code::Locked;
        // every digit is looked at: how long the answer takes says nothing about how many were right
        uint8_t differs = given.size() != strlen(code);
        for (size_t i = 0; i < strlen(code); i++)
            differs |= (uint8_t)((i < given.size() ? given[i] : 0) ^ code[i]);
        if (!differs)
            return Code::Right;
        if (!wrongCodes)
            forgivenAt = millis();
        wrongCodes++;
        return wrongCodes >= c_wrongCodes ? Code::Locked : Code::Wrong;
    }

    const char *codeRefusal(Code why)
    {
        if (why != Code::Locked)
            return "Wrong code";
        const uint32_t waited = millis() - forgivenAt;
        const uint32_t left = waited < c_forgiveTime ? (c_forgiveTime - waited + 999) / 1000 : 1;
        snprintf(refusal, sizeof(refusal), "Too many wrong codes. Try again in %u s, or start receiving again on the radio",
                 (unsigned)left);
        return refusal;
    }

    // what the device said about a computer; the first right code from one asks
    Consent consentOf(const std::string &address, bool &crowded)
    {
        crowded = false;
        for (Sender &sender : senders) {
            if (sender.address == address) {
                sender.lastAsked = millis();
                return sender.consent;
            }
        }
        if (senders.size() >= c_senders) {
            crowded = true;
            return Consent::No;
        }
        senders.push_back({address, Consent::Asking, (uint32_t)millis()});
        ILOG_INFO("upload page: %s gave the right code, waiting for a yes", address.c_str());
        return Consent::Asking;
    }

    // refuse a request; what the browser is still sending gets thrown away so that it reads the answer
    void refuse(Conn &conn, int status, const char *text, uint64_t waiting, bool counts = true)
    {
        if (counts)
            failed++;
        reply(conn.client, status, text);
        drainOrClose(conn, waiting);
    }

    void drainOrClose(Conn &conn, uint64_t waiting)
    {
        if (!waiting) {
            closeConn(conn);
            return;
        }
        // only so much of it, and only so long: a client that was refused must not keep a connection
        conn.header.clear();
        conn.drain = std::min(waiting, c_drainMax);
        conn.state = State::Drain;
        conn.lastData = conn.opened = millis();
    }

    /**
     * The request of conn is complete up to its body; rest is what arrived of the body already.
     */
    void request(Conn &conn, const std::string &rest)
    {
        const std::string &header = conn.header;
        const size_t lineEnd = header.find("\r\n");
        const std::string line = header.substr(0, lineEnd);
        const size_t space = line.find(' '), space2 = line.rfind(' ');
        if (space == std::string::npos || space2 <= space) {
            reply(conn.client, 400, "Not a request");
            closeConn(conn);
            return;
        }
        const std::string method = line.substr(0, space);
        std::string target = line.substr(space + 1, space2 - space - 1), query;
        const size_t mark = target.find('?');
        if (mark != std::string::npos) {
            query = target.substr(mark + 1);
            target.resize(mark);
        }

        if (method == "GET" && (target == "/" || target == "/index.html")) {
            reply(conn.client, 200, c_page, "text/html; charset=utf-8", sizeof(c_page) - 1);
            closeConn(conn);
        } else if (method == "GET" && target == "/check") {
            const Code fits = checkCode(parameter(query, "code"));
            bool crowded = false;
            const Consent consent = fits == Code::Right ? consentOf(conn.address, crowded) : Consent::No;
            if (fits != Code::Right)
                reply(conn.client, 403, codeRefusal(fits));
            else if (consent == Consent::Asking)
                reply(conn.client, 428, c_asking);
            else if (consent == Consent::No)
                reply(conn.client, 403, crowded ? c_crowded : c_refused);
            else
                reply(conn.client, 200, "ok");
            closeConn(conn);
        } else if ((method == "PUT" || method == "POST") && target == "/upload") {
            std::string lengthText = headerValue(header, "content-length:");
            while (!lengthText.empty() && (lengthText.back() == ' ' || lengthText.back() == '\t'))
                lengthText.pop_back();
            if (lengthText.empty()) {
                refuse(conn, 411, "The upload has no length", 0);
                return;
            }
            // digits and nothing else: "abc" would count as 0 and empty the file, "-1" as more than any card holds
            if (lengthText.size() > 15 || lengthText.find_first_not_of("0123456789") != std::string::npos) {
                refuse(conn, 400, "The length of the upload is not a number", 0);
                return;
            }
            const uint64_t waiting = strtoull(lengthText.c_str(), nullptr, 10);
            const uint64_t left = waiting > rest.size() ? waiting - rest.size() : 0;
            const Code fits = checkCode(parameter(query, "code"));
            if (fits != Code::Right) {
                refuse(conn, 403, codeRefusal(fits), left);
                return;
            }
            bool crowded = false;
            const Consent consent = consentOf(conn.address, crowded);
            if (consent != Consent::Yes) {
                // a question still open is no failure of a file
                refuse(conn, consent == Consent::Asking ? 428 : 403,
                       consent == Consent::Asking ? c_asking : crowded ? c_crowded : c_refused, left,
                       consent != Consent::Asking);
                return;
            }
            // one file at a time, and the second one hears so at once
            if (receiving) {
                refuse(conn, 503, c_busy, left);
                return;
            }
            std::string wanted;
            if (const char *why = cleanPath(parameter(query, "path"), wanted)) {
                refuse(conn, 400, why, left);
                return;
            }
            const size_t slash = wanted.rfind('/');
            if (slash > 0)
                storage.mkdir(wanted.substr(0, slash).c_str());
            out = storage.open(wanted.c_str(), OpenMode::Write);
            if (!out) {
                refuse(conn, 500, "Cannot write there, is the card in?", left);
                return;
            }
            const bool expectContinue = headerValue(header, "expect:").find("100") != std::string::npos;
            // the connection becomes the one of the body; its slot is free for the next request
            bodyClient = conn.client;
            conn.client = WiFiClient();
            conn.header.clear();
            conn.address.clear();
            conn.state = State::Free;
            receiving = true;
            path = wanted;
            length = waiting;
            got = 0;
            bodyData = windowAt = millis();
            windowGot = 0;
            ILOG_INFO("upload of %s, %u bytes", path.c_str(), (unsigned)length);
            if (expectContinue)
                bodyClient.write((const uint8_t *)"HTTP/1.1 100 Continue\r\n\r\n", 25);
            if (!rest.empty())
                body((const uint8_t *)rest.data(), rest.size());
            else if (!length)
                body(nullptr, 0);
        } else {
            reply(conn.client, method == "GET" ? 404 : 405, "Nothing here");
            closeConn(conn);
        }
    }

    void body(const uint8_t *data, size_t size)
    {
        if (size > length - got)
            size = (size_t)(length - got);
        if (size && out->write(data, (uint32_t)size) != (int32_t)size) {
            const uint64_t left = length - got - size;
            out.reset();
            storage.remove(path.c_str());
            failed++;
            ILOG_WARN("upload of %s: the card does not take it", path.c_str());
            reply(bodyClient, 507, "Writing to the card failed (full, or a card error)");
            // the rest goes to a free slot to be thrown away there, or the connection closes
            Conn *spare = nullptr;
            for (Conn &conn : conns) {
                if (conn.state == State::Free) {
                    spare = &conn;
                    break;
                }
            }
            if (spare && left) {
                spare->client = bodyClient;
                bodyClient = WiFiClient();
                drainOrClose(*spare, left);
            } else {
                bodyClient.stop();
                bodyClient = WiFiClient();
            }
            receiving = false;
            return;
        }
        got += size;
        if (got >= length) {
            out.reset();
            saved++;
            ILOG_INFO("upload of %s complete", path.c_str());
            reply(bodyClient, 200, "saved");
            bodyClient.stop();
            bodyClient = WiFiClient();
            receiving = false;
        }
    }

    bool acceptOne(void)
    {
        Conn *spare = nullptr;
        for (Conn &conn : conns) {
            if (conn.state == State::Free) {
                spare = &conn;
                break;
            }
        }
        // all slots taken: the next connection waits in the backlog until one is done or out of time
        if (!spare)
            return false;
#if defined(ARCH_PORTDUINO)
        WiFiClient client = server.available();
#else
        WiFiClient client = server.accept();
#endif
        if (!client)
            return false;
        spare->client = client;
        spare->state = State::Header;
        spare->header.clear();
        spare->address = addressOf(client);
        spare->spoke = false;
        spare->lastData = spare->opened = millis();
        return true;
    }

    bool stepConn(Conn &conn)
    {
        const uint32_t now = millis();
        if (conn.state == State::Header) {
            // a connection that says nothing, or trickles its request, must not keep a slot
            if ((!conn.spoke && now - conn.opened > c_firstByte) || now - conn.opened > c_headerTotal) {
                closeConn(conn);
                return true;
            }
            const int size = receive(conn.client, chunk, 512);
            if (size < 0) {
                closeConn(conn);
                return true;
            }
            if (size == 0)
                return false;
            conn.spoke = true;
            conn.lastData = now;
            conn.header.append((const char *)chunk, (size_t)size);
            const size_t end = conn.header.find("\r\n\r\n");
            if (end == std::string::npos) {
                if (conn.header.size() > c_headerMax) {
                    reply(conn.client, 431, "Request too long");
                    closeConn(conn);
                }
                return true;
            }
            const std::string rest = conn.header.substr(end + 4);
            conn.header.resize(end + 2);
            request(conn, rest);
            return true;
        }
        // Drain
        if ((now - conn.lastData > c_drainTimeout) || now - conn.opened > c_drainTotal) {
            closeConn(conn);
            return true;
        }
        const int size = receive(conn.client, chunk, sizeof(chunk));
        if (size < 0) {
            closeConn(conn);
            return true;
        }
        if (size == 0)
            return false;
        conn.lastData = now;
        conn.drain -= std::min<uint64_t>(conn.drain, (uint64_t)size);
        if (!conn.drain)
            closeConn(conn);
        return true;
    }

    bool stepBody(void)
    {
        if (!receiving)
            return false;
        const uint32_t now = millis();
        // a body that only trickles keeps everyone else from sending: it has to average c_rateMin
        if (now - windowAt >= c_rateWindow) {
            if (got - windowGot < c_rateMin * c_rateWindow / 1000) {
                abandon("too slow", 408, "Too slow: the file came in at less than 1 kB/s");
                return true;
            }
            windowAt = now;
            windowGot = got;
        }
        const int size = receive(bodyClient, chunk, sizeof(chunk));
        if (size < 0 || (size == 0 && now - bodyData > c_bodyTimeout)) {
            abandon(size < 0 ? "connection lost" : "no data");
            return true;
        }
        if (size == 0)
            return false;
        bodyData = now;
        body(chunk, (size_t)size);
        return true;
    }

    // one step of every connection; false when none had anything to do right now
    bool step(void)
    {
        bool did = acceptOne();
        for (Conn &conn : conns) {
            if (conn.state != State::Free && stepConn(conn))
                did = true;
        }
        if (stepBody())
            did = true;
        return did;
    }
};

UploadServer::UploadServer(IStorage &storage) : impl(new Impl(storage))
{
#if defined(ARCH_PORTDUINO)
    const uint32_t number = std::random_device{}();
#else
    const uint32_t number = esp_random();
#endif
    snprintf(impl->code, sizeof(impl->code), "%06u", (unsigned)(number % 1000000));
    impl->server.begin();
    ILOG_INFO("upload page on port %u", (unsigned)c_port);
}

UploadServer::~UploadServer()
{
    impl->abandon("stopped");
    for (Impl::Conn &conn : impl->conns) {
        if (conn.state != Impl::State::Free)
            impl->closeConn(conn);
    }
    delete impl;
    ILOG_INFO("upload page closed");
}

void UploadServer::poll(uint32_t budget)
{
    const uint32_t start = millis();
    impl->forgive();
    while (impl->step() && millis() - start < budget) {
    }
}

const char *UploadServer::code(void) const
{
    return impl->code;
}

bool UploadServer::busy(void) const
{
    return impl->receiving;
}

bool UploadServer::locked(void) const
{
    return impl->wrongCodes >= c_wrongCodes;
}

std::string UploadServer::asking(void) const
{
    // a request that came once and never again (a sniffed code tried and dropped) does not wait for the user's own
    const uint32_t now = millis();
    for (const Impl::Sender &sender : impl->senders) {
        if (sender.consent == Impl::Consent::Asking && now - sender.lastAsked < c_askFresh)
            return sender.address;
    }
    return "";
}

void UploadServer::answer(const std::string &address, bool yes)
{
    for (Impl::Sender &sender : impl->senders) {
        if (sender.address == address && sender.consent == Impl::Consent::Asking) {
            sender.consent = yes ? Impl::Consent::Yes : Impl::Consent::No;
            ILOG_INFO("upload page: files from %s %s", address.c_str(), yes ? "taken" : "refused");
        }
    }
}

const std::string &UploadServer::file(void) const
{
    return impl->path;
}

uint64_t UploadServer::received(void) const
{
    return impl->got;
}

uint64_t UploadServer::expected(void) const
{
    return impl->length;
}

uint32_t UploadServer::saved(void) const
{
    return impl->saved;
}

uint32_t UploadServer::failed(void) const
{
    return impl->failed;
}

#endif
