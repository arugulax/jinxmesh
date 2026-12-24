#include "graphics/common/MeshtasticView.h"
#include "graphics/common/NodeListRowPresentation.h"
#include "graphics/common/ViewController.h"
#include "graphics/driver/DisplayDriver.h"
#include "lv_i18n.h"
#include "ui.h"
#include "util/ILog.h"
#include <cstdio>

MeshtasticView::MeshtasticView(const DisplayDriverConfig *cfg, DisplayDriver *driver, ViewController *_controller)
    : DeviceGUI(cfg, driver), controller(_controller), requests(c_request_timeout)
{
}

void MeshtasticView::init(IClientBase *client)
{
    DeviceGUI::init(client);
    // lv_label_set_text(objects.firmware_label, firmware_version);
    controller->init(this, client);
    time(&lastrun20);
}

void MeshtasticView::task_handler(void)
{
    DeviceGUI::task_handler();
    controller->runOnce();

    time(&curtime);
    // also when the clock was set back: or nothing in here runs until it has caught up
    if (curtime - lastrun20 >= 20 || curtime < lastrun20) {
        lastrun20 = curtime;
        // send heartbeat to server every 20s
        if (mustSendHeartbeat || (!displaydriver->isPowersaving() || state == eProgrammingMode)) {
            controller->sendHeartbeat();
        }

        // cleanup queued requests
        requests.task_handler();
    }
};

void MeshtasticView::triggerHeartbeat(void)
{
    controller->sendHeartbeat();
}

bool MeshtasticView::sleep(int16_t pin)
{
    return controller->sleep(pin);
}

bool MeshtasticView::prepareShutdown(uint32_t timeoutMs)
{
    return controller->prepareShutdown(timeoutMs);
}

void MeshtasticView::prepareSleep(void)
{
    controller->prepareSleep();
    DeviceGUI::prepareSleep();
}

void MeshtasticView::wakeUp(void)
{
    DeviceGUI::wakeUp();
    controller->wakeUp();
}

void MeshtasticView::setMyInfo(uint32_t nodeNum, meshtastic_MyNodeInfo_device_id_t device_id) {}

void MeshtasticView::setDeviceMetaData(int hw_model, const char *version, bool has_bluetooth, bool has_wifi, bool has_eth,
                                       bool can_shutdown)
{
}

void MeshtasticView::addNode(uint32_t nodeNum, uint8_t channel, const char *userShort, const char *userLong, uint32_t lastHeard,
                             eRole role, bool hasKey, bool unmessagable)
{
}

/**
 * @brief add or update node with unknown user
 *
 */
void MeshtasticView::addOrUpdateNode(uint32_t nodeNum, uint8_t channel, uint32_t lastHeard, eRole role, bool hasKey, bool viaMqtt)
{
    // has_user == false, generate default user name
    meshtastic_User user{};
    sprintf(user.short_name, "%04x", nodeNum & 0xffff);
    strcpy(user.long_name, "Meshtastic ");
    strcat(user.long_name, user.short_name);
    user.role = (meshtastic_Config_DeviceConfig_Role)role;
    user.hw_model = meshtastic_HardwareModel_UNSET;
    addOrUpdateNode(nodeNum, channel, lastHeard, user);
}

void MeshtasticView::addOrUpdateNode(uint32_t nodeNum, uint8_t channel, uint32_t lastHeard, const meshtastic_User &cfg) {}

void MeshtasticView::updateNode(uint32_t nodeNum, uint8_t channel, const meshtastic_User &cfg) {}

void MeshtasticView::updatePosition(uint32_t nodeNum, int32_t lat, int32_t lon, int32_t alt, uint32_t sats, uint32_t precision) {}

void MeshtasticView::updateMetrics(uint32_t nodeNum, const meshtastic_DeviceMetrics &metrics) {}

void MeshtasticView::updateSignalStrength(uint32_t nodeNum, int32_t rssi, float snr) {}

void MeshtasticView::notifyMessagesRestored(void)
{
    messagesRestored = true;
    state = eRunning;
}

void MeshtasticView::notifyResync(bool show) {}

void MeshtasticView::notifyReboot(bool show) {}

void MeshtasticView::notifyShutdown(void) {}

void MeshtasticView::showMessagePopup(const char *from) {}

void MeshtasticView::updateLastHeard(uint32_t nodeNum) {}

bool MeshtasticView::hasKnownNodeForPacket(uint32_t nodeNum) const
{
    return nodes.find(nodeNum) != nodes.end();
}

void MeshtasticView::packetReceived(const meshtastic_MeshPacket &p)
{
    // if there's a message from a node we don't know (yet), create it with defaults
    if (!hasKnownNodeForPacket(p.from)) {
        addOrUpdateNode(p.from, p.channel, 0, eRole::unknown, false, false);
        updateLastHeard(p.from);
    }
    if (p.to != ownNode && p.to != 0xffffffff) {
        if (!hasKnownNodeForPacket(p.to)) {
            addOrUpdateNode(p.to, p.channel, 0, eRole::unknown, false, false);
            updateLastHeard(p.to);
        }
    }
}

void MeshtasticView::removeNode(uint32_t nodeNum) {}

// -------- helpers --------
/**
 * @brief Returns background and foregroud color for a node
 *
 * @param nodeNum
 * @return std::tuple<uint32_t, uint32_t>
 */
std::tuple<uint32_t, uint32_t> MeshtasticView::nodeColor(uint32_t nodeNum)
{
    return NodeListRowPresentation::nodeColors(nodeNum);
}

/**
 * @brief
 *
 * @param lastHeard
 * @param buf - result string
 * @return true, if heard within 30min
 */
bool MeshtasticView::lastHeardToString(uint32_t lastHeard, char *buf)
{
    time_t curtime;
    time(&curtime);
    time_t timediff = curtime - lastHeard;
    if (timediff < 60)
        strcpy(buf, _("now"));
    else if (timediff < 3600)
        sprintf(buf, "%ld min", timediff / 60);
    else if (timediff < 3600 * 24)
        sprintf(buf, "%ld h", timediff / 3600);
    else if (timediff < 3600 * 24 * 60)
        sprintf(buf, "%ld d", timediff / 86400);
    else // after 60 days
        buf[0] = '\0';

    return timediff <= secs_until_offline;
}

const char *MeshtasticView::deviceRoleToString(enum eRole role)
{
    switch (role) {
    case client:
        return "Client";
    case client_mute:
        return "Client Mute";
    case router:
        return "Router";
    case router_client:
        return "Router Client";
    case repeater:
        return "Repeater";
    case tracker:
        return "Tracker";
    case sensor:
        return "Sensor";
    case tak:
        return "TAK";
    case client_hidden:
        return "Client Hidden";
    case lost_and_found:
        return "Lost & Found";
    case tak_tracker:
        return "TAK Tracker";
    default:
        ILOG_ERROR("Invalid device role: %d", role);
        return "<unknown>";
    };
}

#include "util/macaron_Base64.h"
#include <cstdlib>
#include <cstring>
#include <pb_decode.h>
#include <strings.h>
std::string MeshtasticView::pskToBase64(uint8_t *bytes, uint32_t size)
{
    if (size > 0) {
        return macaron::Base64::Encode(bytes, size);
    } else {
        return "";
    }
}

bool MeshtasticView::base64ToPsk(const std::string &base64, uint8_t *bytes, size_t capacity, uint16_t &size)
{
    std::string out;
    auto error = macaron::Base64::Decode(base64, out);
    if (!error.empty()) {
        ILOG_ERROR("Failed to decode %d bytes long string", base64.size());
        return false;
    }
    // more than the buffer holds is no key of it: refused whole, never written in part
    if (out.size() > capacity || out.size() > UINT16_MAX) {
        ILOG_ERROR("decoded key of %u bytes does not fit %u", (unsigned)out.size(), (unsigned)capacity);
        return false;
    }
    memcpy((char *)bytes, out.data(), out.size());
    size = (uint16_t)out.size();
    return true;
}

namespace
{
// the host and path in any case, with or without a scheme or "www.": what an app would still open
const char c_channelLinkHost[] = "meshtastic.org/e/";

// where the next mention of the link's host starts at or after from; size when there is none
size_t nextChannelLink(const char *text, size_t size, size_t from)
{
    const size_t hostLength = strlen(c_channelLinkHost);
    for (size_t i = from; i + hostLength <= size; i++) {
        if ((text[i] == 'm' || text[i] == 'M') && strncasecmp(text + i, c_channelLinkHost, hostLength) == 0)
            return i;
    }
    return size;
}

// the fragment after the first '#' at or past from, as standard base64 without padding; empty when there is none
std::string channelLinkFragment(const char *text, size_t size, size_t from)
{
    std::string base64;
    const char *mark = (const char *)memchr(text + from, '#', size - from);
    if (!mark)
        return base64;
    for (size_t i = mark - text + 1; i < size; i++) {
        const char c = text[i];
        if (c == '-' || c == '+')
            base64 += '+';
        else if (c == '_' || c == '/')
            base64 += '/';
        else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            base64 += c;
        else
            break; // the link ends here
    }
    return base64;
}
} // namespace

/**
 * The channels of a link "meshtastic.org/e/...#<ChannelSet as URL-safe base64>" somewhere in a text, the host in
 * any case, with or without a scheme. Each mention is tried in turn, so a broken link before a sound one does not
 * hide it. False: there is no such link in it, or none is a sound one.
 */
bool MeshtasticView::readChannelLink(const char *text, size_t length, meshtastic_ChannelSet &set)
{
    if (!text)
        return false;
    const size_t size = strnlen(text, length);
    for (size_t at = nextChannelLink(text, size, 0); at < size; at = nextChannelLink(text, size, at + 1)) {
        std::string base64 = channelLinkFragment(text, size, at);
        if (base64.size() < 8 || base64.size() % 4 == 1)
            continue;
        base64.append((4 - base64.size() % 4) % 4, '=');
        std::string bytes;
        if (!macaron::Base64::Decode(base64, bytes).empty())
            continue;
        set = meshtastic_ChannelSet_init_zero;
        pb_istream_t stream = pb_istream_from_buffer((const uint8_t *)bytes.data(), bytes.size());
        if (pb_decode(&stream, &meshtastic_ChannelSet_msg, &set))
            return true;
    }
    set = meshtastic_ChannelSet_init_zero;
    return false;
}

bool MeshtasticView::hasChannelLink(const char *text, size_t length)
{
    // for masking only: any mention with a '#' and a fragment long enough to be a key counts, sound or not, so a
    // doubtful link is never kept or shown; whether one is offered is still decided by readChannelLink()
    if (!text)
        return false;
    const size_t size = strnlen(text, length);
    for (size_t at = nextChannelLink(text, size, 0); at < size; at = nextChannelLink(text, size, at + 1)) {
        if (channelLinkFragment(text, size, at).size() >= 8)
            return true;
    }
    return false;
}

bool MeshtasticView::mentionsChannelLink(const char *text, size_t length)
{
    if (!text)
        return false;
    const size_t size = strnlen(text, length);
    return nextChannelLink(text, size, 0) < size;
}

std::string MeshtasticView::invitationLine(uint32_t from)
{
    char line[48];
    snprintf(line, sizeof(line), "Channel invitation from !%08x", (unsigned)from);
    return line;
}
