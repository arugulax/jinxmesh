/**
 * TAK mode of the keyboard view. With it on, this device reports its position the way a TAK tracker does:
 * as a TAK packet with callsign, team and role, which ATAK shows as a team member, in place of the ordinary
 * position. The device's role stays what it is; the view switches the mode and says which team and role.
 */
#include "configuration.h"
#include "mesh/NodeDB.h"
#include "modules/PositionModule.h"

static bool takMode = false;

/// For PositionModule: whether the own position goes out as a TAK packet.
bool jinxTakMode(void)
{
    return takMode;
}

/**
 * Switches TAK mode. Team and role are those of meshtastic/atak.proto (0: the firmware's defaults, cyan and
 * team member); they are held in memory, the view keeps them. With the mode switched on, the position goes
 * out right away so that the team sees the device without waiting for the next report.
 */
extern "C" void jinxmesh_tak_set(uint8_t on, uint8_t team, uint8_t role)
{
#if !MESHTASTIC_EXCLUDE_ATAK
    const bool changed = takMode != (on != 0) || moduleConfig.tak.team != (meshtastic_Team)team ||
                         moduleConfig.tak.role != (meshtastic_MemberRole)role;
    takMode = on != 0;
    moduleConfig.has_tak = true;
    moduleConfig.tak.team = (meshtastic_Team)team;
    moduleConfig.tak.role = (meshtastic_MemberRole)role;
    if (takMode && changed && positionModule && nodeDB && nodeDB->hasValidPosition(nodeDB->getMeshNode(nodeDB->getNodeNum())))
        positionModule->sendOurPosition();
#else
    (void)on;
    (void)team;
    (void)role;
#endif
}
