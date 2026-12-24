/*
 * The Reticulum side of JinxMesh. See RnsCore.h.
 *
 * The LXMF delivery logic (what is tried when, what is proven, what is refused) and the two interfaces follow
 * SolarOS's Reticulum and LXMF services (https://github.com/zerokelvin-dev/solar_os, Apache-2.0, see
 * ../LICENSE.solaros.txt), cut down to one identity and one message at a time.
 */

#include "RnsCore.h"

#include "LxmfFormat.h"
#include "LxmfStamp.h"
#include "RnsFrame.h"
#include "RnsHdlc.h"
#include "RnsPort.h"
#include "RnsStamper.h"
#include "RnsStamps.h"

#include <microReticulum.h>
#include <microReticulum/Cryptography/HKDF.h>
#include <microStore/Adapters/UniversalFileSystem.h>

#include <algorithm>
#include <ctype.h>
#include <deque>
#include <errno.h>
#include <exception>
#include <fcntl.h>
#include <math.h>
#include <memory>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#if defined(ESP32)
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#else
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#endif
// after Arduino.h (through microReticulum.h): lwIP's INADDR_NONE macro must not come before IPAddress.h
#include "RnsResolve.h"

namespace jinxrns
{

namespace
{

constexpr const char *kAppName = "lxmf";
constexpr const char *kAspect = "delivery";

/*
 * Delivery follows the shape of the LXMF router's outbound job, so that what a peer observes is what it
 * expects. The retries are driven by whether Reticulum has a path rather than by a clock alone: after a try
 * without one, ask for a path and wait; if a path exists and delivery still fails, treat the path as stale,
 * drop it and ask again. LXMF ships five attempts; three is enough on a link this slow.
 */
constexpr uint8_t kMaxDeliveryAttempts = 3;
constexpr uint8_t kMaxPathlessTries = 1;
constexpr uint64_t kProcessingIntervalMs = 4000;
constexpr uint64_t kDeliveryRetryWaitMs = 10000;
constexpr uint64_t kPathRequestWaitMs = 7000;
constexpr int16_t kProofTimeoutSeconds = 30;
/* A link that has carried no message for this long is closed: an open link costs keepalives. */
constexpr double kLinkIdleSeconds = 600.0;
/* A path request is a broadcast on every interface, and an unknown sender costs one: each sender is asked
 * for once in this long, and any sender once in kSenderPathGapMs, so strangers cannot use the node as a beacon. */
constexpr uint64_t kSenderPathRepeatMs = 5ULL * 60ULL * 1000ULL;
constexpr uint64_t kSenderPathGapMs = 10000;
constexpr size_t kSenderPathMemory = 8;
/* Anyone can open a link to a delivery destination and send on it: a few links and transfers at a time is
 * all a leaf node needs, and each transfer holds up to a message of memory. */
constexpr size_t kInboundLinksMax = 6;
constexpr size_t kIncomingResourcesMax = 2;
constexpr size_t kOverhead = JINX_LXMF_HASH_LEN + JINX_LXMF_SIGNATURE_LEN;
/* The longest message taken, as it is carried: airtime, not a protocol limit. */
constexpr size_t kMessageMax = 200U * 1024U;
constexpr size_t kQueueMax = 8;

/* IDs of messages already delivered, kept across restarts: a message sent again, by its sender or by a
 * propagation node, is taken once. */
constexpr size_t kDeliveredMax = 256;
/* The workblock of a stamp in the older format is built on the loop, this many rounds a pass (some tens of
 * milliseconds); the search itself is the background worker's. */
constexpr uint32_t kStampSliceRounds = 25;
/* Each bit doubles the work, and a propagation node on LXMF 1.3.2 asks 22.5 by default: about six million
 * hashes, minutes on the device. A node that was set by hand may ask more than one picked from announces,
 * which anyone can send. */
constexpr uint32_t kStampCostMax = 24 * stamps::COST_ONE;
constexpr uint32_t kStampCostAutoMax = 23 * stamps::COST_ONE;
/* The stamp a peer asks of every message to it, announced with its name. As for a node set by hand: the peer
 * was chosen by whoever writes to it. */
constexpr uint16_t kPeerStampCostMax = 22 * stamps::COST_ONE;
/* Before LXMF 1.3.2 a message stamp is searched over a workblock of this many rounds. */
constexpr uint32_t kStampRoundsLegacy = 3000;
/* Messages from senders whose announce has not been heard are shown at once, marked unverified, and a few
 * are kept to check their signature when the announce comes. */
constexpr size_t kUnverifiedMax = 4;
constexpr size_t kUnverifiedBytesMax = 4096;
/* Files, pictures and recordings kept of one message. Each costs card work in the main loop, and a message's
 * fields can list tens of thousands. */
constexpr size_t kAttachmentsMax = 4;
/* The list of delivered messages is written at most this often, the first change at once: anyone can send a
 * message, and each one would otherwise be a write to the flash. */
constexpr uint64_t kDeliveredSaveGapMs = 60ULL * 1000ULL;
/* A ticket is 16 bytes a peer hands out in a message: whoever holds it stamps messages to that peer with a
 * hash instead of work. */
constexpr size_t kTicketLen = 16;
constexpr size_t kTicketsMax = 16;
/* An interface that comes back announces, since whoever is on the other side lost the way here with the
 * connection; one that keeps dropping does so no more often than this. */
constexpr uint64_t kReconnectAnnounceGapMs = 3ULL * 60ULL * 1000ULL;
constexpr const char *kPropagationAspect = "propagation";
constexpr uint64_t kNodeRequestIntervalMs = 5ULL * 60ULL * 1000ULL;
constexpr uint64_t kSyncDeadlineMs = 15ULL * 60ULL * 1000ULL;
constexpr uint8_t kSyncRoundsMax = 8;
constexpr size_t kSyncBatch = 8;
constexpr uint32_t kSyncLimitKb = kMessageMax / 1000U + 1U;
constexpr const char *kSyncPath = "/get";
/* Network stamps (RNS 1.6.2 takes no announce, path request or link request without one). The link request
 * cost this device announces is Reticulum's default. A peer may announce any cost up to 40 bits; each bit
 * doubles the keys tried, and past this many the link is not attempted. */
constexpr uint16_t kLinkCostAnnounced = stamps::COST_LINK_REQUEST;
constexpr uint16_t kLinkCostMax = 18 * stamps::COST_ONE;
constexpr uint64_t kLinkKeyTimeoutMs = 120000;
constexpr uint64_t kKeyPollMs = 100;

Events events = {};
Config config = {};
bool isRunning = false;
bool instanceCreated = false;
bool announceRequested = false;
bool wasOnline = false;
uint64_t lastAnnounceMs = 0;
uint64_t reconnectAnnounceAtMs = 0;
uint64_t reconnectFreeAtMs = 0;
uint64_t lastProcessMs = 0;
Status counters = {};

void logf(int level, const char *format, ...) __attribute__((format(printf, 2, 3)));
void logf(int level, const char *format, ...)
{
    if (!events.log)
        return;
    char line[200];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    events.log(level, line);
}

void logBridge(const char *message, RNS::LogLevel level)
{
    if (message == nullptr || message[0] == '\0' || !events.log)
        return;
    switch (level) {
    case RNS::LOG_CRITICAL:
    case RNS::LOG_ERROR:
        events.log(0, message);
        break;
    case RNS::LOG_WARNING:
        events.log(1, message);
        break;
    case RNS::LOG_NOTICE:
    case RNS::LOG_INFO:
        events.log(2, message);
        break;
    default:
        events.log(3, message);
        break;
    }
}

// ---------------------------------------------------------------------------------------------------------
// Interface access codes: a network name and a passphrase that close an interface to everyone else
// ---------------------------------------------------------------------------------------------------------

/*
 * As Reticulum does it (Transport.handle_outgoing_ifac and the start of Transport.inbound): a signing key is
 * derived from name and passphrase; every packet sent gets the last bytes of its signature put behind the two
 * header bytes, the flag in the first header byte set, and all but those signature bytes masked with a key
 * stream derived from them. What comes in without the flag, or with a signature that does not fit, is dropped.
 */
class AccessCode
{
  public:
    /* size: how many signature bytes a packet carries; 16 on a fast interface, 8 on a radio. */
    void set(const char *network, const char *passphrase, size_t size)
    {
        active_ = false;
        if ((network == nullptr || !network[0]) && (passphrase == nullptr || !passphrase[0]))
            return;
        static const uint8_t salt[32] = {0xad, 0xf5, 0x4d, 0x88, 0x2c, 0x9a, 0x9b, 0x80, 0x77, 0x1e, 0xb4, 0x99, 0x5d, 0x70, 0x2d, 0x4a,
                                         0x3e, 0x73, 0x33, 0x91, 0xb2, 0xa0, 0xf5, 0x3f, 0x41, 0x6d, 0x9f, 0x90, 0x7e, 0x55, 0xcf, 0xf8};
        RNS::Bytes origin;
        if (network && network[0])
            origin.append(RNS::Identity::full_hash(RNS::Bytes((const uint8_t *)network, strlen(network))));
        if (passphrase && passphrase[0])
            origin.append(RNS::Identity::full_hash(RNS::Bytes((const uint8_t *)passphrase, strlen(passphrase))));
        key_ = RNS::Cryptography::hkdf(64, RNS::Identity::full_hash(origin), RNS::Bytes(salt, sizeof(salt)));
        identity_ = RNS::Identity(false);
        if (!identity_.load_private_key(key_))
            return;
        size_ = size;
        active_ = true;
    }

    bool active() const { return active_; }

    /* What goes on the interface for a packet. */
    RNS::Bytes seal(const RNS::Bytes &raw)
    {
        if (!active_ || raw.size() < 2)
            return raw;
        const RNS::Bytes signature = identity_.sign(raw);
        const RNS::Bytes code = signature.mid(signature.size() - size_);
        const RNS::Bytes mask = RNS::Cryptography::hkdf(raw.size() + size_, code, key_);
        RNS::Bytes out;
        uint8_t *o = out.writable(raw.size() + size_);
        const uint8_t *r = raw.data(), *m = mask.data();
        o[0] = (uint8_t)((r[0] | 0x80) ^ m[0]) | 0x80;
        o[1] = r[1] ^ m[1];
        memcpy(o + 2, code.data(), size_);
        for (size_t i = 2; i < raw.size(); i++)
            o[i + size_] = r[i] ^ m[i + size_];
        return out;
    }

    /* The packet inside what came in; false for what is not of this network. */
    bool open(const uint8_t *data, size_t length, RNS::Bytes &raw)
    {
        if (!active_) {
            if (length > 0 && (data[0] & 0x80))
                return false; // sealed, and this interface is open
            raw = RNS::Bytes(data, length);
            return true;
        }
        if (length <= 2 + size_ || !(data[0] & 0x80))
            return false;
        const RNS::Bytes code(data + 2, size_);
        const RNS::Bytes mask = RNS::Cryptography::hkdf(length, code, key_);
        const uint8_t *m = mask.data();
        uint8_t *o = raw.writable(length - size_);
        o[0] = (uint8_t)(data[0] ^ m[0]) & 0x7f;
        o[1] = data[1] ^ m[1];
        for (size_t i = 2 + size_; i < length; i++)
            o[i - size_] = data[i] ^ m[i];
        const RNS::Bytes signature = identity_.sign(raw);
        return memcmp(signature.data() + signature.size() - size_, code.data(), size_) == 0;
    }

  private:
    bool active_ = false;
    size_t size_ = 0;
    RNS::Bytes key_;
    RNS::Identity identity_{RNS::Type::NONE};
};

// ---------------------------------------------------------------------------------------------------------
// TCP: a client of a Reticulum TCP server (rnsd's TCPServerInterface), HDLC framed
// ---------------------------------------------------------------------------------------------------------

class TcpInterface : public RNS::InterfaceImpl
{
  public:
    TcpInterface(const char *host, uint16_t port) : RNS::InterfaceImpl("TCPInterface"), host_(host), port_(port)
    {
        _IN = true;
        _OUT = true;
        _bitrate = 10U * 1000U * 1000U;
        _HW_MTU = RNS::Type::Reticulum::MTU;
        RnsHdlc_decoder_init(&decoder_, decodeBuffer_, sizeof(decodeBuffer_));
        haveAddress_ = literal_ = jinxrns::HostLookup::literal(host_.c_str(), &address_);
    }
    /* A lookup still running keeps its own shared state and finds nobody to tell. */
    ~TcpInterface() override { closeSocket(); }
    uint32_t connects() const { return connects_; }
    AccessCode access;

  protected:
    bool start() override
    {
        running_ = true;
        retryDelayMs_ = kRetryMinMs;
        nextAttemptMs_ = jinx_rns_uptime_ms();
        return true;
    }

    void stop() override
    {
        running_ = false;
        closeSocket();
    }

    void loop() override
    {
        if (!running_)
            return;
        switch (state_) {
        case State::Idle:
            if (jinx_rns_uptime_ms() < nextAttemptMs_)
                return;
            beginConnect();
            if (state_ == State::Idle)
                scheduleRetry();
            return;
        case State::Resolving:
            finishResolve();
            if (state_ == State::Idle)
                scheduleRetry();
            return;
        case State::Connecting:
            finishConnect();
            if (state_ == State::Idle)
                scheduleRetry();
            return;
        case State::Connected:
            readAvailable();
            if (state_ == State::Idle)
                nextAttemptMs_ = jinx_rns_uptime_ms() + kRetryMinMs;
            return;
        }
    }

    bool send_outgoing(const RNS::Bytes &data) override
    {
        if (state_ != State::Connected || data.size() == 0U)
            return false;
        const RNS::Bytes sealed = access.seal(data);
        std::vector<uint8_t> wire(JINX_HDLC_ENCODED_MAX(sealed.size()));
        const size_t length = RnsHdlc_encode(sealed.data(), sealed.size(), wire.data(), wire.size());
        size_t sent = 0U;
        while (sent < length) {
            const int written = ::send(socket_, wire.data() + sent, length - sent, 0);
            if (written > 0) {
                sent += static_cast<size_t>(written);
                continue;
            }
            if (written < 0 && (errno == EWOULDBLOCK || errno == EAGAIN)) {
                fd_set writable;
                FD_ZERO(&writable);
                FD_SET(socket_, &writable);
                struct timeval wait = {0, 250 * 1000};
                if (select(socket_ + 1, nullptr, &writable, nullptr, &wait) > 0)
                    continue;
            }
            closeSocket();
            return false;
        }
        InterfaceImpl::handle_outgoing(data);
        return true;
    }

  private:
    enum class State { Idle, Resolving, Connecting, Connected };
    static constexpr uint32_t kRetryMinMs = 2000U;
    static constexpr uint32_t kRetryMaxMs = 60000U;
    static constexpr uint32_t kConnectTimeoutMs = 10000U;
    static constexpr uint32_t kResolveTimeoutMs = 10000U;

    void closeSocket()
    {
        if (socket_ >= 0) {
            ::close(socket_);
            socket_ = -1;
        }
        state_ = State::Idle;
        _online = false;
        RnsHdlc_decoder_init(&decoder_, decodeBuffer_, sizeof(decodeBuffer_));
    }

    /* The last address that worked is tried first; the name is looked up again only after a connect to it
     * failed. The lookup runs off the main loop (RnsResolve.h); one still running from an earlier attempt is
     * waited for again rather than started twice. */
    void beginConnect()
    {
        if (haveAddress_ && (literal_ || !lookUpAgain_)) {
            connectTo(address_);
            return;
        }
        uint32_t ignored = 0;
        if (lookup_.poll(&ignored) == jinxrns::HostLookup::Result::None && !lookup_.start(host_.c_str())) {
            if (haveAddress_)
                connectTo(address_);
            return;
        }
        state_ = State::Resolving;
        resolveStartedMs_ = jinx_rns_uptime_ms();
        finishResolve();
    }

    void finishResolve()
    {
        uint32_t found = 0;
        switch (lookup_.poll(&found)) {
        case jinxrns::HostLookup::Result::Found:
            lookup_.reset();
            address_ = found;
            haveAddress_ = true;
            lookUpAgain_ = false;
            state_ = State::Idle;
            connectTo(address_);
            return;
        case jinxrns::HostLookup::Result::Failed:
        case jinxrns::HostLookup::Result::None:
            lookup_.reset();
            state_ = State::Idle;
            /* A name that does not resolve now may still be at the address it had. */
            if (haveAddress_)
                connectTo(address_);
            return;
        case jinxrns::HostLookup::Result::Pending:
            if (jinx_rns_uptime_ms() - resolveStartedMs_ > kResolveTimeoutMs) {
                state_ = State::Idle; // the lookup is kept: the next attempt waits for it again
                if (haveAddress_)
                    connectTo(address_);
            }
            return;
        }
    }

    /* A connect that failed: for a name, the next attempt looks it up again. */
    void connectFailed()
    {
        if (!literal_)
            lookUpAgain_ = true;
    }

    void connectTo(uint32_t address)
    {
        struct sockaddr_in target;
        memset(&target, 0, sizeof(target));
        target.sin_family = AF_INET;
        target.sin_port = htons(port_);
        target.sin_addr.s_addr = address;
        const int fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
        if (fd < 0)
            return;
        const int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        const int enabled = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled));
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &enabled, sizeof(enabled));
        /* A server that goes away without closing (power cut, a network that dropped the connection, an address
         * that changed) would otherwise leave this end waiting for hours. The probes are those of the reference
         * TCP client: after 5 s of silence, every 2 s, and the connection counts as lost after 12 unanswered,
         * about half a minute. recv() then fails, and the loop connects again. */
#ifdef TCP_KEEPIDLE
        const int probeAfter = 5;
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &probeAfter, sizeof(probeAfter));
#endif
#ifdef TCP_KEEPINTVL
        const int probeEvery = 2;
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &probeEvery, sizeof(probeEvery));
#endif
#ifdef TCP_KEEPCNT
        const int probes = 12;
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &probes, sizeof(probes));
#endif
#ifdef TCP_USER_TIMEOUT
        const unsigned int unackedMs = 24000; // data sent and not acknowledged for this long: lost as well
        setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &unackedMs, sizeof(unackedMs));
#endif
        const int rc = ::connect(fd, reinterpret_cast<const struct sockaddr *>(&target), sizeof(target));
        if (rc != 0 && errno != EINPROGRESS) {
            ::close(fd);
            connectFailed();
            return;
        }
        socket_ = fd;
        state_ = State::Connecting;
        connectStartedMs_ = jinx_rns_uptime_ms();
    }

    void finishConnect()
    {
        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(socket_, &writable);
        struct timeval zero = {0, 0};
        if (select(socket_ + 1, nullptr, &writable, nullptr, &zero) > 0) {
            int error = 0;
            socklen_t length = sizeof(error);
            getsockopt(socket_, SOL_SOCKET, SO_ERROR, &error, &length);
            if (error == 0) {
                state_ = State::Connected;
                _online = true;
                connects_++;
                lookUpAgain_ = false;
                retryDelayMs_ = kRetryMinMs;
                return;
            }
            closeSocket();
            connectFailed();
        } else if (jinx_rns_uptime_ms() - connectStartedMs_ > kConnectTimeoutMs) {
            closeSocket();
            connectFailed();
        }
    }

    static void onFrame(const uint8_t *frame, size_t length, void *context)
    {
        auto *self = static_cast<TcpInterface *>(context);
        /* Called from the C decoder, which an exception cannot unwind through: a frame Reticulum refuses
         * (too long, too short) is dropped here. */
        try {
            RNS::Bytes raw;
            if (self->access.open(frame, length, raw))
                self->handle_incoming(raw);
        } catch (const std::exception &) {
        }
    }

    void readAvailable()
    {
        uint8_t chunk[256];
        for (int budget = 0; budget < 8 && state_ == State::Connected; budget++) {
            const int received = ::recv(socket_, chunk, sizeof(chunk), 0);
            if (received > 0) {
                RnsHdlc_decoder_feed(&decoder_, chunk, static_cast<size_t>(received), &TcpInterface::onFrame, this);
                continue;
            }
            if (received == 0 || (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR))
                closeSocket();
            return;
        }
    }

    /* Waits before the next connect, twice as long each time up to the maximum; a connect that succeeds
     * starts again from the minimum. */
    void scheduleRetry()
    {
        nextAttemptMs_ = jinx_rns_uptime_ms() + retryDelayMs_;
        retryDelayMs_ = retryDelayMs_ * 2U > kRetryMaxMs ? kRetryMaxMs : retryDelayMs_ * 2U;
    }

    std::string host_;
    uint16_t port_;
    int socket_ = -1;
    State state_ = State::Idle;
    bool running_ = false;
    uint32_t retryDelayMs_ = 0;
    uint64_t nextAttemptMs_ = 0;
    uint64_t connectStartedMs_ = 0;
    uint64_t resolveStartedMs_ = 0;
    jinxrns::HostLookup lookup_;
    uint32_t address_ = 0; // network byte order
    bool haveAddress_ = false;
    bool literal_ = false;
    bool lookUpAgain_ = false;
    uint32_t connects_ = 0;
    RnsHdlc_decoder_t decoder_;
    uint8_t decodeBuffer_[1200];
};

// ---------------------------------------------------------------------------------------------------------
// LoRa: the firmware's radio, framed the way an RNode frames the air, so a stock RNode is a peer
// ---------------------------------------------------------------------------------------------------------

class LoraInterface : public RNS::InterfaceImpl
{
  public:
    explicit LoraInterface(const LoraProfile &profile) : RNS::InterfaceImpl("LoRaInterface")
    {
        radio_.frequency_hz = profile.frequencyHz;
        radio_.bandwidth_hz = profile.bandwidthHz;
        radio_.spreading_factor = profile.spreadingFactor;
        radio_.coding_rate = profile.codingRate;
        radio_.power_dbm = profile.powerDbm;
        /* As an RNode sets it (RNode_Firmware updateBitrate): at least 18 symbols, and as many as 24 ms take
         * (6 ms above 30 kbit/s), so that fast settings get the longer preamble an RNode listens for. */
        radio_.preamble = profile.preamble;
        if (profile.spreadingFactor >= 5U && profile.bandwidthHz > 0U && profile.codingRate > 4U) {
            const double symbolMs = ldexp(1000.0, profile.spreadingFactor) / (double)profile.bandwidthHz;
            const double bitrate = (double)profile.spreadingFactor * (4.0 / (double)profile.codingRate) / symbolMs * 1000.0;
            const double symbols = ceil((bitrate > 30000.0 ? 6.0 : 24.0) / symbolMs);
            radio_.preamble = (uint16_t)std::max(18.0, std::min(symbols, 1000.0));
        }
        airtimePercent_ = profile.airtimePercent > 100U ? 100U : profile.airtimePercent;
        /* Low-data-rate optimize as an RNode sets it, not as the driver would by default. */
        radio_.low_data_rate = jinx_rnode_low_data_rate(profile.spreadingFactor, profile.bandwidthHz);
        _IN = true;
        _OUT = true;
        _HW_MTU = RNS::Type::Reticulum::MTU;
        /* As the RNode interface reckons it: symbol rate times bits per symbol times the coding rate. */
        if (profile.spreadingFactor >= 6U && profile.bandwidthHz > 0U && profile.codingRate > 4U) {
            const double sf = profile.spreadingFactor;
            const double symbolsPerSecond = (double)profile.bandwidthHz / ldexp(1.0, profile.spreadingFactor);
            _bitrate = (uint32_t)(sf * symbolsPerSecond * 4.0 / (double)profile.codingRate);
        }
        jinx_rnode_assembler_init(&assembler_);
    }

    uint32_t sendErrors() const { return sendErrors_; }
    uint32_t crcErrors() const { return crcErrors_; }
    uint32_t airtimeHeld() const { return airtimeHeld_; }
    /* Milliseconds spent sending in the last hour. */
    uint32_t airtimeUsedMs()
    {
        rollAirtime();
        uint32_t used = 0;
        for (uint32_t bin : airtimeBins_)
            used += bin;
        return used;
    }
    AccessCode access;
    bool heard() const { return heard_; }
    int16_t rssi() const { return lastRssi_; }
    int8_t snr() const { return lastSnr_; }

  protected:
    bool start() override
    {
        running_ = true;
        _online = jinx_radio_start(&radio_);
        retryAtMs_ = jinx_rns_uptime_ms() + kRecoverIntervalMs;
        return _online;
    }

    void stop() override
    {
        running_ = false;
        _online = false;
        jinx_radio_stop();
    }

    void loop() override
    {
        if (!running_)
            return;
        if (!_online) {
            /* A radio that is gone is not asked on every pass. */
            const uint64_t now = jinx_rns_uptime_ms();
            if (now < retryAtMs_)
                return;
            retryAtMs_ = now + kRecoverIntervalMs;
            _online = jinx_radio_start(&radio_);
            if (!_online)
                return;
        }
        for (int budget = 0; budget < 4; budget++) {
            uint8_t frame[JINX_RNODE_FRAME_MAX];
            int16_t rssi = 0;
            int8_t snr = 0;
            const int got = jinx_radio_receive(frame, sizeof(frame), &rssi, &snr);
            if (got == 0)
                return;
            if (got == -1) {
                crcErrors_++;
                continue;
            }
            if (got < 0) {
                _online = false;
                return;
            }
            heard_ = true;
            lastRssi_ = rssi;
            lastSnr_ = snr;
            const size_t length = jinx_rnode_assembler_feed(&assembler_, frame, (size_t)got, packet_, sizeof(packet_));
            RNS::Bytes raw;
            if (length > 0U && access.open(packet_, length, raw))
                handle_incoming(raw);
        }
    }

    bool send_outgoing(const RNS::Bytes &data) override
    {
        if (!_online)
            return false;
        uint8_t sequence = 0;
        jinx_rns_random(&sequence, 1);
        jinx_rnode_frame_t frames[2];
        const RNS::Bytes sealed = access.seal(data);
        const size_t count = jinx_rnode_frame_pack(sealed.data(), sealed.size(), sequence & 0x0FU, frames);
        if (count == 0U) {
            sendErrors_++;
            return false;
        }
        /* The airtime limit, as an RNode's long-term airtime lock: when sending this would take the last
         * hour over the share allowed, it is not sent. Reticulum tries again what matters. */
        uint32_t needed = 0;
        for (size_t index = 0U; index < count; index++)
            needed += airtimeMs(frames[index].len);
        if (airtimePercent_ != 0U && airtimeUsedMs() + needed > (uint32_t)airtimePercent_ * 36000U) {
            airtimeHeld_++;
            return false;
        }
        airtimeBins_[airtimeBin_] += needed;
        for (size_t index = 0U; index < count; index++) {
            const uint32_t timeout = std::max<uint32_t>(1500U, airtimeMs(frames[index].len) * 2U + 500U);
            if (!jinx_radio_send(frames[index].data, frames[index].len, timeout)) {
                sendErrors_++;
                return false;
            }
        }
        InterfaceImpl::handle_outgoing(data);
        return true;
    }

  private:
    static constexpr uint64_t kRecoverIntervalMs = 5000;
    static constexpr size_t kAirtimeBins = 60; // one a minute

    /* Moves on to the bin of the current minute, emptying those of minutes gone by. */
    void rollAirtime()
    {
        const uint64_t minute = jinx_rns_uptime_ms() / 60000ULL;
        if (minute == airtimeMinute_)
            return;
        const uint64_t gone = minute - airtimeMinute_;
        for (uint64_t i = 0; i < gone && i < kAirtimeBins; i++) {
            airtimeBin_ = (airtimeBin_ + 1U) % kAirtimeBins;
            airtimeBins_[airtimeBin_] = 0;
        }
        airtimeMinute_ = minute;
    }

    uint32_t airtimeMs(size_t length) const
    {
        if (radio_.bandwidth_hz == 0U || radio_.spreading_factor < 6U)
            return 1U;
        const int sf = radio_.spreading_factor;
        const double symbolMs = ldexp(1000.0, sf) / (double)radio_.bandwidth_hz;
        const int lowDataRate = radio_.low_data_rate ? 1 : 0;
        const int numerator = 8 * (int)length - 4 * sf + 28 + 16;
        const int denominator = 4 * (sf - 2 * lowDataRate);
        const int coding = std::max(1, (int)radio_.coding_rate - 4);
        double payloadSymbols = 8.0;
        if (numerator > 0 && denominator > 0)
            payloadSymbols += ceil((double)numerator / (double)denominator) * (double)(coding + 4);
        const double preamble = ((double)radio_.preamble + 4.25) * symbolMs;
        return (uint32_t)ceil(preamble + payloadSymbols * symbolMs);
    }

    jinx_radio_config_t radio_ = {};
    jinx_rnode_assembler_t assembler_;
    uint8_t packet_[JINX_RNODE_MTU];
    uint32_t sendErrors_ = 0;
    uint32_t crcErrors_ = 0;
    uint32_t airtimeBins_[kAirtimeBins] = {};
    size_t airtimeBin_ = 0;
    uint64_t airtimeMinute_ = 0;
    uint8_t airtimePercent_ = 0;
    uint32_t airtimeHeld_ = 0;
    bool running_ = false;
    uint64_t retryAtMs_ = 0;
    bool heard_ = false;
    int16_t lastRssi_ = 0;
    int8_t lastSnr_ = 0;
};

// ---------------------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------------------

RNS::Reticulum reticulum({RNS::Type::NONE});
RNS::Identity identity({RNS::Type::NONE});
RNS::Destination inbound({RNS::Type::NONE});
RNS::Interface tcpInterface({RNS::Type::NONE});
TcpInterface *tcpImpl = nullptr;
RNS::Interface loraInterface({RNS::Type::NONE});
LoraInterface *loraImpl = nullptr;
RNS::HAnnounceHandler announceHandler;

struct Outgoing {
    uint32_t id;
    RNS::Bytes destination;
    std::string text;
    uint64_t timestampMs;
    RNS::Bytes fields; // the message's fields map, packed; empty for none
};

struct Pending {
    bool active = false;
    uint32_t id = 0;
    uint8_t attempts = 0;
    /* On the link and not yet answered. */
    bool sending = false;
    /* The link did not carry it. A link that fails a message is taken for dead, so the next attempt opens
     * another and counts as a try. */
    bool linkFailed = false;
    /* The tries for a link ran out and it is going as a single packet. */
    bool opportunistic = false;
    /* The caller has been told that it left this device at least once. */
    bool reportedSent = false;
    uint64_t nextAttemptMs = 0;
    /* When the last single packet went out; zero if none has. Its proof can still come until the receipt
     * times out. */
    uint64_t lastPacketMs = 0;
    uint64_t timestampMs = 0;
    RNS::Bytes destination;
    std::string text;
    RNS::Bytes fields;
    /* The tries for a link ran out and it is going to a propagation node, to be held there. */
    bool propagated = false;
    /* The recipient hash and the encrypted rest, then the stamp once it is found. */
    RNS::Bytes propagationMessage;
    bool stamped = false;
    /* The stamp the recipient asks of the message itself: settled (found, or none is asked), or still being
     * searched for. Empty when none goes with the message. */
    bool stampSettled = false;
    bool stampSearching = false;
    RNS::Bytes messageStamp;
};

std::deque<Outgoing> queue;
Pending pending;
/* The one link this sends on, and whose it is. Kept after a message so the next to the same peer does not
 * pay for another. */
RNS::Link direct({RNS::Type::NONE});
RNS::Bytes directPeer;
RNS::Bytes sendingResource;

RNS::Link inboundLinks[kInboundLinksMax] = {{RNS::Type::NONE}, {RNS::Type::NONE}, {RNS::Type::NONE},
                                            {RNS::Type::NONE}, {RNS::Type::NONE}, {RNS::Type::NONE}};
RNS::Resource incomingResources[kIncomingResourcesMax] = {{RNS::Type::NONE}, {RNS::Type::NONE}};

struct SenderPathAsk {
    uint64_t sender;
    uint64_t atMs;
};
SenderPathAsk senderPathAsks[kSenderPathMemory] = {};
uint64_t senderPathLastMs = 0;
/* Made when the first message comes in, as the list above. */
char *inboundBuffer()
{
    static char *text = new char[TEXT_MAX + 1]();
    return text;
}
#define inboundText (inboundBuffer())
constexpr size_t kInboundTextSize = TEXT_MAX + 1;

/* The propagation node messages go to: the one set, or the nearest active one heard. */
struct PropagationNode {
    RNS::Bytes destination;
    jinx_lxmf_propagation_node_t info = {};
    uint8_t hops = 0;
};
PropagationNode propagationNode;
/* The node that last took a message or answered a collection. With the node picked from announces, anyone
 * can announce a nearer one and so be handed every message that waits for its recipient; one that has worked
 * is not given up for one that only says it is nearer. */
RNS::Bytes provenNode;
std::string provenNodePath;
RNS::Bytes setNode;
uint64_t setNodeRequestedMs = 0;
uint32_t setNodeRequests = 0;
RNS::HAnnounceHandler propagationHandler;
/* The link to the propagation node, kept like the direct one. */
RNS::Link propagationLink({RNS::Type::NONE});
RNS::Bytes propagationPeer;
/* The stamp being searched for, a slice per pass. */
Stamp stamp;
bool stampOpen = false;
bool stampBuilt = false;
uint8_t stampCandidate[STAMP_SIZE];
uint8_t stampTarget[stamps::DIGEST_LEN];
uint64_t stampBeganMs = 0;
/* The same for the stamp the recipient asks: its own search, since a message that goes to a propagation
 * node carries both. */
Stamp peerStamp;
bool peerStampBuilt = false;
uint8_t peerStampCandidate[STAMP_SIZE];
uint8_t peerStampTarget[stamps::DIGEST_LEN];
uint64_t peerStampBeganMs = 0;
/* Which of the worker's two message stamp searches is which. */
constexpr unsigned kStampJobPeer = 0, kStampJobNode = 1;

struct Ticket {
    RNS::Bytes peer;
    uint8_t ticket[kTicketLen];
    double expires = 0; // seconds since 1970
};
Ticket tickets[kTicketsMax];

struct Unverified {
    RNS::Bytes source, signature, signedPart;
};
std::deque<Unverified> unverified;

enum class SyncStep : uint8_t { idle, linking, listing, getting };
/* Collecting what the propagation node holds: ask what it holds, ask for those, then say which arrived so it
 * can delete them. */
struct Sync {
    SyncStep step = SyncStep::idle;
    uint8_t tries = 0;
    uint64_t nextTryMs = 0;
    uint64_t deadlineMs = 0;
    uint64_t lastMs = 0;
    RNS::Bytes request; // the request an answer is awaited for
    size_t listed = 0;
    bool more = false; // the node held more than it sent: collect again at once
    uint8_t rounds = 0;
};
Sync syncState;
bool syncRequested = false;
const char *syncResult = "";

// ---------------------------------------------------------------------------------------------------------
// Network stamps: the announce stamp, path request stamps and link request keys, made by the background worker
// ---------------------------------------------------------------------------------------------------------

std::string announceStampPath;
uint32_t announceStampSerial = 0;
uint64_t announceStampBeganMs = 0;
bool announceStamped = false;
bool announceUnstampedNoted = false;
/* A link is waiting for its key: the outbound job looks again shortly instead of at its usual interval. */
bool linkKeyWanted = false;

/* The extension behind the app data of an announce: 0xC1, flags, the stamp, and the link request cost asked
 * of whoever opens a link to this device, fraction byte first (Destination._announce in RNS 1.6). */
RNS::Bytes announceExt(const uint8_t stamp[stamps::NET_STAMP_LEN])
{
    uint8_t ext[2 + stamps::NET_STAMP_LEN + 2] = {0xC1, 0x00};
    memcpy(ext + 2, stamp, stamps::NET_STAMP_LEN);
    ext[2 + stamps::NET_STAMP_LEN] = (uint8_t)(kLinkCostAnnounced & 0xFFU);
    ext[3 + stamps::NET_STAMP_LEN] = (uint8_t)(kLinkCostAnnounced >> 8);
    return RNS::Bytes(ext, sizeof(ext));
}

/* Starts (or takes up again) the search for the announce stamp. The stamp covers the destination hash, the
 * public key and the name hash, none of which change, so one stamp serves every announce this identity ever
 * makes: it is kept in a file and only checked at the next start. */
void beginAnnounceStamp()
{
    RNS::Bytes material(inbound.hash());
    material.append(identity.get_public_key());
    material.append(RNS::Destination::name_hash(kAppName, kAspect));
    uint8_t known[1 + stamps::NET_STAMP_LEN];
    bool haveKnown = false;
    FILE *file = fopen(announceStampPath.c_str(), "rb");
    if (file != nullptr) {
        haveKnown = fread(known, sizeof(known), 1, file) == 1 && known[0] == 1;
        fclose(file);
    }
    uint8_t seed[stamps::NET_STAMP_LEN];
    jinx_rns_random(seed, sizeof(seed));
    announceStampSerial = 0;
    announceStampBeganMs = jinx_rns_uptime_ms();
    announceStamped = false;
    announceUnstampedNoted = false;
    inbound.set_announce_ext(RNS::Bytes());
    stamper::announceBegin(material.data(), material.size(), stamps::COST_DESTINATION, stamps::VALUE_DESTINATION,
                           haveKnown ? known + 1 : nullptr, seed);
    stamper::start();
}

/* Takes over what the worker has found since the last pass. */
void followAnnounceStamp()
{
    stamper::AnnounceState state;
    stamper::announceState(state);
    if (!state.have || state.serial == announceStampSerial)
        return;
    const bool first = !announceStamped;
    const bool loaded = state.attempts == 0;
    announceStampSerial = state.serial;
    announceStamped = true;
    inbound.set_announce_ext(announceExt(state.stamp));
    if (!loaded) {
        FILE *file = fopen(announceStampPath.c_str(), "wb");
        if (file != nullptr) {
            const uint8_t version = 1;
            fwrite(&version, 1, 1, file);
            fwrite(state.stamp, sizeof(state.stamp), 1, file);
            fclose(file);
        }
    }
    char how[72] = "kept from before";
    if (!loaded) {
        /* The time is worth having in the log: it is what a first start costs on this hardware. */
        snprintf(how, sizeof(how), "found after %u thousand tries in %u s", (unsigned)(state.attempts / 1000ULL),
                 (unsigned)((jinx_rns_uptime_ms() - announceStampBeganMs) / 1000ULL));
    }
    logf(2, "Reticulum: announce stamp worth %u.%02u %s%s", (unsigned)(state.value >> 8), (unsigned)((state.value & 0xFFU) * 100U / 256U),
         how, state.working ? "; looking for a better one" : "");
    /* The announces so far went out without one, and RNS 1.6.2 did not take them. */
    if (first && !loaded)
        announceRequested = true;
}

bool stampPathRequest(const RNS::Bytes &destination, const RNS::Bytes &tag, RNS::Bytes &stamp)
{
    uint8_t out[stamps::NET_STAMP_LEN] = {};
    if (destination.size() != HASH_LEN || tag.size() != HASH_LEN) {
        stamp = RNS::Bytes(out, sizeof(out)); // not a request of this device's making: sent as it is
        return true;
    }
    uint8_t seed[stamps::NET_STAMP_LEN];
    jinx_rns_random(seed, sizeof(seed));
    if (stamper::pathStamp(destination.data(), tag.data(), seed, out) != stamper::READY)
        return false;
    stamp = RNS::Bytes(out, sizeof(out));
    return true;
}

/* Path requests whose stamp is ready go out now. */
void sendStampedPathRequests()
{
    uint8_t destination[HASH_LEN], tag[HASH_LEN];
    for (int budget = 0; budget < 4 && stamper::pathStampFinished(destination, tag); budget++)
        RNS::Transport::request_path(RNS::Bytes(destination, HASH_LEN), {RNS::Type::NONE}, RNS::Bytes(tag, HASH_LEN));
}

/* A link request key being searched for: the signing key the search is bound to waits here. */
struct LinkKey {
    RNS::Bytes destination;
    RNS::Bytes signingPrivate, signingPublic;
    uint16_t cost = 0;
    uint64_t startedMs = 0;
};
LinkKey linkKeys[2]; // one for the peer, one for the propagation node

enum class KeyState { ready, working, refused };

void forgetLinkKey(const RNS::Bytes &destination)
{
    for (LinkKey &key : linkKeys) {
        if (key.destination && key.destination == destination) {
            stamper::linkKeyDrop(destination.data());
            key = LinkKey();
        }
    }
}

/*
 * What a link to `destination` needs before it can be opened. ready: open it now (the key, if one is needed,
 * is set for the next link). working: ask again on a later pass. refused: the destination asks for more work
 * than this device does for a link.
 *
 * As Link.__init__ does in RNS 1.6: the cost is the one the destination announced; a destination of which
 * nothing is known gets the default; one whose announce carried no stamp runs a release that asks for none.
 */
KeyState prepareLinkKey(const RNS::Bytes &destination)
{
    const int32_t announced = RNS::Identity::recall_link_cost(destination);
    const uint16_t cost = announced < 0 ? stamps::COST_LINK_REQUEST : (uint16_t)announced;
    if (cost == 0)
        return KeyState::ready;
    if (cost > kLinkCostMax)
        return KeyState::refused;
    LinkKey *key = nullptr;
    for (LinkKey &slot : linkKeys) {
        if (slot.destination && slot.destination == destination)
            key = &slot;
    }
    const uint64_t now = jinx_rns_uptime_ms();
    if (key != nullptr && (key->cost != cost || now - key->startedMs > kLinkKeyTimeoutMs)) {
        forgetLinkKey(destination);
        key = nullptr;
    }
    if (key == nullptr) {
        for (LinkKey &slot : linkKeys) {
            if (!slot.destination)
                key = &slot;
        }
        if (key == nullptr) {
            /* Both in use for others: the older gives way. */
            key = linkKeys[0].startedMs <= linkKeys[1].startedMs ? &linkKeys[0] : &linkKeys[1];
            forgetLinkKey(RNS::Bytes(key->destination));
        }
        const auto signing = RNS::Cryptography::Ed25519PrivateKey::generate();
        key->destination = destination;
        key->signingPrivate = signing->private_bytes();
        key->signingPublic = signing->public_key()->public_bytes();
        key->cost = cost;
        key->startedMs = now;
        logf(3, "Reticulum: working out a link key worth %u.%u for <%s>", (unsigned)(cost >> 8), (unsigned)((cost & 0xFFU) * 10U / 256U),
             destination.toHex().c_str());
    }
    uint8_t seed[32], privateKey[32], publicKey[32];
    jinx_rns_random(seed, sizeof(seed));
    linkKeyWanted = true;
    if (stamper::linkKey(destination.data(), key->signingPublic.data(), cost, seed, privateKey, publicKey) != stamper::READY)
        return KeyState::working;
    const RNS::Bytes prv(privateKey, sizeof(privateKey));
    const RNS::Bytes signingPrivate = key->signingPrivate;
    logf(2, "Reticulum: link key worth %u.%u found in %u ms", (unsigned)(cost >> 8), (unsigned)((cost & 0xFFU) * 10U / 256U),
         (unsigned)(now - key->startedMs));
    *key = LinkKey();
    /* The search has its own arithmetic: the key is only used if the library derives the same public key. */
    if (RNS::Cryptography::X25519PrivateKey::from_private_bytes(prv)->public_key()->public_bytes() !=
        RNS::Bytes(publicKey, sizeof(publicKey))) {
        logf(0, "Reticulum: a link key did not check out; searching again");
        return KeyState::working;
    }
    linkKeyWanted = false;
    RNS::Link::set_next_initiator_keys(prv, signingPrivate);
    return KeyState::ready;
}

/*
 * What announces said that Reticulum's own store of known destinations does not hold: the link request cost
 * and the ratchet key of each peer. Without them a restart would search link keys at the default cost for
 * peers that ask for less (or for none), and encrypt to peers' long-term keys until they announce again.
 */
std::string extrasPath;
constexpr uint32_t kExtrasMagic = 0x3158524a; // "JRX1"

bool extrasDirty = false;
uint64_t extrasSavedMs = 0;
/* A ratchet changes with every announce of its peer: written at most this often, the first change at once. */
constexpr uint64_t kExtrasSaveGapMs = 10ULL * 60ULL * 1000ULL;

void saveExtras()
{
    extrasDirty = false;
    extrasSavedMs = jinx_rns_uptime_ms() + 1U;
    std::vector<uint8_t> data;
    const uint32_t head[2] = {kExtrasMagic, 0};
    data.insert(data.end(), (const uint8_t *)head, (const uint8_t *)head + sizeof(head));
    RNS::Identity::visit_extras(
        [](const RNS::Bytes &destination, int32_t linkCost, const RNS::Bytes &ratchet, void *context) {
            auto &out = *static_cast<std::vector<uint8_t> *>(context);
            if (destination.size() != HASH_LEN)
                return;
            uint8_t record[HASH_LEN + 3 + 32] = {};
            memcpy(record, destination.data(), HASH_LEN);
            const uint16_t cost = linkCost < 0 ? 0xFFFF : (uint16_t)linkCost;
            record[HASH_LEN] = (uint8_t)(cost & 0xFF);
            record[HASH_LEN + 1] = (uint8_t)(cost >> 8);
            if (ratchet.size() == 32) {
                record[HASH_LEN + 2] = 1;
                memcpy(record + HASH_LEN + 3, ratchet.data(), 32);
            }
            out.insert(out.end(), record, record + sizeof(record));
        },
        &data);
    const uint32_t count = (uint32_t)((data.size() - sizeof(head)) / (HASH_LEN + 3 + 32));
    memcpy(data.data() + 4, &count, sizeof(count));
    FILE *file = fopen(extrasPath.c_str(), "wb");
    if (file != nullptr) {
        fwrite(data.data(), 1, data.size(), file);
        fclose(file);
    }
}

void loadExtras()
{
    FILE *file = fopen(extrasPath.c_str(), "rb");
    if (file == nullptr)
        return;
    uint32_t head[2] = {};
    if (fread(head, sizeof(head), 1, file) == 1 && head[0] == kExtrasMagic && head[1] <= 256) {
        uint8_t record[HASH_LEN + 3 + 32];
        for (uint32_t i = 0; i < head[1] && fread(record, sizeof(record), 1, file) == 1; i++) {
            const RNS::Bytes destination(record, HASH_LEN);
            const uint16_t cost = (uint16_t)(record[HASH_LEN] | (record[HASH_LEN + 1] << 8));
            RNS::Identity::remember_link_cost(destination, cost == 0xFFFF ? -1 : (int32_t)cost);
            if (record[HASH_LEN + 2] == 1)
                RNS::Identity::remember_ratchet(destination, RNS::Bytes(record + HASH_LEN + 3, 32));
        }
    }
    fclose(file);
    (void)RNS::Identity::extras_changed(); // what was just read is not news
}

bool anyInterfaceOnline()
{
    return (tcpInterface && tcpInterface.online()) || (loraInterface && loraInterface.online());
}

void requestSenderPath(const RNS::Bytes &sender)
{
    const uint64_t now = jinx_rns_uptime_ms();
    if (senderPathLastMs != 0 && now - senderPathLastMs < kSenderPathGapMs)
        return;
    uint64_t key = 0U;
    memcpy(&key, sender.data(), sender.size() < sizeof(key) ? sender.size() : sizeof(key));
    SenderPathAsk *oldest = &senderPathAsks[0];
    for (SenderPathAsk &ask : senderPathAsks) {
        if (ask.sender == key && ask.atMs != 0 && now - ask.atMs < kSenderPathRepeatMs)
            return;
        if (ask.atMs < oldest->atMs)
            oldest = &ask;
    }
    *oldest = SenderPathAsk{key, now};
    senderPathLastMs = now;
    RNS::Transport::request_path(sender);
}

// ---------------------------------------------------------------------------------------------------------
// Announces
// ---------------------------------------------------------------------------------------------------------

/* Ends a name at a whole character: a name cut inside a UTF-8 sequence does not decode, and LXMF then shows
 * no name at all. */
void cutName(char *name)
{
    size_t length = strlen(name);
    /* Drop continuation bytes at the end, then the lead byte they belong to, when the sequence is short. */
    size_t tail = 0;
    while (tail < length && ((unsigned char)name[length - 1 - tail] & 0xC0) == 0x80)
        tail++;
    if (tail == length) {
        name[0] = '\0';
        return;
    }
    const unsigned char lead = (unsigned char)name[length - 1 - tail];
    const size_t wanted = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : 0;
    if (tail != wanted)
        name[length - 1 - tail + (lead >= 0xC0 ? 0 : 1)] = '\0';
}

/* The sender of messages shown as unverified has announced: check them now. One that fails was not written
 * by this sender, and the chat is told. */
void checkUnverified(const RNS::Bytes &source)
{
    for (auto held = unverified.begin(); held != unverified.end();) {
        if (held->source != source) {
            ++held;
            continue;
        }
        const RNS::Identity sender = RNS::Identity::recall(source);
        if (sender) {
            if (sender.validate(held->signature, held->signedPart)) {
                logf(2, "LXMF: a message shown as unverified is from <%s> as it said", source.toHex().c_str());
            } else {
                logf(1, "LXMF: a message shown as unverified was not signed by <%s>", source.toHex().c_str());
                counters.rejected++;
                if (events.message)
                    events.message(source.data(), "[The unverified message above was NOT signed by this sender.]", false, 0, true);
            }
        }
        held = unverified.erase(held);
    }
}

class DeliveryAnnounces final : public RNS::AnnounceHandler
{
  public:
    DeliveryAnnounces() : RNS::AnnounceHandler("lxmf.delivery") {}
    void received_announce(const RNS::Bytes &destinationHash, const RNS::Identity &, const RNS::Bytes &appData) override
    {
        if (destinationHash.size() != HASH_LEN || (inbound && inbound.hash() == destinationHash))
            return;
        char name[NAME_LIMIT + 1] = {};
        if (!jinx_lxmf_parse_announce(appData.data(), appData.size(), name, sizeof(name)))
            name[0] = '\0';
        cutName(name);
        counters.announcesReceived++;
        if (events.announce)
            events.announce(destinationHash.data(), name, RNS::Transport::hops_to(destinationHash));
        checkUnverified(destinationHash);
    }
};

RNS::Bytes announceData()
{
    uint8_t appData[JINX_LXMF_ANNOUNCE_MAX];
    const size_t length = jinx_lxmf_pack_announce(config.name[0] ? config.name : "JinxMesh", appData, sizeof(appData));
    return length > 0U ? RNS::Bytes(appData, length) : RNS::Bytes();
}

void announceNow()
{
    const RNS::Bytes appData = announceData();
    if (appData.empty() || !inbound)
        return;
    /* Path responses carry the default; keep it the latest name. */
    inbound.set_default_app_data(appData);
    inbound.announce(appData);
    if (!announceStamped && !announceUnstampedNoted) {
        announceUnstampedNoted = true;
        logf(1, "Reticulum: announced without a network stamp, which is still being worked out; nodes on RNS 1.6.2 "
                "and later do not hear this device until it is there");
    }
    counters.announcesSent++;
    lastAnnounceMs = jinx_rns_uptime_ms();
    if (lastAnnounceMs == 0)
        lastAnnounceMs = 1;
    reconnectAnnounceAtMs = 0; // whatever was waiting to be announced has been
}

// ---------------------------------------------------------------------------------------------------------
// Receiving
// ---------------------------------------------------------------------------------------------------------

/* A sender's timestamp in milliseconds; one that isn't a time from 1970 to 2200 (NaN, negative, absurd)
 * reads as none. */
uint64_t senderTimestampMs(double seconds)
{
    if (!(seconds >= 0.0 && seconds < 7258118400.0))
        return 0U;
    return static_cast<uint64_t>(seconds * 1000.0);
}

// ---------------------------------------------------------------------------------------------------------
// Fields: what a message carries besides its text. Read straight from msgpack, borrowing from the message.
// ---------------------------------------------------------------------------------------------------------

constexpr uint64_t kFieldTicket = 0x0C;
constexpr uint64_t kFieldTelemetry = 0x02;
constexpr uint64_t kFieldFiles = 0x05;
constexpr uint64_t kFieldImage = 0x06;
constexpr uint64_t kFieldAudio = 0x07;
constexpr uint64_t kSensorLocation = 0x02;

struct Pack {
    const uint8_t *at;
    const uint8_t *end;
    bool need(size_t count) const { return (size_t)(end - at) >= count; }
    uint64_t be(size_t count)
    {
        uint64_t value = 0;
        for (size_t i = 0; i < count; i++)
            value = (value << 8) | at[i];
        at += count;
        return value;
    }
};

/* Skips one value of any type. */
bool packSkip(Pack &p, int depth = 0)
{
    if (depth > 8 || !p.need(1))
        return false;
    const uint8_t type = *p.at++;
    size_t length = 0, items = 0;
    if (type <= 0x7f || type >= 0xe0 || type == 0xc0 || type == 0xc2 || type == 0xc3)
        return true;
    if ((type & 0xe0) == 0xa0)
        length = type & 0x1f;
    else if ((type & 0xf0) == 0x90)
        items = type & 0x0f;
    else if ((type & 0xf0) == 0x80)
        items = 2U * (type & 0x0f);
    else {
        switch (type) {
        case 0xc4: case 0xd9: if (!p.need(1)) return false; length = (size_t)p.be(1); break;
        case 0xc5: case 0xda: if (!p.need(2)) return false; length = (size_t)p.be(2); break;
        case 0xc6: case 0xdb: if (!p.need(4)) return false; length = (size_t)p.be(4); break;
        case 0xcc: case 0xd0: length = 1; break;
        case 0xcd: case 0xd1: length = 2; break;
        case 0xca: case 0xce: case 0xd2: length = 4; break;
        case 0xcb: case 0xcf: case 0xd3: length = 8; break;
        case 0xdc: if (!p.need(2)) return false; items = (size_t)p.be(2); break;
        case 0xdd: if (!p.need(4)) return false; items = (size_t)p.be(4); break;
        case 0xde: if (!p.need(2)) return false; items = 2U * (size_t)p.be(2); break;
        case 0xdf: if (!p.need(4)) return false; items = 2U * (size_t)p.be(4); break;
        case 0xd4: length = 2; break;
        case 0xd5: length = 3; break;
        case 0xd6: length = 5; break;
        case 0xd7: length = 9; break;
        case 0xd8: length = 17; break;
        case 0xc7: if (!p.need(1)) return false; length = (size_t)p.be(1) + 1U; break;
        case 0xc8: if (!p.need(2)) return false; length = (size_t)p.be(2) + 1U; break;
        case 0xc9: if (!p.need(4)) return false; length = (size_t)p.be(4) + 1U; break;
        default: return false;
        }
    }
    if (!p.need(length))
        return false;
    p.at += length;
    for (size_t i = 0; i < items; i++) {
        if (!packSkip(p, depth + 1))
            return false;
    }
    return true;
}

bool packUint(Pack &p, uint64_t &value)
{
    if (!p.need(1))
        return false;
    const uint8_t type = *p.at;
    if (type <= 0x7f) {
        value = type;
        p.at++;
        return true;
    }
    const size_t size = type == 0xcc ? 1 : type == 0xcd ? 2 : type == 0xce ? 4 : type == 0xcf ? 8 : 0;
    if (size == 0 || !p.need(1 + size))
        return false;
    p.at++;
    value = p.be(size);
    return true;
}

/* Bytes or text: both are a length and that many bytes. */
bool packBlob(Pack &p, const uint8_t *&data, size_t &length)
{
    if (!p.need(1))
        return false;
    const uint8_t type = *p.at;
    size_t head = 0;
    if ((type & 0xe0) == 0xa0) {
        length = type & 0x1f;
        p.at++;
    } else {
        head = (type == 0xc4 || type == 0xd9) ? 1 : (type == 0xc5 || type == 0xda) ? 2 : (type == 0xc6 || type == 0xdb) ? 4 : 0;
        if (head == 0 || !p.need(1 + head))
            return false;
        p.at++;
        length = (size_t)p.be(head);
    }
    if (!p.need(length))
        return false;
    data = p.at;
    p.at += length;
    return true;
}

bool packArray(Pack &p, size_t &items)
{
    if (!p.need(1))
        return false;
    const uint8_t type = *p.at;
    if ((type & 0xf0) == 0x90) {
        items = type & 0x0f;
        p.at++;
        return true;
    }
    if (type == 0xdc && p.need(3)) {
        p.at++;
        items = (size_t)p.be(2);
        return true;
    }
    return false;
}

bool packMap(Pack &p, size_t &pairs)
{
    if (!p.need(1))
        return false;
    const uint8_t type = *p.at;
    if ((type & 0xf0) == 0x80) {
        pairs = type & 0x0f;
        p.at++;
        return true;
    }
    if (type == 0xde && p.need(3)) {
        p.at++;
        pairs = (size_t)p.be(2);
        return true;
    }
    return false;
}

/* A number of any kind, as a double. */
bool packNumber(Pack &p, double &value)
{
    if (!p.need(1))
        return false;
    const uint8_t type = *p.at;
    if (type == 0xca && p.need(5)) {
        p.at++;
        const uint32_t bits = (uint32_t)p.be(4);
        float single;
        memcpy(&single, &bits, sizeof(single));
        value = single;
        return true;
    }
    if (type == 0xcb && p.need(9)) {
        p.at++;
        const uint64_t bits = p.be(8);
        memcpy(&value, &bits, sizeof(value));
        return true;
    }
    uint64_t whole = 0;
    if (!packUint(p, whole))
        return false;
    value = (double)whole;
    return true;
}

/*
 * What a peer's lxmf.delivery announce says about stamps: [name, stamp cost, functionality, cost] where the
 * second is a whole number or nil and the fourth, from LXMF 1.3.2, the same cost with a fraction. The fourth
 * wins when it is a number (LXMF.stamp_cost_from_app_data). modern: the announce has the fourth element, so
 * the peer checks a stamp against the message ID itself; an older one checks against a workblock expanded
 * from it. False: no stamp is asked.
 */
bool peerStampCost(const RNS::Bytes &appData, uint16_t &cost, bool &modern)
{
    Pack p = {appData.data(), appData.data() + appData.size()};
    size_t items = 0;
    cost = 0;
    modern = false;
    if (appData.size() == 0 || !packArray(p, items) || items < 2 || !packSkip(p))
        return false;
    double asked = 0;
    bool have = false;
    if (p.need(1) && *p.at != 0xc0)
        have = packNumber(p, asked);
    else if (!packSkip(p))
        return false;
    if (items > 3) {
        modern = true;
        double fine = 0;
        if (!packSkip(p))
            return false;
        if (p.need(1) && *p.at != 0xc0 && packNumber(p, fine)) {
            asked = fine;
            have = true;
        }
    }
    if (!have || !(asked > 0.0))
        return false;
    cost = stamps::costToFp(asked);
    return cost > 0;
}

void keepTicket(const uint8_t *from, const uint8_t *ticket, double expires)
{
    Ticket *slot = &tickets[0];
    for (Ticket &held : tickets) {
        if (held.peer && memcmp(held.peer.data(), from, HASH_LEN) == 0) {
            slot = &held;
            break;
        }
        if (held.expires < slot->expires)
            slot = &held;
    }
    slot->peer = RNS::Bytes(from, HASH_LEN);
    memcpy(slot->ticket, ticket, kTicketLen);
    slot->expires = expires;
}

/* The ticket a peer handed out, if it is still good. Without a clock nothing says whether it is, so then
 * there is none. */
const uint8_t *ticketFor(const RNS::Bytes &peer)
{
    const double now = (double)jinx_rns_time_ms() / 1000.0;
    if (now < 1700000000.0)
        return nullptr;
    for (const Ticket &held : tickets) {
        if (held.peer && held.peer == peer && held.expires > now)
            return held.ticket;
    }
    return nullptr;
}

/* Sideband's telemetry: a map of sensor to reading. The location is seven values, the first three being
 * latitude and longitude in millionths of a degree and the altitude in centimeters, each as four bytes. */
void readTelemetry(const uint8_t *from, const uint8_t *data, size_t length)
{
    Pack p = {data, data + length};
    size_t pairs = 0;
    if (!packMap(p, pairs))
        return;
    uint64_t time = 0;
    for (size_t i = 0; i < pairs; i++) {
        uint64_t sensor = 0;
        if (!packUint(p, sensor))
            return;
        if (sensor == 0x01) {
            if (!packUint(p, time))
                return;
            continue;
        }
        if (sensor != kSensorLocation) {
            if (!packSkip(p))
                return;
            continue;
        }
        size_t items = 0;
        const uint8_t *part[3] = {};
        size_t size[3] = {};
        if (!packArray(p, items) || items < 3)
            return;
        for (size_t k = 0; k < 3; k++) {
            if (!packBlob(p, part[k], size[k]) || size[k] != 4)
                return;
        }
        auto signed32 = [](const uint8_t *b) { return (int32_t)(((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3]); };
        const int32_t lat = signed32(part[0]), lon = signed32(part[1]), alt = signed32(part[2]);
        if (lat < -90000000 || lat > 90000000 || lon < -180000000 || lon > 180000000 || (lat == 0 && lon == 0))
            return;
        if (events.position)
            events.position(from, lat * 10, lon * 10, alt / 100, (uint32_t)time);
        return;
    }
}

/* Hands one attachment to the firmware and says in `note` what became of it, for the message's text. */
void giveAttachment(const uint8_t *from, const std::string &name, const uint8_t *data, size_t length, std::string &note)
{
    char stored[96] = {};
    if (events.attachment)
        events.attachment(from, name.c_str(), data, length, stored);
    char line[200];
    if (stored[0])
        snprintf(line, sizeof(line), "\n[%s, %u bytes: %s]", name.c_str(), (unsigned)length, stored);
    else
        snprintf(line, sizeof(line), "\n[%s, %u bytes: not kept]", name.c_str(), (unsigned)length);
    note += line;
}

/* A name that is safe as a file name: letters, digits, dot, dash and underscore of what was sent. */
std::string safeName(const uint8_t *text, size_t length, const char *fallback)
{
    std::string name;
    for (size_t i = 0; i < length && name.size() < 40; i++) {
        const char c = (char)text[i];
        if (isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_')
            name += c;
        else if (c == ' ')
            name += '_';
    }
    while (!name.empty() && name.front() == '.')
        name.erase(name.begin());
    return name.empty() ? std::string(fallback) : name;
}

/* Walks a message's fields: the sender's position, and files, a picture or a voice recording to keep.
 * True when the message carried any field at all. verified: the sender's signature was checked, so a ticket
 * in it is the sender's to hand out. */
bool readFields(const uint8_t *from, const uint8_t *fields, size_t length, uint64_t id, std::string &note, bool verified)
{
    Pack p = {fields, fields + length};
    size_t pairs = 0;
    if (fields == nullptr || !packMap(p, pairs) || pairs == 0)
        return false;
    const bool telemetry = true; // what is returned wherever the walk ends
    char tag[12];
    snprintf(tag, sizeof(tag), "%08x", (unsigned)(id & 0xffffffffU));
    /* True when one more attachment may be kept: not an empty one, and not more than a few of a message. */
    size_t attachments = 0;
    auto mayKeep = [&attachments, &note](size_t bytes) {
        if (bytes == 0)
            return false;
        if (attachments == kAttachmentsMax)
            note += "\n[more attachments: not kept]";
        return attachments++ < kAttachmentsMax;
    };
    for (size_t i = 0; i < pairs; i++) {
        uint64_t field = 0;
        if (!packUint(p, field)) {
            /* A key that is not a number: skip the pair. */
            if (!packSkip(p) || !packSkip(p))
                return telemetry;
            continue;
        }
        const uint8_t *data = nullptr;
        size_t size = 0, items = 0;
        if (field == kFieldTelemetry) {
            if (!packBlob(p, data, size))
                return telemetry;
            /* As the ticket below: only the signature says whose position this is. */
            if (verified)
                readTelemetry(from, data, size);
        } else if (field == kFieldTicket) {
            /* [expires, ticket] */
            double expires = 0;
            if (!packArray(p, items) || items != 2 || !packNumber(p, expires) || !packBlob(p, data, size))
                return telemetry;
            if (verified && size == kTicketLen)
                keepTicket(from, data, expires);
        } else if (field == kFieldFiles) {
            /* a list of [name, bytes] */
            if (!packArray(p, items))
                return telemetry;
            for (size_t k = 0; k < items; k++) {
                size_t two = 0, nameLen = 0;
                const uint8_t *name = nullptr;
                if (!packArray(p, two) || two != 2 || !packBlob(p, name, nameLen) || !packBlob(p, data, size))
                    return telemetry;
                if (mayKeep(size))
                    giveAttachment(from, safeName(name, nameLen, "file.bin"), data, size, note);
            }
        } else if (field == kFieldImage) {
            /* [format, bytes], the format being the file name's ending */
            size_t formatLen = 0;
            const uint8_t *format = nullptr;
            if (!packArray(p, items) || items != 2 || !packBlob(p, format, formatLen) || !packBlob(p, data, size))
                return telemetry;
            if (mayKeep(size))
                giveAttachment(from, std::string("image-") + tag + "." + safeName(format, formatLen, "img"), data, size, note);
        } else if (field == kFieldAudio) {
            /* [mode, bytes]: Codec2 below 0x10, Opus in Ogg from there */
            uint64_t mode = 0;
            if (!packArray(p, items) || items != 2 || !packUint(p, mode) || !packBlob(p, data, size))
                return telemetry;
            if (mayKeep(size))
                giveAttachment(from, std::string("voice-") + tag + (mode >= 0x10 ? ".ogg" : ".c2"), data, size, note);
        } else if (!packSkip(p)) {
            return telemetry;
        }
    }
    return telemetry;
}

/* Made when Reticulum first runs (2 KB: in PSRAM on the M9, and nothing where another network runs). */
uint64_t *deliveredIds()
{
    static uint64_t *ids = new uint64_t[kDeliveredMax]();
    return ids;
}
uint32_t deliveredNext = 0, deliveredCount = 0;
std::string deliveredPath;
bool deliveredDirty = false;
uint64_t deliveredSavedMs = 0;

/* The first eight bytes of a message hash; never 0. */
uint64_t messageId(const RNS::Bytes &messageHash)
{
    uint64_t id = 0U;
    memcpy(&id, messageHash.data(), messageHash.size() < sizeof(id) ? messageHash.size() : sizeof(id));
    return id != 0U ? id : 1U;
}

bool deliveredHas(uint64_t id)
{
    for (uint32_t i = 0; i < deliveredCount; i++) {
        if (deliveredIds()[i] == id)
            return true;
    }
    return false;
}

void deliveredLoad()
{
    deliveredNext = deliveredCount = 0;
    deliveredDirty = false;
    deliveredSavedMs = 0;
    FILE *file = fopen(deliveredPath.c_str(), "rb");
    if (file == nullptr)
        return;
    uint32_t head[2] = {};
    if (fread(head, sizeof(head), 1, file) == 1 && head[0] < kDeliveredMax && head[1] <= kDeliveredMax &&
        fread(deliveredIds(), sizeof(uint64_t), head[1], file) == head[1]) {
        deliveredNext = head[0];
        deliveredCount = head[1];
    }
    fclose(file);
}

void deliveredSave()
{
    deliveredDirty = false;
    deliveredSavedMs = jinx_rns_uptime_ms() + 1U;
    FILE *file = fopen(deliveredPath.c_str(), "wb");
    if (file != nullptr) {
        const uint32_t head[2] = {deliveredNext, deliveredCount};
        fwrite(head, sizeof(head), 1, file);
        fwrite(deliveredIds(), sizeof(uint64_t), deliveredCount, file);
        fclose(file);
    }
}

void deliveredAdd(uint64_t id)
{
    if (deliveredHas(id))
        return;
    deliveredIds()[deliveredNext] = id;
    deliveredNext = (deliveredNext + 1U) % kDeliveredMax;
    if (deliveredCount < kDeliveredMax)
        deliveredCount++;
    /* Messages are rare next to announces: one small write each, unless they come one upon the other. */
    deliveredDirty = true;
    if (deliveredSavedMs == 0 || jinx_rns_uptime_ms() >= deliveredSavedMs + kDeliveredSaveGapMs)
        deliveredSave();
}

/*
 * A message from its sender hash on: the recipient hash is implied.
 *
 * A message whose sender has not announced yet cannot have its signature checked. As LXMF does, it is taken
 * all the same and shown marked unverified (LXMessage: signature_validated False, SOURCE_UNKNOWN), and the
 * packet or transfer that brought it is proven: holding it back made senders report failure, or report
 * delivery of what was then thrown away. The sender's announce is asked for, and the signature is checked
 * when it comes.
 */
void receiveMessage(const RNS::Bytes &data)
{
    if (data.size() <= kOverhead || data.size() > kMessageMax) {
        counters.rejected++;
        return;
    }
    const RNS::Bytes sourceHash = data.mid(0U, JINX_LXMF_HASH_LEN);
    const RNS::Bytes signature = data.mid(JINX_LXMF_HASH_LEN, JINX_LXMF_SIGNATURE_LEN);
    const uint8_t *payloadBytes = data.data() + kOverhead;
    const size_t payloadLen = data.size() - kOverhead;
    jinx_lxmf_payload_t payload = {};
    if (!jinx_lxmf_unpack_payload(payloadBytes, payloadLen, &payload)) {
        counters.rejected++;
        logf(1, "LXMF: dropped a malformed message");
        return;
    }
    /* The signature covers the payload without any stamp, which differs from the payload as sent only in
     * its first byte. */
    RNS::Bytes signedPayload;
    uint8_t *signedBytes = signedPayload.writable(payload.signed_len);
    if (signedBytes == nullptr ||
        jinx_lxmf_signed_payload(payloadBytes, &payload, signedBytes, payload.signed_len) == 0U) {
        counters.rejected++;
        return;
    }
    RNS::Bytes hashedPart(inbound.hash());
    hashedPart.append(sourceHash);
    hashedPart.append(signedPayload);
    RNS::Bytes signedPart(hashedPart);
    const RNS::Bytes messageHash = RNS::Identity::full_hash(hashedPart);
    signedPart.append(messageHash);
    RNS::Identity source = RNS::Identity::recall(sourceHash);
    if (source && !source.validate(signature, signedPart)) {
        counters.rejected++;
        logf(1, "LXMF: dropped a message with an invalid signature");
        return;
    }
    const bool verified = (bool)source;
    const uint64_t id = messageId(messageHash);
    if (deliveredHas(id))
        return; // delivered before: proven again, shown once
    deliveredAdd(id);
    if (!verified) {
        requestSenderPath(sourceHash);
        if (signedPart.size() <= kUnverifiedBytesMax) {
            if (unverified.size() >= kUnverifiedMax)
                unverified.pop_front();
            unverified.push_back({sourceHash, signature, signedPart});
        }
        logf(1, "LXMF: a message from <%s>, not heard yet: shown as unverified; asked for its announce", sourceHash.toHex().c_str());
    }
    size_t used = 0U;
    if (payload.title[0] != '\0')
        used = (size_t)snprintf(inboundText, kInboundTextSize, "%s\n", payload.title);
    bool truncated = payload.truncated;
    jinx_lxmf_copy_text(payload.content, payload.content_len, &inboundText[used], kInboundTextSize - used, &truncated);
    std::string note;
    const bool fields = readFields(sourceHash.data(), payload.fields, payload.fields_len, id, note, verified);
    if (inboundText[0] == '\0' && note.empty() && fields) {
        /* Fields and nothing to read: a position (it has gone to the map), a telemetry request, an icon, a
         * ticket. What programs say to each other is not a message to show. */
        return;
    }
    if (!note.empty()) {
        const size_t have = strlen(inboundText);
        snprintf(inboundText + have, kInboundTextSize - have, "%s", have ? note.c_str() : note.c_str() + 1);
    }
    if (inboundText[0] == '\0')
        strcpy(inboundText, "(no text)");
    counters.received++;
    if (events.message)
        events.message(sourceHash.data(), inboundText, truncated, senderTimestampMs(payload.timestamp_s), verified);
}

/* Every packet that reaches the delivery destination is proven, as LXMF does (PROVE_ALL): the proof says the
 * packet arrived, not that its sender is known. */
bool provePacket(const RNS::Packet &)
{
    return true;
}

/* An opportunistic packet leaves the recipient hash out, since it is the destination the packet was
 * addressed to. */
void receivePacket(const RNS::Bytes &data, const RNS::Packet &)
{
    receiveMessage(data);
}

/* Over a link the whole message arrives, recipient hash first. This is how an LXMF client sends by default. */
void receiveWhole(const RNS::Bytes &data)
{
    if (data.size() <= JINX_LXMF_HASH_LEN || !inbound || data.mid(0U, JINX_LXMF_HASH_LEN) != inbound.hash())
        return;
    receiveMessage(data.mid(JINX_LXMF_HASH_LEN));
}

void receiveOverLink(const RNS::Bytes &data, const RNS::Packet &)
{
    receiveWhole(data);
}

/*
 * A message larger than one link packet comes as a resource, advertised first. One past the limit is told
 * so, which is what stops its sender trying again.
 */
void resourceAdvertised(const RNS::ResourceAdvertisement &advertisement)
{
    if (advertisement.get_data_size() <= kMessageMax)
        return;
    counters.rejected++;
    logf(1, "LXMF: refused a %u byte message", (unsigned)advertisement.get_data_size());
    try {
        RNS::Packet reject(advertisement.get_link(), advertisement.get_hash());
        reject.context(RNS::Type::Packet::RESOURCE_RCL);
        reject.send();
    } catch (const std::exception &failure) {
        logf(1, "LXMF: refusal not sent: %s", failure.what());
    }
}

bool resourceInProgress(const RNS::Resource &resource)
{
    if (!resource)
        return false;
    const auto status = resource.status();
    return status >= RNS::Type::Resource::QUEUED && status <= RNS::Type::Resource::ASSEMBLING;
}

void resourceStarted(const RNS::Resource &resource)
{
    if (resource.total_size() > kMessageMax) {
        RNS::Resource(resource).cancel();
        return;
    }
    for (RNS::Resource &slot : incomingResources) {
        if (!resourceInProgress(slot)) {
            slot = resource;
            return;
        }
    }
    logf(1, "LXMF: refused a transfer: %u already in progress", (unsigned)kIncomingResourcesMax);
    RNS::Resource(resource).cancel();
}

void resourceConcluded(const RNS::Resource &resource)
{
    if (resource.status() != RNS::Type::Resource::COMPLETE)
        return;
    receiveWhole(resource.data());
}

void linkEstablished(RNS::Link &link)
{
    RNS::Link *freeSlot = nullptr;
    for (RNS::Link &slot : inboundLinks) {
        if (!slot || slot.status() == RNS::Type::Link::CLOSED) {
            freeSlot = &slot;
            break;
        }
    }
    if (freeSlot == nullptr) {
        logf(1, "LXMF: closed an inbound link: %u already open", (unsigned)kInboundLinksMax);
        link.teardown();
        return;
    }
    *freeSlot = link;
    link.set_packet_callback(receiveOverLink);
    link.set_resource_strategy(RNS::Type::Link::ACCEPT_APP);
    link.set_resource_callback(resourceAdvertised);
    link.set_resource_started_callback(resourceStarted);
    link.set_resource_concluded_callback(resourceConcluded);
}

// ---------------------------------------------------------------------------------------------------------
// Sending
// ---------------------------------------------------------------------------------------------------------

void nodeProven();

void conclude(uint32_t id, Delivery state, const char *reason)
{
    if (!pending.active || pending.id != id)
        return;
    pending.active = false;
    /* Whatever was still being searched for this message is no longer wanted. */
    if (pending.stampSearching)
        stamper::messageStampDrop(kStampJobPeer);
    if (stampOpen)
        stamper::messageStampDrop(kStampJobNode);
    stampOpen = false;
    if (state == DELIVERED)
        counters.delivered++;
    else if (state == HELD) {
        counters.held++;
        nodeProven();
    }
    else
        counters.failed++;
    if (events.delivery)
        events.delivery(id, state, reason);
}

void reportSent()
{
    counters.sent++;
    if (!pending.reportedSent) {
        pending.reportedSent = true;
        if (events.delivery)
            events.delivery(pending.id, SENT, nullptr);
    }
}

/*
 * The message as its sender signs it: sender hash, signature, payload. An opportunistic packet carries
 * exactly this, and a link carries it with the recipient hash in front. Built from the time the message was
 * queued, so that every attempt is the same message to whoever receives two of them.
 */
bool buildMessage(RNS::Bytes &message, RNS::Bytes *messageHash = nullptr)
{
    const size_t room = pending.text.size() + 32U;
    RNS::Bytes payload;
    uint8_t *packed = payload.writable(room);
    if (packed == nullptr)
        return false;
    size_t payloadLen =
        jinx_lxmf_pack_payload((double)pending.timestampMs / 1000.0, "", pending.text.c_str(), packed, room);
    if (payloadLen == 0U)
        return false;
    if (pending.fields) {
        /* The payload ends with its fields, packed as an empty map: that byte makes way for the real ones. */
        payloadLen--;
    }
    payload.resize(payloadLen);
    if (pending.fields)
        payload.append(pending.fields);
    RNS::Bytes hashedPart(pending.destination);
    hashedPart.append(inbound.hash());
    hashedPart.append(payload);
    RNS::Bytes signedPart(hashedPart);
    const RNS::Bytes hash = RNS::Identity::full_hash(hashedPart);
    signedPart.append(hash);
    if (messageHash != nullptr)
        *messageHash = hash;
    message = inbound.hash();
    message.append(inbound.identity().sign(signedPart));
    if (pending.messageStamp && payload.size() > 0 && payload.data()[0] == 0x94) {
        /* The stamp is a fifth element of the payload, which the signature and the message ID do not
         * cover (LXMessage.pack). */
        const uint8_t head[3] = {0x95, 0xc4, (uint8_t)pending.messageStamp.size()};
        message.append(head, 1);
        message.append(payload.data() + 1, payload.size() - 1);
        message.append(head + 1, 2);
        message.append(pending.messageStamp);
    } else {
        message.append(payload);
    }
    return true;
}

/*
 * The stamp the recipient asks of every message, announced with its name (LXMF: stamp cost). A message
 * without it is thrown away by the recipient after the packet was proven, so it would show as delivered and
 * never be read. True when the message can go: the stamp is found, or a ticket of the recipient stands in
 * for it, or none is asked. False while the search runs (peerStampStep), or when the message was given up.
 */
bool messageStampSettled()
{
    if (pending.stampSettled)
        return true;
    if (pending.stampSearching)
        return false;
    /* What the recipient asks is in its announce; until that is heard nothing can be sent anyway. */
    if (!RNS::Identity::recall(pending.destination))
        return true;
    uint16_t cost = 0;
    bool modern = false;
    if (!peerStampCost(RNS::Identity::recall_app_data(pending.destination), cost, modern)) {
        pending.stampSettled = true;
        return true;
    }
    RNS::Bytes message, messageHash;
    if (!buildMessage(message, &messageHash)) {
        conclude(pending.id, FAILED, "could not be packed");
        return false;
    }
    if (const uint8_t *ticket = ticketFor(pending.destination)) {
        RNS::Bytes material(ticket, kTicketLen);
        material.append(messageHash);
        pending.messageStamp = RNS::Identity::truncated_hash(material);
        pending.stampSettled = true;
        logf(2, "LXMF: message 0x%08x: stamped with the recipient's ticket", (unsigned)pending.id);
        return true;
    }
    if (cost > kPeerStampCostMax) {
        conclude(pending.id, FAILED, "the recipient asks for too costly a stamp");
        return false;
    }
    peerStampBuilt = false;
    if (!peerStamp.start(messageHash.data(), messageHash.size(), modern ? 0U : kStampRoundsLegacy) ||
        !jinx_rns_random(peerStampCandidate, sizeof(peerStampCandidate))) {
        conclude(pending.id, FAILED, "stamp could not be made");
        return false;
    }
    stamps::target(cost, peerStampTarget);
    peerStampBeganMs = jinx_rns_uptime_ms();
    pending.stampSearching = true;
    logf(2, "LXMF: message 0x%08x: the recipient asks for a stamp worth %u.%u; searching", (unsigned)pending.id,
         (unsigned)(cost >> 8), (unsigned)((cost & 0xFFU) * 10U / 256U));
    return false;
}

/* Follows the search for the recipient's stamp, which the background worker does. Runs on every pass. */
void peerStampStep()
{
    if (!peerStampBuilt) {
        peerStampBuilt = peerStamp.build(kStampSliceRounds);
        return;
    }
    uint8_t found[STAMP_SIZE];
    if (stamper::messageStamp(kStampJobPeer, pending.id, peerStamp, peerStampTarget, peerStampCandidate, found) != stamper::READY)
        return;
    logf(2, "LXMF: message 0x%08x: stamp for the recipient found in %u s", (unsigned)pending.id,
         (unsigned)((jinx_rns_uptime_ms() - peerStampBeganMs) / 1000ULL));
    pending.messageStamp = RNS::Bytes(found, sizeof(found));
    pending.stampSearching = false;
    pending.stampSettled = true;
    lastProcessMs = 0;
}

RNS::Destination deliveryDestination(const RNS::Identity &peer)
{
    return RNS::Destination(peer, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, kAppName, kAspect);
}

/*
 * Returns false when this attempt could not be made. That is not a failure: the peer's identity arrives with
 * its announce and its path arrives with a path request, so an attempt that finds neither is simply early.
 * Only the attempt count ends a message.
 */
bool transmit()
{
    RNS::Identity peer = RNS::Identity::recall(pending.destination);
    if (!peer) {
        RNS::Transport::request_path(pending.destination);
        return false;
    }
    RNS::Bytes wire;
    if (!buildMessage(wire)) {
        conclude(pending.id, FAILED, "could not be packed");
        return false;
    }
    RNS::Destination out = deliveryDestination(peer);
    const uint32_t id = pending.id;
    RNS::Packet packet(out, wire);
    RNS::PacketReceipt receipt = packet.receipt_send();
    if (!receipt)
        return false; // no interface would take it; there may be one by the next try
    reportSent();
    receipt.set_timeout(kProofTimeoutSeconds);
    receipt.set_delivery_handler([id](const RNS::PacketReceipt &) { conclude(id, DELIVERED, nullptr); });
    /* No timeout handler: an opportunistic packet that draws no proof is not finished, it is unanswered,
     * and the next attempt is the answer. */
    return true;
}

/* One step of the outbound job without a link: try, then ask for a path, then distrust the path you have,
 * then give up. */
void processOpportunistic()
{
    const uint64_t now = jinx_rns_uptime_ms();
    if (pending.attempts > kMaxDeliveryAttempts) {
        /* Out of tries, but the last packet may still be proven. */
        if (pending.lastPacketMs == 0 || now > pending.lastPacketMs + (uint64_t)kProofTimeoutSeconds * 1000ULL)
            conclude(pending.id, FAILED, "no answer");
        return;
    }
    const bool hasPath = RNS::Transport::has_path(pending.destination);
    if (pending.attempts >= kMaxPathlessTries && !hasPath) {
        pending.attempts++;
        RNS::Transport::request_path(pending.destination);
        pending.nextAttemptMs = now + kPathRequestWaitMs;
        return;
    }
    if (pending.attempts == kMaxPathlessTries + 1U && hasPath) {
        /* Delivery keeps failing with a path in hand, so the path is the thing to doubt. */
        pending.attempts++;
        (void)RNS::Transport::expire_path(pending.destination);
        RNS::Transport::request_path(pending.destination);
        pending.nextAttemptMs = now + kPathRequestWaitMs;
        return;
    }
    if (now > pending.nextAttemptMs) {
        pending.attempts++;
        pending.nextAttemptMs = now + kDeliveryRetryWaitMs;
        if (transmit())
            pending.lastPacketMs = now;
    }
}

void dropLink()
{
    if (direct) {
        try {
            direct.teardown();
        } catch (const std::exception &failure) {
            logf(1, "LXMF: link not closed: %s", failure.what());
        }
    }
    direct = RNS::Link({RNS::Type::NONE});
    directPeer = RNS::Bytes();
    sendingResource = RNS::Bytes();
}

/* The outbound job waits out its interval; a link that has come up is what it was waiting for. */
void linkReady(RNS::Link &link)
{
    if (propagationLink && propagationLink.hash() == link.hash()) {
        logf(2, "LXMF: link to the propagation node up");
        lastProcessMs = 0;
        if (pending.active && pending.propagated && !pending.sending)
            pending.nextAttemptMs = 0;
        return;
    }
    if (direct && direct.hash() == link.hash()) {
        logf(2, "LXMF: link up");
        lastProcessMs = 0;
        /* The wait set when the link was asked for is for a link that does not come up; this one did. */
        if (pending.active && !pending.sending)
            pending.nextAttemptMs = 0;
    }
}

/* How a message sent as a resource ended. */
void resourceSent(const RNS::Resource &resource)
{
    if (!pending.active || !pending.sending || sendingResource != resource.hash())
        return;
    sendingResource = RNS::Bytes();
    if (resource.status() == RNS::Type::Resource::COMPLETE) {
        /* A propagation node holds it; only the recipient delivers. */
        conclude(pending.id, pending.propagated ? HELD : DELIVERED, nullptr);
        return;
    }
    pending.sending = false;
    pending.linkFailed = true;
    pending.nextAttemptMs = jinx_rns_uptime_ms() + kDeliveryRetryWaitMs;
}

/* The link would not take the message: count it as a failed try, so the next one opens a new link after the
 * usual wait. */
void linkSendFailed()
{
    pending.linkFailed = true;
    pending.nextAttemptMs = jinx_rns_uptime_ms() + kDeliveryRetryWaitMs;
}

/* Sends the message on the link that is up: in one packet if it fits, as a resource if it does not. */
void sendOverLink()
{
    RNS::Bytes message;
    if (!buildMessage(message)) {
        conclude(pending.id, FAILED, "could not be packed");
        return;
    }
    RNS::Bytes wire(pending.destination);
    wire.append(message);
    const uint32_t id = pending.id;
    if (wire.size() <= JINX_LXMF_LINK_PACKET_MAX) {
        RNS::Packet packet(direct, wire);
        RNS::PacketReceipt receipt = packet.receipt_send();
        if (!receipt) {
            linkSendFailed();
            return;
        }
        receipt.set_timeout(kProofTimeoutSeconds);
        receipt.set_delivery_handler([id](const RNS::PacketReceipt &) { conclude(id, DELIVERED, nullptr); });
        receipt.set_timeout_handler([id](const RNS::PacketReceipt &) {
            if (pending.active && pending.id == id) {
                pending.sending = false;
                pending.linkFailed = true;
            }
        });
    } else {
        RNS::Resource resource(wire, direct, true, false, resourceSent);
        if (!resource) {
            linkSendFailed();
            return;
        }
        sendingResource = resource.hash();
    }
    reportSent();
    pending.sending = true;
}

/*
 * One step of the outbound job: use the link to the peer if there is one, open one if there is a path, ask
 * for a path if there is not, and count the tries. A message that fits one packet is sent without a link
 * once the tries for one run out, which is what reaches a peer that can hear a packet and not hold a link.
 */
void processPropagated();

void processOutbound()
{
    if (!messageStampSettled())
        return;
    if (pending.propagated) {
        processPropagated();
        return;
    }
    if (pending.opportunistic) {
        processOpportunistic();
        return;
    }
    const uint64_t now = jinx_rns_uptime_ms();
    if (direct && (pending.linkFailed || directPeer != pending.destination))
        dropLink();
    pending.linkFailed = false;
    if (direct) {
        switch (direct.status()) {
        case RNS::Type::Link::ACTIVE:
            if (!pending.sending && now > pending.nextAttemptMs)
                sendOverLink();
            return;
        case RNS::Type::Link::CLOSED:
            dropLink();
            pending.sending = false;
            pending.nextAttemptMs = now + kDeliveryRetryWaitMs;
            return;
        default:
            return; // still being established
        }
    }
    if (now <= pending.nextAttemptMs)
        return;
    if (pending.attempts >= kMaxDeliveryAttempts) {
        /* A recipient that holds no link is likely away: a propagation node keeps the message for it, where
         * a lone packet would be lost. */
        if (propagationNode.destination) {
            logf(2, "LXMF: message 0x%08x: no link; it goes to the propagation node", (unsigned)pending.id);
            pending.propagated = true;
            pending.attempts = 0U;
            pending.nextAttemptMs = 0;
            processPropagated();
            return;
        }
        if (pending.text.size() + pending.fields.size() + pending.messageStamp.size() + kOverhead + 18U <= JINX_LXMF_PACKET_MAX) {
            logf(2, "LXMF: message 0x%08x: no link; sending it as single packets", (unsigned)pending.id);
            pending.opportunistic = true;
            pending.attempts = 0U;
            pending.nextAttemptMs = 0;
            processOpportunistic();
        } else {
            conclude(pending.id, FAILED, "no link");
        }
        return;
    }
    RNS::Identity peer = RNS::Identity::recall(pending.destination);
    const bool reachable = peer && RNS::Transport::has_path(pending.destination);
    if (reachable) {
        /* The key the link request opens with comes first; it does not count as a try. */
        const KeyState key = prepareLinkKey(pending.destination);
        if (key == KeyState::working)
            return;
        if (key == KeyState::refused) {
            conclude(pending.id, FAILED, "the peer asks for too costly a link");
            return;
        }
    }
    pending.attempts++;
    pending.nextAttemptMs = now + kDeliveryRetryWaitMs;
    if (!reachable) {
        logf(2, "LXMF: message 0x%08x: asking for a path (%s)", (unsigned)pending.id, peer ? "none known" : "peer not heard yet");
        RNS::Transport::request_path(pending.destination);
        pending.nextAttemptMs = now + kPathRequestWaitMs;
        return;
    }
    logf(2, "LXMF: message 0x%08x: opening a link, try %u", (unsigned)pending.id, (unsigned)pending.attempts);
    direct = RNS::Link(deliveryDestination(peer), linkReady);
    directPeer = pending.destination;
}

// ---------------------------------------------------------------------------------------------------------
// Propagation node: messages for whoever is away, and collecting what it holds for this device
// ---------------------------------------------------------------------------------------------------------

void dropPropagationLink()
{
    if (propagationLink) {
        try {
            propagationLink.teardown();
        } catch (const std::exception &failure) {
            logf(1, "LXMF: link not closed: %s", failure.what());
        }
    }
    propagationLink = RNS::Link({RNS::Type::NONE});
    propagationPeer = RNS::Bytes();
    if (pending.propagated)
        sendingResource = RNS::Bytes();
    if (pending.active && pending.propagated && pending.sending) {
        /* What was in flight went with the link: this try is over. */
        pending.sending = false;
        pending.nextAttemptMs = jinx_rns_uptime_ms() + kDeliveryRetryWaitMs;
    }
}

RNS::Destination propagationDestination(const RNS::Identity &node)
{
    return RNS::Destination(node, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, kAppName, kPropagationAspect);
}

void loadProvenNode()
{
    provenNode = RNS::Bytes();
    uint8_t hash[HASH_LEN];
    FILE *file = fopen(provenNodePath.c_str(), "rb");
    if (file != nullptr) {
        if (fread(hash, sizeof(hash), 1, file) == 1)
            provenNode = RNS::Bytes(hash, sizeof(hash));
        fclose(file);
    }
}

/* The node in use did what a propagation node does. */
void nodeProven()
{
    if (!propagationNode.destination || propagationNode.destination == provenNode)
        return;
    provenNode = propagationNode.destination;
    FILE *file = fopen(provenNodePath.c_str(), "wb");
    if (file != nullptr) {
        fwrite(provenNode.data(), 1, provenNode.size(), file);
        fclose(file);
    }
}

void usePropagationNode(const PropagationNode &node)
{
    if (node.destination != propagationNode.destination) {
        if (node.destination)
            logf(2, "LXMF: propagation node <%s>, %u hops, stamp cost %u.%u", node.destination.toHex().c_str(), (unsigned)node.hops,
                 (unsigned)(node.info.stamp_cost_fp >> 8), (unsigned)((node.info.stamp_cost_fp & 0xFFU) * 10U / 256U));
        else
            logf(2, "LXMF: no propagation node now");
    }
    propagationNode = node;
}

class PropagationAnnounces final : public RNS::AnnounceHandler
{
  public:
    PropagationAnnounces() : RNS::AnnounceHandler("lxmf.propagation") {}
    void received_announce(const RNS::Bytes &destinationHash, const RNS::Identity &, const RNS::Bytes &appData) override
    {
        jinx_lxmf_propagation_node_t info;
        if ((!setNode && !config.autoNode) || (setNode && destinationHash != setNode) ||
            !jinx_lxmf_parse_propagation_announce(appData.data(), appData.size(), &info))
            return;
        const uint8_t hops = RNS::Transport::hops_to(destinationHash);
        const bool current = propagationNode.destination == destinationHash;
        /* Among nodes picked from announces: the one that has worked before all others, and otherwise the
         * nearest whose stamp this device would make. A nearer node does not replace the proven one. */
        const bool proven = provenNode && destinationHash == provenNode;
        const bool currentProven = provenNode && propagationNode.destination == provenNode;
        const bool usable = setNode || info.stamp_cost_fp <= kStampCostAutoMax;
        if (!info.active || (current && !usable)) {
            if (current)
                usePropagationNode(PropagationNode());
        } else if (!usable) {
            return;
        } else if (current || !propagationNode.destination || (proven && !currentProven) ||
                   (!currentProven && hops < propagationNode.hops)) {
            PropagationNode node;
            node.destination = destinationHash;
            node.info = info;
            node.hops = hops;
            usePropagationNode(node);
        }
    }
};

/* A node that is set is the only one used. Until its announce is heard, it is asked for: a path request
 * brings back its announce data, which is all that choosing it needs. */
void followPropagationSetting()
{
    if (!setNode || propagationNode.destination == setNode)
        return;
    const RNS::Bytes appData = RNS::Identity::recall_app_data(setNode);
    jinx_lxmf_propagation_node_t info;
    if (appData && jinx_lxmf_parse_propagation_announce(appData.data(), appData.size(), &info) && info.active &&
        RNS::Transport::has_path(setNode)) {
        PropagationNode node;
        node.destination = setNode;
        node.info = info;
        node.hops = RNS::Transport::hops_to(setNode);
        usePropagationNode(node);
        return;
    }
    /* Asked only with an interface up (a request before that goes nowhere), a few times close together,
     * then every few minutes. */
    if (!anyInterfaceOnline())
        return;
    const uint64_t now = jinx_rns_uptime_ms();
    const uint64_t wait = setNodeRequests < 3 ? 20000ULL : kNodeRequestIntervalMs;
    if (setNodeRequestedMs == 0 || now - setNodeRequestedMs >= wait) {
        setNodeRequests++;
        setNodeRequestedMs = now ? now : 1;
        logf(2, "LXMF: asking for the propagation node set (%s)",
             !appData ? "never heard" : RNS::Transport::has_path(setNode) ? "its announce is not a propagation node's" : "no path");
        RNS::Transport::request_path(setNode);
    }
}

/* Encrypts the message for its recipient, as only the recipient may read what a propagation node holds, and
 * starts the search for its stamp. False while the recipient's identity, which the encryption needs, is asked for. */
bool preparePropagation()
{
    RNS::Identity peer = RNS::Identity::recall(pending.destination);
    if (!peer) {
        RNS::Transport::request_path(pending.destination);
        return false;
    }
    RNS::Bytes message;
    if (!buildMessage(message)) {
        conclude(pending.id, FAILED, "could not be packed");
        return false;
    }
    if (propagationNode.info.stamp_cost_fp > (setNode ? kStampCostMax : kStampCostAutoMax)) {
        conclude(pending.id, FAILED, "the propagation node asks for too costly a stamp");
        return false;
    }
    RNS::Bytes lxmfData(pending.destination);
    lxmfData.append(deliveryDestination(peer).encrypt(message));
    const RNS::Bytes transientId = RNS::Identity::full_hash(lxmfData);
    stampBuilt = false;
    /* A node on LXMF 1.3.2 checks against the transient ID itself; an older one against a workblock of a
     * thousand rounds expanded from it. */
    if (!stamp.start(transientId.data(), transientId.size(), propagationNode.info.modern ? 0U : STAMP_ROUNDS_PROPAGATION) ||
        !jinx_rns_random(stampCandidate, sizeof(stampCandidate))) {
        conclude(pending.id, FAILED, "stamp could not be made");
        return false;
    }
    stampOpen = true;
    stampBeganMs = jinx_rns_uptime_ms();
    stamps::target((uint16_t)propagationNode.info.stamp_cost_fp, stampTarget);
    logf(2, "LXMF: message 0x%08x: the propagation node asks for a stamp worth %u.%u; searching", (unsigned)pending.id,
         (unsigned)(propagationNode.info.stamp_cost_fp >> 8), (unsigned)((propagationNode.info.stamp_cost_fp & 0xFFU) * 10U / 256U));
    pending.propagationMessage = lxmfData;
    pending.attempts = 0U;
    return true;
}

/* One slice of the stamp search. Runs on every pass of the loop, not on the outbound job's interval. */
void stampStep()
{
    if (!stampBuilt) {
        stampBuilt = stamp.build(kStampSliceRounds);
        return;
    }
    uint8_t found[STAMP_SIZE];
    if (stamper::messageStamp(kStampJobNode, pending.id, stamp, stampTarget, stampCandidate, found) != stamper::READY)
        return;
    memcpy(stampCandidate, found, sizeof(found));
    logf(2, "LXMF: message 0x%08x: stamp for the propagation node found in %u s", (unsigned)pending.id,
         (unsigned)((jinx_rns_uptime_ms() - stampBeganMs) / 1000ULL));
    stampOpen = false;
    pending.propagationMessage.append(stampCandidate, sizeof(stampCandidate));
    pending.stamped = true;
    lastProcessMs = 0;
}

/* Gives the stamped message to the propagation node: in one packet if it fits, as a resource if it does not. */
void sendToPropagationNode()
{
    const RNS::Bytes &message = pending.propagationMessage;
    const size_t room = message.size() + 16U;
    RNS::Bytes wire;
    uint8_t *out = wire.writable(room);
    const size_t length = out == nullptr ? 0U
                                         : jinx_lxmf_pack_propagation((double)jinx_rns_time_ms() / 1000.0, message.data(),
                                                                      message.size(), out, room);
    if (length == 0U) {
        conclude(pending.id, FAILED, "could not be packed");
        return;
    }
    wire.resize(length);
    const uint32_t id = pending.id;
    if (wire.size() <= JINX_LXMF_LINK_PACKET_MAX) {
        RNS::Packet packet(propagationLink, wire);
        RNS::PacketReceipt receipt = packet.receipt_send();
        if (!receipt)
            return;
        receipt.set_timeout(kProofTimeoutSeconds);
        receipt.set_delivery_handler([id](const RNS::PacketReceipt &) { conclude(id, HELD, nullptr); });
        receipt.set_timeout_handler([id](const RNS::PacketReceipt &) {
            if (pending.active && pending.id == id) {
                pending.sending = false;
                pending.linkFailed = true;
            }
        });
    } else {
        RNS::Resource resource(wire, propagationLink, true, false, resourceSent);
        if (!resource)
            return;
        sendingResource = resource.hash();
    }
    reportSent();
    pending.sending = true;
}

/*
 * One step of a message going to a propagation node: encrypted for the recipient and stamped, then given to
 * the node over a link. A node that turns the stamp down closes the link, which this counts as a failed try.
 * Taken is all a sender learns: the node holds the message until the recipient asks for it.
 */
void processPropagated()
{
    const uint64_t now = jinx_rns_uptime_ms();
    if (!pending.propagationMessage) {
        if (now <= pending.nextAttemptMs)
            return;
        if (pending.attempts >= kMaxDeliveryAttempts) {
            conclude(pending.id, FAILED, "the peer is unknown");
            return;
        }
        pending.attempts++;
        pending.nextAttemptMs = now + kPathRequestWaitMs;
        (void)preparePropagation();
        return;
    }
    if (!pending.stamped)
        return;
    if (propagationLink && (pending.linkFailed || propagationPeer != propagationNode.destination))
        dropPropagationLink();
    pending.linkFailed = false;
    if (propagationLink) {
        switch (propagationLink.status()) {
        case RNS::Type::Link::ACTIVE:
            if (!pending.sending && now > pending.nextAttemptMs)
                sendToPropagationNode();
            return;
        case RNS::Type::Link::CLOSED:
            dropPropagationLink();
            pending.sending = false;
            pending.nextAttemptMs = now + kDeliveryRetryWaitMs;
            return;
        default:
            return; // still being established
        }
    }
    if (now <= pending.nextAttemptMs)
        return;
    if (!propagationNode.destination) {
        conclude(pending.id, FAILED, "no propagation node to hold it");
        return;
    }
    if (pending.propagationMessage.size() + 32U > (size_t)propagationNode.info.transfer_limit_kb * 1000U) {
        conclude(pending.id, FAILED, "too long for the propagation node");
        return;
    }
    if (pending.attempts >= kMaxDeliveryAttempts) {
        conclude(pending.id, FAILED, "the propagation node did not take it");
        return;
    }
    RNS::Identity node = RNS::Identity::recall(propagationNode.destination);
    const bool reachable = node && RNS::Transport::has_path(propagationNode.destination);
    if (reachable) {
        const KeyState key = prepareLinkKey(propagationNode.destination);
        if (key == KeyState::working)
            return;
        if (key == KeyState::refused) {
            conclude(pending.id, FAILED, "the propagation node asks for too costly a link");
            return;
        }
    }
    pending.attempts++;
    pending.nextAttemptMs = now + kDeliveryRetryWaitMs;
    if (!reachable) {
        RNS::Transport::request_path(propagationNode.destination);
        pending.nextAttemptMs = now + kPathRequestWaitMs;
        return;
    }
    propagationLink = RNS::Link(propagationDestination(node), linkReady);
    propagationPeer = propagationNode.destination;
}

/* Ends a collection; a null result is one that went as it should. */
void finishSync(const char *result)
{
    const bool more = result == nullptr && syncState.more && ++syncState.rounds < kSyncRoundsMax;
    if (!more)
        syncState.rounds = 0U;
    syncState.step = SyncStep::idle;
    syncState.request = RNS::Bytes();
    syncResult = result != nullptr ? result : "done";
    if (result != nullptr)
        logf(1, "LXMF: collection: %s", result);
    if (more)
        syncRequested = true;
}

void syncAnswered(const RNS::RequestReceipt &receipt);
void syncFailed(const RNS::RequestReceipt &receipt);

bool sendSyncRequest(const uint8_t *packed, size_t length)
{
    const RNS::RequestReceipt receipt =
        propagationLink.request(RNS::Bytes(kSyncPath), RNS::Bytes(packed, length), syncAnswered, syncFailed);
    if (!receipt)
        return false;
    syncState.request = receipt.request_id();
    return true;
}

/* What the node holds: ask for it. */
void syncListed(const jinx_lxmf_blob_t *items, size_t count)
{
    syncState.listed = count;
    if (count == 0U) {
        finishSync(nullptr);
        return;
    }
    uint8_t wants[kSyncBatch * JINX_LXMF_TRANSIENT_ID_LEN];
    size_t wantCount = 0U;
    for (size_t i = 0; i < count && i < kSyncBatch; i++) {
        if (items[i].len == JINX_LXMF_TRANSIENT_ID_LEN) {
            memcpy(&wants[wantCount * JINX_LXMF_TRANSIENT_ID_LEN], items[i].data, JINX_LXMF_TRANSIENT_ID_LEN);
            wantCount++;
        }
    }
    uint8_t packed[sizeof(wants) + 16U];
    const uint8_t none = 0U;
    const size_t length = jinx_lxmf_pack_sync_request(wants, wantCount, &none, 0U, kSyncLimitKb, packed, sizeof(packed));
    if (length == 0U || !sendSyncRequest(packed, length)) {
        finishSync("the request could not be sent");
        return;
    }
    syncState.step = SyncStep::getting;
}

/* The messages, as the node holds them: recipient hash, then encrypted for the recipient. Each that arrived
 * is named in haves, so the node deletes it. */
void syncReceived(const jinx_lxmf_blob_t *items, size_t count)
{
    uint8_t haves[kSyncBatch * JINX_LXMF_TRANSIENT_ID_LEN];
    size_t haveCount = 0U;
    for (size_t i = 0; i < count && i < kSyncBatch; i++) {
        const RNS::Bytes lxmfData(items[i].data, items[i].len);
        if (lxmfData.size() > JINX_LXMF_HASH_LEN && lxmfData.mid(0U, JINX_LXMF_HASH_LEN) == inbound.hash()) {
            const RNS::Bytes plain = inbound.decrypt(lxmfData.mid(JINX_LXMF_HASH_LEN));
            if (plain) {
                const uint32_t before = counters.received;
                receiveMessage(plain);
                counters.collected += counters.received - before;
            }
        }
        memcpy(&haves[haveCount * JINX_LXMF_TRANSIENT_ID_LEN], RNS::Identity::full_hash(lxmfData).data(),
               JINX_LXMF_TRANSIENT_ID_LEN);
        haveCount++;
    }
    syncState.more = haveCount > 0U && count > 0U && syncState.listed > count;
    if (haveCount > 0U) {
        uint8_t packed[sizeof(haves) + 16U];
        const size_t length = jinx_lxmf_pack_sync_request(nullptr, 0U, haves, haveCount, 0U, packed, sizeof(packed));
        /* Unanswered, as the LXMF router sends it: a node that missed it offers the same messages again, and
         * they are taken once. */
        if (length > 0U)
            (void)propagationLink.request(RNS::Bytes(kSyncPath), RNS::Bytes(packed, length));
    }
    finishSync(nullptr);
}

void syncAnswered(const RNS::RequestReceipt &receipt)
{
    if (!syncState.request || syncState.request != receipt.request_id())
        return;
    syncState.request = RNS::Bytes();
    const RNS::Bytes response = receipt.get_response();
    jinx_lxmf_blob_t items[kSyncBatch];
    size_t count = 0U;
    uint32_t error = 0U;
    if (!jinx_lxmf_parse_sync_response(response.data(), response.size(), items, kSyncBatch, &count, &error))
        finishSync("the node's answer was not understood");
    else if (error == JINX_LXMF_SYNC_NO_IDENTITY)
        finishSync("the node did not learn who was asking");
    else if (error == JINX_LXMF_SYNC_NO_ACCESS)
        finishSync("the node refused this identity");
    else if (error != 0U)
        finishSync("the node refused the request");
    else if (syncState.step == SyncStep::listing) {
        nodeProven();
        syncListed(items, count);
    }
    else
        syncReceived(items, count);
}

/* No answer in time: ask again, on a new link if this one has gone. */
void syncFailed(const RNS::RequestReceipt &receipt)
{
    if (!syncState.request || syncState.request != receipt.request_id())
        return;
    syncState.request = RNS::Bytes();
    if (++syncState.tries > kMaxDeliveryAttempts) {
        finishSync("the node did not answer");
        return;
    }
    syncState.step = SyncStep::linking;
}

/* One step of collecting from the propagation node: unasked every so often, or when asked. The link is the
 * one messages go to the node on, opened here if there is none. */
void processSync()
{
    const uint64_t now = jinx_rns_uptime_ms();
    if (syncState.step == SyncStep::idle) {
        const bool asked = syncRequested;
        syncRequested = false;
        if (!propagationNode.destination) {
            if (asked)
                syncResult = setNode || config.autoNode ? "no propagation node heard" : "no propagation node set";
            return;
        }
        /* Unasked, only from a node that was set by hand. */
        const bool due = config.syncSeconds != 0 && setNode &&
                         (syncState.lastMs == 0 || now - syncState.lastMs >= (uint64_t)config.syncSeconds * 1000ULL);
        if (!asked && !due)
            return;
        const uint8_t rounds = syncState.rounds;
        syncState = Sync();
        syncState.rounds = rounds;
        syncState.lastMs = now ? now : 1;
        syncState.step = SyncStep::linking;
        syncState.deadlineMs = now + kSyncDeadlineMs;
        syncResult = "collecting";
    }
    if (now > syncState.deadlineMs) {
        finishSync("the node did not answer in time");
        return;
    }
    const bool linkUp = propagationLink && propagationLink.status() == RNS::Type::Link::ACTIVE;
    if (syncState.step != SyncStep::linking) {
        if (linkUp)
            return; // awaiting the answer
        syncState.request = RNS::Bytes();
        syncState.step = SyncStep::linking;
    }
    if (propagationLink && propagationPeer != propagationNode.destination)
        dropPropagationLink();
    if (linkUp) {
        propagationLink.identify(identity);
        uint8_t packed[8];
        const size_t length = jinx_lxmf_pack_sync_request(nullptr, 0U, nullptr, 0U, 0U, packed, sizeof(packed));
        if (sendSyncRequest(packed, length))
            syncState.step = SyncStep::listing;
        return;
    }
    if (propagationLink) {
        if (propagationLink.status() != RNS::Type::Link::CLOSED)
            return; // still being established
        dropPropagationLink();
    }
    if (now <= syncState.nextTryMs)
        return;
    if (syncState.tries >= kMaxDeliveryAttempts) {
        finishSync("no link to the propagation node");
        return;
    }
    RNS::Identity node = RNS::Identity::recall(propagationNode.destination);
    const bool reachable = node && RNS::Transport::has_path(propagationNode.destination);
    if (reachable) {
        const KeyState key = prepareLinkKey(propagationNode.destination);
        if (key == KeyState::working)
            return;
        if (key == KeyState::refused) {
            finishSync("the node asks for too costly a link");
            return;
        }
    }
    syncState.tries++;
    syncState.nextTryMs = now + kDeliveryRetryWaitMs;
    if (!reachable) {
        RNS::Transport::request_path(propagationNode.destination);
        syncState.nextTryMs = now + kPathRequestWaitMs;
        return;
    }
    propagationLink = RNS::Link(propagationDestination(node), linkReady);
    propagationPeer = propagationNode.destination;
}

void startNext()
{
    if (queue.empty())
        return;
    Outgoing next = queue.front();
    queue.pop_front();
    pending = Pending();
    pending.active = true;
    pending.id = next.id;
    pending.timestampMs = next.timestampMs;
    pending.destination = next.destination;
    pending.text = next.text;
    pending.fields = next.fields;
    processOutbound();
}

void tickMessages()
{
    const uint64_t now = jinx_rns_uptime_ms();
    if (pending.active && pending.propagated && stampOpen)
        stampStep();
    if (pending.active && pending.stampSearching)
        peerStampStep();
    /* A link waiting for its key is looked at again shortly: the key takes about a second to find. */
    const uint64_t interval = linkKeyWanted ? kKeyPollMs : kProcessingIntervalMs;
    if (lastProcessMs != 0 && now - lastProcessMs < interval && !(queue.size() && !pending.active))
        return;
    linkKeyWanted = false;
    lastProcessMs = now ? now : 1;
    try {
        if (pending.active)
            processOutbound();
        if (!pending.active)
            startNext();
        if (!pending.active && direct &&
            (direct.status() == RNS::Type::Link::CLOSED || direct.no_data_for() > kLinkIdleSeconds))
            dropLink();
        followPropagationSetting();
        processSync();
        if (!pending.active && syncState.step == SyncStep::idle && propagationLink &&
            (propagationLink.status() == RNS::Type::Link::CLOSED || propagationLink.no_data_for() > kLinkIdleSeconds))
            dropPropagationLink();
    } catch (const std::exception &failure) {
        logf(0, "LXMF: %s", failure.what());
        counters.exceptions++;
        if (pending.active) {
            /* Often passing (no interface up yet): count it as a try, and let the tries run out as for any
             * other failure. */
            if (pending.propagated)
                dropPropagationLink();
            else
                dropLink();
            pending.sending = false;
            pending.attempts++;
            pending.nextAttemptMs = jinx_rns_uptime_ms() + kDeliveryRetryWaitMs;
        }
    }
}

/* Undoes start, completed or not. */
void teardown()
{
    try {
        dropLink();
        dropPropagationLink();
        RNS::Transport::set_path_request_stamper(nullptr);
        stamper::stop();
        for (LinkKey &key : linkKeys)
            key = LinkKey();
        linkKeyWanted = false;
        stampOpen = false;
        syncState = Sync();
        if (tcpInterface) {
            tcpInterface.stop();
            RNS::Transport::deregister_interface(tcpInterface);
        }
        if (loraInterface) {
            loraInterface.stop();
            RNS::Transport::deregister_interface(loraInterface);
        }
        /* Transport keeps a destination until it is told otherwise, and refuses the same one twice. */
        if (inbound)
            RNS::Transport::deregister_destination(inbound);
    } catch (const std::exception &failure) {
        logf(0, "Reticulum: teardown failed: %s", failure.what());
        counters.exceptions++;
    }
    tcpInterface.clear();
    tcpImpl = nullptr;
    loraInterface.clear();
    loraImpl = nullptr;
    inbound = RNS::Destination({RNS::Type::NONE});
}

} // namespace

// ---------------------------------------------------------------------------------------------------------
// The surface
// ---------------------------------------------------------------------------------------------------------

bool start(const Config &wanted, const Events &handlers, const uint8_t *key, uint8_t identityOut[IDENTITY_LEN],
           bool *created)
{
    if (isRunning)
        return false;
    events = handlers;
    config = wanted;
    config.name[NAME_LIMIT] = '\0';
    cutName(config.name);
    if (created)
        *created = false;
    try {
        if (!instanceCreated) {
            RNS::set_log_callback(logBridge);
            RNS::loglevel(RNS::LOG_NOTICE);
            mkdir(config.storage, 0775);
            /* A handle to shared state: Reticulum keeps its own copy. */
            microStore::FileSystem filesystem = microStore::Adapters::UniversalFileSystem(config.storage);
            if (!filesystem.init()) {
                logf(0, "Reticulum: cannot use %s", config.storage);
                return false;
            }
            RNS::Utilities::OS::register_filesystem(filesystem);
            RNS::Reticulum::storagepath("");
            reticulum = RNS::Reticulum();
            reticulum.transport_enabled(config.transport); // off: a leaf, which does not forward other people's traffic
            reticulum.probe_destination_enabled(false);
            reticulum.start();
            instanceCreated = true;
        }
        identity = RNS::Identity(false);
        if (key == nullptr || !identity.load_private_key(RNS::Bytes(key, IDENTITY_LEN))) {
            if (key != nullptr)
                logf(0, "Reticulum: the stored identity is not usable; a new one is made");
            identity = RNS::Identity();
            if (created)
                *created = true;
        }
        const RNS::Bytes privateKey = identity.get_private_key();
        if (privateKey.size() != IDENTITY_LEN)
            return false;
        memcpy(identityOut, privateKey.data(), IDENTITY_LEN);

        if (!announceHandler) {
            announceHandler = std::make_shared<DeliveryAnnounces>();
            RNS::Transport::register_announce_handler(announceHandler);
        }
        if (!propagationHandler) {
            propagationHandler = std::make_shared<PropagationAnnounces>();
            RNS::Transport::register_announce_handler(propagationHandler);
        }
        deliveredPath = std::string(config.storage) + "/lxmf_delivered.bin";
        deliveredLoad();
        extrasPath = std::string(config.storage) + "/peer_extras.bin";
        loadExtras();
        provenNodePath = std::string(config.storage) + "/pnode_proven.bin";
        loadProvenNode();
        setNode = RNS::Bytes();
        if (strlen(config.propagationNode) == 2 * HASH_LEN)
            setNode.assignHex(config.propagationNode);
        setNodeRequestedMs = 0;
        setNodeRequests = 0;
        propagationNode = PropagationNode();
        syncRequested = false;
        syncResult = "";
        inbound = RNS::Destination(identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, kAppName, kAspect);
        inbound.set_packet_callback(receivePacket);
        inbound.set_link_established_callback(linkEstablished);
        inbound.set_proof_strategy(RNS::Type::Destination::PROVE_APP);
        inbound.set_proof_requested_callback(provePacket);
        inbound.set_default_app_data(announceData());
        announceStampPath = std::string(config.storage) + "/announce_stamp.bin";
        beginAnnounceStamp();
        RNS::Transport::set_path_request_stamper(stampPathRequest);

        /* The radio first: it is the one that can refuse. A build or a board without one goes on without. */
        if (config.lora) {
            loraImpl = new LoraInterface(config.profile);
            loraImpl->access.set(config.loraNetwork, config.loraPassphrase, 8);
            loraInterface = loraImpl;
            loraInterface.mode(RNS::Type::Interface::MODE_FULL);
            RNS::Transport::register_interface(loraInterface);
            if (!loraInterface.start())
                logf(1, "Reticulum: the LoRa radio did not start; it is tried again");
        }
        if (config.tcpHost[0] != '\0' && config.tcpPort != 0) {
            tcpImpl = new TcpInterface(config.tcpHost, config.tcpPort);
            tcpImpl->access.set(config.tcpNetwork, config.tcpPassphrase, 16);
            tcpInterface = tcpImpl;
            tcpInterface.mode(RNS::Type::Interface::MODE_FULL);
            RNS::Transport::register_interface(tcpInterface);
            tcpInterface.start();
        }
    } catch (const std::exception &failure) {
        logf(0, "Reticulum: start failed: %s", failure.what());
        counters.exceptions++;
        teardown();
        return false;
    }
    pending = Pending();
    wasOnline = false;
    announceRequested = false;
    isRunning = true;
    return true;
}

void stop()
{
    if (!isRunning)
        return;
    isRunning = false;
    if (pending.active && events.delivery)
        events.delivery(pending.id, FAILED, "stopped");
    for (const Outgoing &waiting : queue) {
        if (events.delivery)
            events.delivery(waiting.id, FAILED, "stopped");
    }
    queue.clear();
    pending = Pending();
    persist();
    teardown();
}

bool running()
{
    return isRunning;
}

void loop()
{
    if (!isRunning)
        return;
    try {
        reticulum.loop();
        followAnnounceStamp();
        sendStampedPathRequests();
        if (RNS::Identity::extras_changed())
            extrasDirty = true;
        if (extrasDirty && (extrasSavedMs == 0 || jinx_rns_uptime_ms() > extrasSavedMs + kExtrasSaveGapMs))
            saveExtras();
        if (deliveredDirty && jinx_rns_uptime_ms() >= deliveredSavedMs + kDeliveredSaveGapMs)
            deliveredSave();
        /* An announce before an interface is up has nowhere to go. */
        const bool online = anyInterfaceOnline();
        const uint64_t nowMs = jinx_rns_uptime_ms();
        if (online && !wasOnline) {
            /* An interface that comes back announces at once: the first time, when the last announce is a
             * while ago, and once in any such while even when it is not (a server that was restarted has
             * to learn the way here again). A connection that keeps dropping gets no more than that: its
             * further announces wait until the while is over, and then one goes out. */
            if (lastAnnounceMs == 0 || nowMs - lastAnnounceMs >= kReconnectAnnounceGapMs) {
                announceRequested = true;
            } else if (reconnectFreeAtMs == 0 || nowMs >= reconnectFreeAtMs) {
                announceRequested = true;
                reconnectFreeAtMs = nowMs + kReconnectAnnounceGapMs;
            } else {
                reconnectAnnounceAtMs = reconnectFreeAtMs;
            }
        }
        if (reconnectAnnounceAtMs != 0 && nowMs >= reconnectAnnounceAtMs) {
            reconnectAnnounceAtMs = 0;
            reconnectFreeAtMs = nowMs + kReconnectAnnounceGapMs;
            announceRequested = true;
        }
        wasOnline = online;
        if (online && config.announceSeconds != 0 &&
            jinx_rns_uptime_ms() - lastAnnounceMs > (uint64_t)config.announceSeconds * 1000ULL)
            announceRequested = true;
        if (announceRequested && online) {
            announceRequested = false;
            announceNow();
        }
    } catch (const std::exception &failure) {
        logf(0, "Reticulum: %s", failure.what());
        counters.exceptions++;
    }
    tickMessages();
}

bool send(const uint8_t to[HASH_LEN], const char *text, uint32_t id)
{
    if (!isRunning || text == nullptr || queue.size() >= kQueueMax)
        return false;
    Outgoing out;
    out.id = id;
    out.destination = RNS::Bytes(to, HASH_LEN);
    out.text = text;
    out.timestampMs = jinx_rns_time_ms();
    int32_t lat = 0, lon = 0, alt = 0;
    uint32_t fixed = 0;
    if (config.sharePosition && jinx_rns_own_position(&lat, &lon, &alt, &fixed)) {
        /* Fields {telemetry: {time, location: [latitude, longitude, altitude, speed, bearing, accuracy,
         * time of the fix]}} as Sideband packs them. */
        const uint32_t now = (uint32_t)(out.timestampMs / 1000ULL);
        uint8_t t[64];
        size_t n = 0;
        auto be32 = [&t, &n](uint32_t v) { t[n++] = (uint8_t)(v >> 24); t[n++] = (uint8_t)(v >> 16); t[n++] = (uint8_t)(v >> 8); t[n++] = (uint8_t)v; };
        auto bin4 = [&t, &n, &be32](uint32_t v) { t[n++] = 0xc4; t[n++] = 4; be32(v); };
        t[n++] = 0x82;
        t[n++] = 0x01;
        t[n++] = 0xce;
        be32(now);
        t[n++] = 0x02;
        t[n++] = 0x97;
        bin4((uint32_t)(lat / 10));
        bin4((uint32_t)(lon / 10));
        bin4((uint32_t)(alt * 100));
        bin4(0);
        bin4(0);
        t[n++] = 0xc4;
        t[n++] = 2;
        t[n++] = 0;
        t[n++] = 0;
        t[n++] = 0xce;
        be32(fixed ? fixed : now);
        uint8_t head[4] = {0x81, 0x02, 0xc4, (uint8_t)n};
        out.fields = RNS::Bytes(head, sizeof(head));
        out.fields.append(t, n);
    }
    queue.push_back(out);
    return true;
}

void announce()
{
    announceRequested = true;
}

void setName(const char *name)
{
    strncpy(config.name, name ? name : "", NAME_LIMIT);
    config.name[NAME_LIMIT] = '\0';
    cutName(config.name);
    if (isRunning)
        announceRequested = true;
}

void setSharePosition(bool share)
{
    config.sharePosition = share;
}

void status(Status &out)
{
    out = counters;
    out.running = isRunning;
    out.queued = (uint8_t)(queue.size() + (pending.active ? 1 : 0));
    out.syncResult = syncResult;
    out.propagationNode[0] = '\0';
    if (propagationNode.destination) {
        strncpy(out.propagationNode, propagationNode.destination.toHex().c_str(), sizeof(out.propagationNode) - 1);
        out.propagationNode[sizeof(out.propagationNode) - 1] = '\0';
        out.propagationHops = propagationNode.hops;
        out.propagationProven = provenNode && propagationNode.destination == provenNode;
        out.propagationCost = (propagationNode.info.stamp_cost_fp + 255U) / 256U;
    }
    strncpy(out.tcpHost, config.tcpHost, sizeof(out.tcpHost) - 1);
    out.tcpPort = config.tcpPort;
    try {
        if (inbound)
            memcpy(out.address, inbound.hash().data(), HASH_LEN);
        if (identity)
            memcpy(out.identityHash, identity.hash().data(), HASH_LEN);
        out.tcpOnline = tcpInterface && tcpInterface.online();
        out.loraOnline = loraInterface && loraInterface.online();
        if (tcpImpl)
            out.tcpConnects = tcpImpl->connects();
        if (loraImpl) {
            out.loraHeard = loraImpl->heard();
            out.loraRssi = loraImpl->rssi();
            out.loraSnr = loraImpl->snr();
            out.loraCrcErrors = loraImpl->crcErrors();
            out.loraSendErrors = loraImpl->sendErrors();
            out.loraAirtimeHeld = loraImpl->airtimeHeld();
            out.loraAirtimeUsed = (uint8_t)((loraImpl->airtimeUsedMs() + 35999U) / 36000U);
        }
        out.paths = (uint32_t)RNS::Transport::new_path_table().size();
        out.linkRequestsDropped = RNS::Link::requests_dropped();
        stamper::AnnounceState stampState;
        stamper::announceState(stampState);
        out.stampValue = stampState.have ? stampState.value : 0;
        out.stampWorking = stampState.working;
        out.stampTries = stampState.attempts;
    } catch (const std::exception &) {
    }
}

bool pathTo(const uint8_t hash[HASH_LEN], uint8_t *hops)
{
    if (!isRunning)
        return false;
    try {
        const RNS::Bytes destination(hash, HASH_LEN);
        if (!RNS::Transport::has_path(destination))
            return false;
        if (hops)
            *hops = RNS::Transport::hops_to(destination);
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

void requestPath(const uint8_t hash[HASH_LEN])
{
    if (!isRunning)
        return;
    try {
        RNS::Transport::request_path(RNS::Bytes(hash, HASH_LEN));
    } catch (const std::exception &failure) {
        logf(1, "Reticulum: path not asked for: %s", failure.what());
    }
}

size_t paper(const uint8_t to[HASH_LEN], const char *text, char *out, size_t capacity)
{
    if (!isRunning || text == nullptr || out == nullptr)
        return 0;
    try {
        const RNS::Bytes destination(to, HASH_LEN);
        RNS::Identity peer = RNS::Identity::recall(destination);
        if (!peer) {
            RNS::Transport::request_path(destination);
            return 0;
        }
        /* The message as buildMessage makes it, for a destination and a text of its own. */
        const size_t room = strlen(text) + 32U;
        RNS::Bytes payload;
        uint8_t *packed = payload.writable(room);
        const size_t payloadLen = jinx_lxmf_pack_payload((double)jinx_rns_time_ms() / 1000.0, "", text, packed, room);
        if (payloadLen == 0U)
            return 0;
        payload.resize(payloadLen);
        RNS::Bytes hashedPart(destination);
        hashedPart.append(inbound.hash());
        hashedPart.append(payload);
        RNS::Bytes signedPart(hashedPart);
        signedPart.append(RNS::Identity::full_hash(hashedPart));
        RNS::Bytes message(inbound.hash());
        message.append(inbound.identity().sign(signedPart));
        message.append(payload);
        /* On paper: the recipient's address in the clear, the rest readable by the recipient alone. */
        RNS::Bytes data(destination);
        data.append(deliveryDestination(peer).encrypt(message));
        static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
        const size_t need = 6 + (data.size() * 4 + 2) / 3 + 1;
        if (need > capacity)
            return 0;
        size_t n = 0;
        memcpy(out, "lxm://", 6);
        n = 6;
        const uint8_t *d = data.data();
        for (size_t i = 0; i < data.size(); i += 3) {
            const size_t left = data.size() - i;
            const uint32_t group = ((uint32_t)d[i] << 16) | (left > 1 ? (uint32_t)d[i + 1] << 8 : 0) | (left > 2 ? d[i + 2] : 0);
            out[n++] = digits[(group >> 18) & 63];
            out[n++] = digits[(group >> 12) & 63];
            if (left > 1)
                out[n++] = digits[(group >> 6) & 63];
            if (left > 2)
                out[n++] = digits[group & 63];
        }
        out[n] = '\0';
        return n;
    } catch (const std::exception &failure) {
        logf(1, "LXMF: paper message not made: %s", failure.what());
        return 0;
    }
}

void collect()
{
    if (isRunning) {
        syncRequested = true;
        lastProcessMs = 0;
    }
}

uint32_t announcesSent()
{
    return counters.announcesSent;
}

void persist()
{
    if (!instanceCreated)
        return;
    try {
        if (RNS::Identity::extras_changed() || extrasDirty)
            saveExtras();
        if (deliveredDirty)
            deliveredSave();
        RNS::Transport::persist_data();
    } catch (const std::exception &failure) {
        logf(0, "Reticulum: not saved: %s", failure.what());
        counters.exceptions++;
    }
}

} // namespace jinxrns
