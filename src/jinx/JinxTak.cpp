/**
 * TAK mode of the keyboard view. With it on, this device reports its position the way a TAK tracker does:
 * as a TAK packet with callsign, team and role, which ATAK shows as a team member, in place of the ordinary
 * position. The device's role stays what it is; the view switches the mode and says which team and role.
 */
#include "configuration.h"
#include "mesh/NodeDB.h"
#include "mesh/PositionPrecision.h"
#include "modules/PositionModule.h"

static bool takMode = false;
static int8_t takChannel = -1; // the team's channel, as the view has it; -1: none chosen
static bool takChannelChanged = false;

/// For PositionModule: whether the own position goes out as a TAK packet.
bool jinxTakMode(void)
{
    return takMode;
}

/**
 * For PositionModule: the channel the own position is broadcast on. Ordinarily the first that shares the
 * position. In TAK mode with a team channel chosen it is that channel and no other: the team is whoever has
 * that channel, and a TAK packet on a lower channel (often the public one) would tell everyone else where the
 * device is. A team channel that does not share the position means that nothing is broadcast.
 */
bool jinxPositionChannel(uint8_t &channelIndex)
{
    if (takMode && takChannel >= 0) {
        if (getPositionPrecisionForChannel((uint8_t)takChannel) == 0)
            return false;
        channelIndex = (uint8_t)takChannel;
        return true;
    }
    return findPositionChannel(channelIndex);
}

/**
 * The team's channel (0 to 7), or -1 for the first channel that shares the position. Call it before
 * jinxmesh_tak_set(), which sends the position out when something changed.
 */
extern "C" void jinxmesh_tak_channel(int channel)
{
    const int8_t chosen = channel >= 0 && channel < 8 ? (int8_t)channel : -1;
    takChannelChanged = takChannelChanged || chosen != takChannel;
    takChannel = chosen;
}

/**
 * Switches TAK mode. Team and role are those of meshtastic/atak.proto (0: the firmware's defaults, cyan and
 * team member); they are held in memory, the view keeps them. With the mode switched on, the position goes
 * out right away so that the team sees the device without waiting for the next report; so it does when the
 * team, the role or the team's channel changes while the mode is on.
 */
extern "C" void jinxmesh_tak_set(uint8_t on, uint8_t team, uint8_t role)
{
#if !MESHTASTIC_EXCLUDE_ATAK
    const bool changed = takMode != (on != 0) || moduleConfig.tak.team != (meshtastic_Team)team ||
                         moduleConfig.tak.role != (meshtastic_MemberRole)role || takChannelChanged;
    takChannelChanged = false;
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
