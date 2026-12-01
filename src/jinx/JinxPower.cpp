/**
 * The device's own charge for the keyboard view. The mesh is told "on external power" (a battery level of
 * 101) while the device charges, which hides how full the battery is; the view asks here instead.
 */
#include "PowerStatus.h"
#include "configuration.h"

/**
 * Fills in the charge in percent and whether the battery is being charged. Returns 1 when a battery is there
 * and its charge is known, 0 otherwise (no battery, or nothing measured yet).
 *
 * The percentage comes from the battery's voltage. While charging the voltage is higher than the battery's
 * own, so the figure runs ahead of the real charge.
 */
extern "C" int jinxmesh_battery(uint8_t *percent, uint8_t *charging)
{
    if (!powerStatus || !powerStatus->getHasBattery())
        return 0;
    const uint8_t level = powerStatus->getBatteryChargePercent();
    if (level > 100)
        return 0;
    if (percent)
        *percent = level;
    if (charging)
        *charging = powerStatus->getIsCharging() || powerStatus->getHasUSB();
    return 1;
}
