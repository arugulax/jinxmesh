/**
 * The Unified Edition carries MeshCore and Reticulum both: the firmware's calls to "the backend" (JinxBackend.h)
 * go to the one this start runs. Nothing here in a single-network build.
 */
#include "configuration.h"

#if defined(JINX_UNIFIED)
#include "jinx/JinxBackend.h"
#include "jinx/JinxNet.h"

void jinxMcBackendSetup();
uint8_t jinxMcBackendQueueFree();
bool jinxMcBackendRouterSend(const meshtastic_MeshPacket *p, bool fromUser);
void jinxRnsBackendSetup();
uint8_t jinxRnsBackendQueueFree();
bool jinxRnsBackendRouterSend(const meshtastic_MeshPacket *p, bool fromUser);

void jinxBackendSetup()
{
    if (jinxNetwork() == JINX_NET_MESHCORE)
        jinxMcBackendSetup();
    else if (jinxNetwork() == JINX_NET_RETICULUM)
        jinxRnsBackendSetup();
}

uint8_t jinxBackendQueueFree()
{
    if (jinxNetwork() == JINX_NET_MESHCORE)
        return jinxMcBackendQueueFree();
    if (jinxNetwork() == JINX_NET_RETICULUM)
        return jinxRnsBackendQueueFree();
    return 0;
}

bool jinxBackendRouterSend(const meshtastic_MeshPacket *p, bool fromUser)
{
    if (jinxNetwork() == JINX_NET_MESHCORE)
        return jinxMcBackendRouterSend(p, fromUser);
    if (jinxNetwork() == JINX_NET_RETICULUM)
        return jinxRnsBackendRouterSend(p, fromUser);
    return false;
}
#endif
