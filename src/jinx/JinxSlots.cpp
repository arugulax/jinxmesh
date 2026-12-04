/**
 * Frequency slots for the keyboard view. The view shows how many slots a region and modem setup have, which
 * one the radio picks on its own, and where each is; all of that is the radio's own arithmetic (the spacing
 * and padding of a region, its default slot, the real bandwidths), so the view asks instead of repeating it.
 */
#include "configuration.h"
#include "mesh/MeshRadio.h"
#include "mesh/RadioInterface.h"

/// How many slots the setup has; 0 without a region.
extern "C" uint32_t jinxmesh_slot_count(const meshtastic_Config_LoRaConfig *lora)
{
    return lora ? RadioInterface::frequencySlotCount(*lora) : 0;
}

/**
 * The slot (from 1) the radio uses with this setup: the one set by hand, else the region's own default, else
 * the one that follows from the name of the primary channel (empty: the public channel of the preset).
 */
extern "C" uint32_t jinxmesh_slot_resolve(const meshtastic_Config_LoRaConfig *lora, const char *channelName)
{
    return lora ? RadioInterface::resolveFrequencySlot(*lora, channelName) : 0;
}

/**
 * The middle of a slot in MHz, without the frequency offset; 0 when the setup has no such slot. The bandwidth
 * is chosen as RadioInterface::frequencySlotCount() chooses it and the frequency follows the formula of
 * RadioInterface::applyModemConfig(), the two places the radio itself goes by.
 */
extern "C" float jinxmesh_slot_frequency(const meshtastic_Config_LoRaConfig *lora, uint32_t slot)
{
    if (!lora)
        return 0.0f;
    const uint32_t count = RadioInterface::frequencySlotCount(*lora);
    if (slot == 0 || slot > count)
        return 0.0f;
    const RegionInfo *region = getRegion(lora->region);
    const float spacing = region->profile->spacing, padding = region->profile->padding;
    float bwKHz = lora->use_preset ? modemPresetToBwKHz(lora->modem_preset, region->wideLora)
                                   : clampBandwidthKHz(bwCodeToKHz(lora->bandwidth));
    // a bandwidth set by hand that is wider than the region runs at the region's default, as the radio clamps it
    if (!lora->use_preset && (region->freqEnd - region->freqStart) < spacing + padding * 2 + bwKHz / 1000)
        bwKHz = bwCodeToKHz(bwKHzToCode(modemPresetToBwKHz(region->getDefaultPreset(), region->wideLora)));
    const float slotWidth = spacing + padding * 2 + bwKHz / 1000;
    return region->freqStart + bwKHz / 2000 + padding + (slot - 1) * slotWidth;
}
