#pragma once
/*
 * Which mesh this start of JinxMesh runs: Meshtastic, MeshCore, or Reticulum. A single-network build knows it
 * at compile time. The Unified Edition (JINX_UNIFIED) carries all three and reads the choice from the file
 * system once, right after the file system is up and before anything is loaded; the view's start screen
 * offers to change it, which saves the choice and restarts.
 *
 * Each network keeps its own node list, channels, recently heard nodes, and chats (jinxNetPath()); the name,
 * the display, GPS, Wi-Fi, and keyboard settings are shared. Meshtastic keeps the paths it always had.
 */
#include <stdint.h>

enum JinxNetwork : uint8_t { JINX_NET_MESHTASTIC = 0, JINX_NET_MESHCORE = 1, JINX_NET_RETICULUM = 2 };

/// Reads the saved choice (Unified Edition) and makes the folder of the network's own store. Call once, after
/// fsInit() and before the node database is loaded.
void jinxNetworkLoad();

#if defined(JINX_UNIFIED)
/// The network this start runs.
uint8_t jinxNetwork();
#else
constexpr uint8_t jinxNetwork()
{
#if defined(JINX_MESHCORE)
    return JINX_NET_MESHCORE;
#elif defined(JINX_RETICULUM)
    return JINX_NET_RETICULUM;
#else
    return JINX_NET_MESHTASTIC;
#endif
}
#endif

/// True when the radio is a backend's (MeshCore or Reticulum) and Meshtastic's radio code stays off.
inline bool jinxBackendActive()
{
    return jinxNetwork() != JINX_NET_MESHTASTIC;
}

/// "Meshtastic", "MeshCore", or "Reticulum".
const char *jinxNetworkName(uint8_t network);

/// Where a file of the Meshtastic store lives for this network: the path itself on Meshtastic, else the same
/// name in a folder of the network's own ("/prefs/nodes.proto" -> "/prefs/mc/nodes.proto"). The text stays
/// valid for good. Only "/prefs/..." gets a folder of its own, made by jinxNetworkLoad().
const char *jinxNetPath(const char *path);
