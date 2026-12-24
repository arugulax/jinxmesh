#include "configuration.h"
#include "modules/ExternalNotificationModule.h"

/**
 * Tunes between the firmware and the keyboard view of device-ui, which lets the user pick one per kind of
 * notification.
 */
extern "C" {

/**
 * Copies the tune (RTTTL) for a text message that just came in into out, at most capacity bytes with its 0.
 * Its length, or 0 for the configured ringtone. direct: it is a direct message to this node; channel: the
 * slot of the channel it came on. The keyboard view has the real one; this stands in where it is not built
 * in.
 */
__attribute__((weak)) int jinxmesh_tone_copy(int direct, int channel, const char *text, unsigned length, char *out,
                                             unsigned capacity)
{
    (void)direct;
    (void)channel;
    (void)text;
    (void)length;
    if (out && capacity)
        out[0] = 0;
    return 0;
}

/**
 * Plays a tune once, for the keyboard view: to hear a choice, and for its own alerts. The text is copied, so
 * it need not stay; the notification module starts it on its own thread. 0: there will be no sound (switched
 * off, no buzzer, or a tune the player cannot read).
 */
int jinxmesh_play(const char *rtttl)
{
#if !MESHTASTIC_EXCLUDE_RTTTL && !MESHTASTIC_EXCLUDE_EXTERNALNOTIFICATION
    return externalNotificationModule && externalNotificationModule->playTone(rtttl) ? 1 : 0;
#else
    (void)rtttl;
    return 0;
#endif
}
}
