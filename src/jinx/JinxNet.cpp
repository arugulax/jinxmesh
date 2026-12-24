/**
 * The network of this start (see JinxNet.h), and for the Unified Edition the switch between them.
 */
#include "jinx/JinxNet.h"
#include "FSCommon.h"
#include "SPILock.h"
#include "UptimeClock.h"
#include "configuration.h"
#include "main.h"
#include <string.h>
#include <string>

namespace
{
const char *const c_names[] = {"Meshtastic", "MeshCore", "Reticulum"};
const char *const c_folders[] = {"", "mc", "rns"};

#if defined(JINX_UNIFIED)
const char *const c_choiceFile = "/jinx-network";
uint8_t chosen = JINX_NET_MESHTASTIC;
bool loaded = false;
#endif
} // namespace

/// The network of this start: the saved choice in the Unified Edition, else the build's own.
static uint8_t jinxNetworkRead()
{
#if defined(JINX_UNIFIED)
#ifdef FSCom
    concurrency::LockGuard g(spiLock);
    File f = FSCom.open(c_choiceFile, FILE_O_READ);
    if (f) {
        char text[16] = {0};
        f.read((uint8_t *)text, sizeof(text) - 1);
        f.close();
        for (uint8_t n = 0; n <= JINX_NET_RETICULUM; n++) {
            if (strncmp(text, c_names[n], strlen(c_names[n])) == 0)
                chosen = n;
        }
    }
#endif
    return chosen;
#else
    return jinxNetwork();
#endif
}

const char *jinxNetworkName(uint8_t network)
{
    return network <= JINX_NET_RETICULUM ? c_names[network] : "";
}

void jinxNetworkLoad()
{
#if defined(JINX_UNIFIED)
    loaded = true;
#endif
    const uint8_t network = jinxNetworkRead();
#ifdef FSCom
    concurrency::LockGuard g(spiLock);
    if (network != JINX_NET_MESHTASTIC) {
        // the folder of this network's own store (jinxNetPath())
        std::string folder = std::string("/prefs/") + c_folders[network];
        FSCom.mkdir("/prefs");
        if (!FSCom.exists(folder.c_str()))
            FSCom.mkdir(folder.c_str());
    }
#endif
#if defined(JINX_UNIFIED)
    LOG_INFO("JinxMesh Unified Edition: starting on %s", c_names[network]);
#endif
}

#if defined(JINX_UNIFIED)
uint8_t jinxNetwork()
{
    if (!loaded)
        LOG_ERROR("jinxNetwork() before jinxNetworkLoad(): Meshtastic is assumed");
    return chosen;
}

/// Saves the network for the next start; the caller restarts.
static bool saveNetwork(uint8_t network)
{
#ifdef FSCom
    concurrency::LockGuard g(spiLock);
    // written beside the old choice and renamed over it: a failed write or a power cut keeps the old one
    const std::string fresh = std::string(c_choiceFile) + ".tmp";
    File f = FSCom.open(fresh.c_str(), FILE_O_WRITE);
    if (!f)
        return false;
    const char *name = c_names[network];
    const bool ok = f.write((const uint8_t *)name, strlen(name)) == strlen(name);
    f.close();
    if (!ok || !FSCom.rename(fresh.c_str(), c_choiceFile)) {
        FSCom.remove(fresh.c_str());
        return false;
    }
    return true;
#else
    return false;
#endif
}
#endif

const char *jinxNetPath(const char *path)
{
    const uint8_t network = jinxNetwork();
    if (network == JINX_NET_MESHTASTIC || !path || path[0] != '/')
        return path;
    // the few store paths, each mapped once; the strings are never freed
    static struct {
        const char *in;
        std::string *out;
    } map[16];
    for (auto &m : map) {
        if (m.in == path || (m.in && strcmp(m.in, path) == 0))
            return m.out->c_str();
    }
    const char *slash = strchr(path + 1, '/');
    std::string out;
    if (slash) {
        // "/prefs/nodes.proto" -> "/prefs/mc/nodes.proto"; jinxNetworkLoad() made the folder (no file system
        // call here: the callers often hold the lock already)
        out = std::string(path, slash - path) + "/" + c_folders[network] + slash;
    } else {
        // "/messages" -> "/messages-mc"
        out = std::string(path) + "-" + c_folders[network];
    }
    for (auto &m : map) {
        if (!m.in) {
            m.in = path;
            m.out = new std::string(out);
            return m.out->c_str();
        }
    }
    return (new std::string(out))->c_str(); // a seventeenth path: not expected, but correct
}

// -------- for the view --------

/// The network this start runs: 0 Meshtastic, 1 MeshCore, 2 Reticulum.
extern "C" int jinxmesh_network(void)
{
    return jinxNetwork();
}

/// The networks this image can run, one bit each (1 << network): one bit for a single-network build.
extern "C" int jinxmesh_networks(void)
{
#if defined(JINX_UNIFIED)
    return (1 << JINX_NET_MESHTASTIC) | (1 << JINX_NET_MESHCORE) | (1 << JINX_NET_RETICULUM);
#else
    return 1 << jinxNetwork();
#endif
}

/// The folder (or name) a file or folder of the store has on this network, for the view's own files.
extern "C" const char *jinxmesh_net_path(const char *path)
{
    return jinxNetPath(path);
}

/// Starts the device again on another network. 1: it restarts in a moment; 0: not possible.
extern "C" int jinxmesh_set_network(int network)
{
#if defined(JINX_UNIFIED)
    if (network < JINX_NET_MESHTASTIC || network > JINX_NET_RETICULUM)
        return 0;
    if (!saveNetwork((uint8_t)network))
        return 0;
    LOG_INFO("JinxMesh Unified Edition: next start on %s", c_names[network]);
    if (network != chosen)
        rebootAtMsec = Time::timerEndsAtMillis(800); // 0 would mean no restart is pending
    return 1;
#else
    (void)network;
    return 0;
#endif
}
