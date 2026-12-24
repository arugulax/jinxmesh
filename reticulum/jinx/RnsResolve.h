#pragma once

/*
 * A host name looked up off the main loop, for the TCP interface: a lookup that does not answer must not hold
 * up the radio and everything else on the loop for seconds at every reconnect.
 *
 *  - ESP32: lwIP's own resolver, started inside the TCP/IP core (tcpip_api_call, as the Arduino core enters
 *    lwIP) without waiting; the answer comes in a callback on the TCP/IP thread.
 *  - Elsewhere (the Linux simulator): getaddrinfo() on a detached thread.
 *
 * Either may answer after the interface that asked is gone, or never. What they write into is shared and
 * outlives both sides, and each lookup has its own, so a late answer lands in a lookup nobody reads any more.
 * IPv4 only, as the interface connects.
 */

#include <atomic>
#include <memory>
#include <new>
#include <stdint.h>
#include <string.h>
#include <string>

#if defined(ESP32)
#include <esp_netif.h>
#include <lwip/dns.h>
#include <lwip/inet.h>
#include <lwip/ip_addr.h>
#include <lwip/priv/tcpip_priv.h>
#include <lwip/sockets.h>
#include <lwip/tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#endif

namespace jinxrns
{

class HostLookup
{
  public:
    enum class Result { None, Pending, Found, Failed };

    /* An address written as one needs no lookup. `address` in network byte order. */
    static bool literal(const char *host, uint32_t *address)
    {
        struct in_addr parsed;
        if (!host || inet_pton(AF_INET, host, &parsed) != 1)
            return false;
        *address = parsed.s_addr;
        return true;
    }

    /* Starts a lookup; false when it could not be started (no memory, no thread, a name lwIP refuses). Any
     * lookup before it is dropped. */
    bool start(const char *host)
    {
        shared_.reset();
        if (!host || !host[0] || strlen(host) > 253)
            return false;
        std::shared_ptr<Shared> shared(new (std::nothrow) Shared());
        if (!shared)
            return false;
#if defined(ESP32)
        static bool netifReady = false;
        if (!netifReady) {
            esp_netif_init(); // brings the TCP/IP core up if nothing has yet; nothing when it is up
            netifReady = true;
        }
        /* The callback's own reference: whoever finishes last frees the shared state. */
        auto *hold = new (std::nothrow) std::shared_ptr<Shared>(shared);
        if (!hold)
            return false;
        Call call = {};
        call.host = host;
        call.hold = hold;
        const err_t err = tcpip_api_call(&HostLookup::startInCore, &call.base);
        if (err != ERR_OK && err != ERR_INPROGRESS)
            return false; // `hold` was freed in startInCore
#else
        std::string name(host);
#if defined(__cpp_exceptions)
        try {
            std::thread(&HostLookup::resolveOnThread, shared, std::move(name)).detach();
        } catch (...) {
            return false;
        }
#else
        std::thread(&HostLookup::resolveOnThread, shared, std::move(name)).detach();
#endif
#endif
        shared_ = shared;
        return true;
    }

    /* Where the lookup stands; `address` is set when Found. */
    Result poll(uint32_t *address) const
    {
        if (!shared_)
            return Result::None;
        const int state = shared_->state.load(std::memory_order_acquire);
        if (state == kFound) {
            *address = shared_->address;
            return Result::Found;
        }
        return state == kFailed ? Result::Failed : Result::Pending;
    }

    /* Drops the lookup; an answer still to come is thrown away. */
    void reset() { shared_.reset(); }

  private:
    static constexpr int kPending = 0, kFound = 1, kFailed = 2;
    struct Shared {
        std::atomic<int> state{kPending};
        uint32_t address = 0; // written before state says Found
    };

    static void finish(Shared &shared, bool found, uint32_t address)
    {
        if (found)
            shared.address = address;
        shared.state.store(found ? kFound : kFailed, std::memory_order_release);
    }

#if defined(ESP32)
    struct Call {
        struct tcpip_api_call_data base; // first: lwIP hands this back
        const char *host;
        std::shared_ptr<Shared> *hold;
    };

    /* Runs inside the TCP/IP core. ERR_INPROGRESS: the callback owns `hold` and may already have run (lwIP
     * answers at once when it has no DNS server), so `hold` is not touched after it. */
    static err_t startInCore(struct tcpip_api_call_data *data)
    {
        Call *call = reinterpret_cast<Call *>(data);
        ip_addr_t address;
        memset(&address, 0, sizeof(address));
#if LWIP_IPV4 && LWIP_IPV6
        const err_t err = dns_gethostbyname_addrtype(call->host, &address, &HostLookup::found, call->hold, LWIP_DNS_ADDRTYPE_IPV4);
#else
        const err_t err = dns_gethostbyname(call->host, &address, &HostLookup::found, call->hold);
#endif
        if (err == ERR_INPROGRESS)
            return err;
        std::shared_ptr<Shared> *hold = call->hold;
        call->hold = nullptr;
        if (err == ERR_OK)
            finish(**hold, IP_IS_V4(&address), ip_2_ip4(&address)->addr);
        delete hold;
        return err;
    }

    static void found(const char *, const ip_addr_t *address, void *argument)
    {
        auto *hold = static_cast<std::shared_ptr<Shared> *>(argument);
        if (!hold)
            return;
        const bool ok = address != nullptr && IP_IS_V4(address);
        finish(**hold, ok, ok ? ip_2_ip4(address)->addr : 0);
        delete hold;
    }
#else
    static void resolveOnThread(std::shared_ptr<Shared> shared, std::string host)
    {
        struct addrinfo hints;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        struct addrinfo *result = nullptr;
        bool ok = false;
        uint32_t address = 0;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &result) == 0 && result) {
            for (const struct addrinfo *at = result; at; at = at->ai_next) {
                if (at->ai_family == AF_INET && at->ai_addr && at->ai_addrlen >= sizeof(struct sockaddr_in)) {
                    address = reinterpret_cast<const struct sockaddr_in *>(at->ai_addr)->sin_addr.s_addr;
                    ok = true;
                    break;
                }
            }
        }
        if (result)
            freeaddrinfo(result);
        finish(*shared, ok, address);
    }
#endif

    std::shared_ptr<Shared> shared_;
};

} // namespace jinxrns
