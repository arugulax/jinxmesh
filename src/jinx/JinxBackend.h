#pragma once
/*
 * A mesh other than Meshtastic's under the keyboard view: what the firmware's own code calls. One backend at
 * most is compiled in (JINX_BACKEND is defined then): Reticulum (reticulum/) or MeshCore (meshcore/).
 */
#include "mesh/generated/meshtastic/mesh.pb.h"
#include <stdint.h>

/// Starts the backend's thread. Call once, after the node database and the mesh service exist.
void jinxBackendSetup();

/// For Router::sendLocal: takes a packet that would have gone to the radio. True: it is being sent (or was
/// quietly dropped, as everything is that the backend has no place for) and the caller releases it. False: it
/// cannot be sent and the sender is to be told.
bool jinxBackendRouterSend(const meshtastic_MeshPacket *p, bool fromUser);

/// How many more messages the backend takes now, of 8.
uint8_t jinxBackendQueueFree();
