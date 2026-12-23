#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#include "graphics/common/ViewController.h"
#include "graphics/view/TFT/KeyboardViewKit.h"
#include "graphics/view/TFT/KeyboardView_320x240.h"
#include "meshtastic/storeforward.pb.h"
#include "util/ILog.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <pb_decode.h>
#include <pb_encode.h>

using namespace kbview;

/**
 * Fetching missed messages from a store-and-forward server.
 *
 * A server is a node that keeps the text messages it hears and sends them again to whoever asks. This device
 * asks with a "client history" request for a span of time; the server says how many messages are coming and
 * then sends them one by one, each wrapped in a store-and-forward packet that carries the text and the id of
 * the original. Such a packet names the original sender as where it is from, so a message goes to the chat it
 * belongs to. A message that is here already (by its id) is not taken twice.
 *
 * Servers are learned from what they send: a heartbeat, an answer to a request. A request is refused by the
 * server when it comes on the public channel with the default key.
 */

namespace
{

// spans that can be asked for, in minutes
const struct {
    const char *name;
    uint32_t minutes;
} c_spans[] = {{"The last hour", 60}, {"The last 4 hours", 240}, {"The last 12 hours", 720}, {"The last 24 hours", 1440}};

} // namespace

/**
 * A packet on the store-and-forward port.
 */
void KeyboardView_320x240::handleStoreForward(const meshtastic_MeshPacket &p)
{
    if (p.from == ownNode)
        return;
    static meshtastic_StoreAndForward sf; // holds a whole text: not for the stack of the display's task
    sf = meshtastic_StoreAndForward_init_zero;
    pb_istream_t stream = pb_istream_from_buffer(p.decoded.payload.bytes, p.decoded.payload.size);
    if (!pb_decode(&stream, &meshtastic_StoreAndForward_msg, &sf))
        return;
    // A server said that it is there. The list is kept short, the one heard longest ago making room: a packet
    // says itself whom it is from, and an entry for every number ever claimed would use up the memory.
    const auto heard = [this](uint32_t from) {
        if (sfServers.size() >= 32 && sfServers.find(from) == sfServers.end()) {
            auto oldest = sfServers.begin();
            for (auto it = sfServers.begin(); it != sfServers.end(); ++it) {
                if (it->second < oldest->second)
                    oldest = it;
            }
            sfServers.erase(oldest);
        }
        sfServers[from] = now();
    };
    switch (sf.rr) {
    case meshtastic_StoreAndForward_RequestResponse_ROUTER_HEARTBEAT:
    case meshtastic_StoreAndForward_RequestResponse_ROUTER_PONG:
    case meshtastic_StoreAndForward_RequestResponse_ROUTER_STATS:
        heard(p.from);
        break;
    case meshtastic_StoreAndForward_RequestResponse_ROUTER_HISTORY:
        heard(p.from);
        if (sf.which_variant == meshtastic_StoreAndForward_history_tag) {
            const uint32_t count = sf.variant.history.history_messages;
            sfExpected = count;
            sfTaken = sfKnown = 0;
            toast(count ? (chatName(p.from) + " sends " + std::to_string(count) + (count == 1 ? " message" : " messages")).c_str()
                        : (chatName(p.from) + " has nothing that was missed").c_str(),
                  5000);
        }
        break;
    case meshtastic_StoreAndForward_RequestResponse_ROUTER_BUSY:
        toast((chatName(p.from) + " is busy with someone else. Try again shortly.").c_str(), 5000);
        break;
    case meshtastic_StoreAndForward_RequestResponse_ROUTER_ERROR:
        toast((chatName(p.from) + " could not answer the request").c_str(), 5000);
        break;
    case meshtastic_StoreAndForward_RequestResponse_ROUTER_TEXT_BROADCAST:
    case meshtastic_StoreAndForward_RequestResponse_ROUTER_TEXT_DIRECT: {
        // the packet is from the one who wrote the message, as the server has it
        if (sf.which_variant != meshtastic_StoreAndForward_text_tag || sf.variant.text.size == 0 || p.channel >= c_max_channels)
            break;
        const bool toAll = sf.rr == meshtastic_StoreAndForward_RequestResponse_ROUTER_TEXT_BROADCAST;
        const uint32_t key = toAll ? p.channel : p.from;
        if (!toAll && key < c_max_channels)
            break; // no node has a number that small
        if (sf.original_id && findMessage(key, sf.original_id)) {
            sfKnown++; // here already
        } else {
            const std::string text((const char *)sf.variant.text.bytes, std::min<size_t>(sf.variant.text.size, 232));
            // when it was written is not sent along; it is filed under the time it came in
            uint32_t time = now();
            const uint32_t to = toAll ? UINT32_MAX : ownNode;
            // What the message answered and whether it is a reaction are not in the body: the server puts them
            // on the packet, where the message had them when it was first sent.
            const uint32_t replyId = p.decoded.reply_id;
            const bool reaction = p.decoded.emoji && replyId;
            if (reaction)
                newReaction(p.from, to, p.channel, text.c_str(), time, sf.original_id, replyId);
            else
                newTextMessage(p.from, to, p.channel, text.c_str(), time, sf.original_id, replyId);
            controller->storeTextMessage(p.from, to, p.channel, time, sf.original_id, text.c_str(), replyId, reaction);
            sfTaken++;
        }
        if (sfExpected && sfTaken + sfKnown >= sfExpected) {
            toast((std::to_string(sfTaken) + (sfTaken == 1 ? " missed message" : " missed messages") + " fetched" +
                   (sfKnown ? ", " + std::to_string(sfKnown) + " were here already" : ""))
                      .c_str(),
                  5000);
            sfExpected = 0;
        }
        break;
    }
    default:
        break;
    }
    dirty = true;
}

/**
 * "Fetch missed messages" of a chat's menu: first for how long back, then from whom.
 */
void KeyboardView_320x240::openFetch(uint32_t fromChat)
{
    std::vector<std::string> items;
    std::vector<uint32_t> values;
    for (const auto &span : c_spans) {
        items.push_back(span.name);
        values.push_back(span.minutes);
    }
    openPicker(Setting::FetchSpan, "Fetch missed messages of", std::move(items), std::move(values), 1,
               "Asks a store-and-forward server; it sends all channels it kept", fromChat);
}

bool KeyboardView_320x240::fetchPick(Setting what, uint32_t value, uint32_t target)
{
    if (what == Setting::FetchServer) {
        sendFetch(value);
        return true;
    }
    if (what != Setting::FetchSpan)
        return false;
    sfMinutes = value;
    // the request goes out on the chat's channel, unless that is the public one, which a server refuses
    sfChannel = c_max_channels;
    auto usable = [this](uint32_t channel) {
        return channel < c_max_channels && channelInfo[channel].enabled && channels[channel].settings.psk.size > 1;
    };
    if (usable(target))
        sfChannel = (uint8_t)target;
    for (uint8_t i = 0; i < c_max_channels && sfChannel == c_max_channels; i++) {
        if (usable(i))
            sfChannel = i;
    }
    if (sfChannel == c_max_channels) {
        openInfo("Fetch missed messages", {"A store-and-forward server", "answers only on a private", "channel, and this device", "has none.", "",
                                           "Add the channel you share", "with the server first."});
        return true;
    }
    // the servers heard, most recent first; with none, any node may be one: a server that runs with the
    // defaults of its firmware is an ordinary client that never says what it is
    std::vector<std::pair<uint32_t, uint32_t>> known(sfServers.begin(), sfServers.end());
    std::sort(known.begin(), known.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
    if (known.size() == 1) {
        sendFetch(known.front().first);
        return true;
    }
    std::vector<std::string> items;
    std::vector<uint32_t> values;
    for (const auto &[nodeNum, heard] : known) {
        items.push_back(chatName(nodeNum));
        values.push_back(nodeNum);
    }
    if (known.empty()) {
        std::vector<const NodeRecord *> routers;
        for (const auto &[nodeNum, node] : nodeStore.records()) {
            if (nodeNum != ownNode)
                routers.push_back(&node);
        }
        // routers and favorites are the likeliest and come first, then whoever was heard last
        const auto preferred = [this](const NodeRecord *node) {
            return node->user.role == meshtastic_Config_DeviceConfig_Role_ROUTER ||
                   node->user.role == meshtastic_Config_DeviceConfig_Role_ROUTER_LATE || favorites.count(node->id) > 0;
        };
        std::sort(routers.begin(), routers.end(), [&preferred](const NodeRecord *a, const NodeRecord *b) {
            return preferred(a) != preferred(b) ? preferred(a) : a->lastHeard > b->lastHeard;
        });
        if (routers.size() > 30)
            routers.resize(30);
        for (const NodeRecord *node : routers) {
            items.push_back(chatName(node->id));
            values.push_back(node->id);
        }
    }
    if (items.empty()) {
        openInfo("Fetch missed messages", {"No store-and-forward server", "has been heard, and there is", "no other node to try."});
        return true;
    }
    openPicker(Setting::FetchServer, known.empty() ? "No server heard yet. Ask which node?" : "Ask which server?", std::move(items),
               std::move(values), -1, known.empty() ? "Routers and favorites first; only a server answers" : "");
    return true;
}

void KeyboardView_320x240::sendFetch(uint32_t server)
{
    if (sfChannel >= c_max_channels || !sfMinutes)
        return;
    meshtastic_StoreAndForward sf = meshtastic_StoreAndForward_init_zero;
    sf.rr = meshtastic_StoreAndForward_RequestResponse_CLIENT_HISTORY;
    sf.which_variant = meshtastic_StoreAndForward_history_tag;
    sf.variant.history.window = sfMinutes;
    uint8_t bytes[64];
    pb_ostream_t stream = pb_ostream_from_buffer(bytes, sizeof(bytes));
    if (!pb_encode(&stream, &meshtastic_StoreAndForward_msg, &sf))
        return;
    const uint32_t id = requests.generatePacketId();
    const bool sent = controller->sendBytes(server, sfChannel, lora.hop_limit ? lora.hop_limit : 3, id ? id : 1,
                                            meshtastic_PortNum_STORE_FORWARD_APP, bytes, stream.bytes_written);
    sfExpected = sfTaken = sfKnown = 0;
    char span[24];
    snprintf(span, sizeof(span), sfMinutes >= 120 ? "%u hours" : "%u minutes", (unsigned)(sfMinutes >= 120 ? sfMinutes / 60 : sfMinutes));
    toast(sent ? ("Asked " + chatName(server) + " for the last " + span).c_str() : "The request could not be sent", 4000);
}

/**
 * For the demo data: a server that announces two messages and sends them, as the mesh would bring them.
 */
void KeyboardView_320x240::demoFetch(void)
{
    static meshtastic_MeshPacket mesh;
    const auto feed = [this](uint32_t from, uint8_t channel, const meshtastic_StoreAndForward &sf) {
        mesh = meshtastic_MeshPacket_init_zero;
        mesh.from = from;
        mesh.to = ownNode;
        mesh.channel = channel;
        mesh.which_payload_variant = meshtastic_MeshPacket_decoded_tag;
        mesh.decoded.portnum = meshtastic_PortNum_STORE_FORWARD_APP;
        mesh.decoded.payload.size =
            (pb_size_t)pb_encode_to_bytes(mesh.decoded.payload.bytes, sizeof(mesh.decoded.payload.bytes), &meshtastic_StoreAndForward_msg, &sf);
        handleStoreForward(mesh);
    };
    static meshtastic_StoreAndForward sf;
    sf = meshtastic_StoreAndForward_init_zero;
    sf.rr = meshtastic_StoreAndForward_RequestResponse_ROUTER_HISTORY;
    sf.which_variant = meshtastic_StoreAndForward_history_tag;
    sf.variant.history.history_messages = 2;
    feed(0x4b7fd1ae, 0, sf);
    const auto text = [&](uint32_t from, uint8_t channel, bool toAll, uint32_t id, const char *words) {
        sf = meshtastic_StoreAndForward_init_zero;
        sf.rr = toAll ? meshtastic_StoreAndForward_RequestResponse_ROUTER_TEXT_BROADCAST
                      : meshtastic_StoreAndForward_RequestResponse_ROUTER_TEXT_DIRECT;
        sf.which_variant = meshtastic_StoreAndForward_text_tag;
        sf.variant.text.size = (pb_size_t)strlen(words);
        memcpy(sf.variant.text.bytes, words, sf.variant.text.size);
        sf.original_id = id;
        feed(from, channel, sf);
    };
    text(0x4bf2a7b8, 1, true, 0x5f000001, "Missed while away: gate is locked");
    text(0x4b9cc0ff, 0, false, 0x5f000002, "Missed while away: call when back");
}

#endif
