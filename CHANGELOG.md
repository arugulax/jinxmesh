# Changelog

What changed in JinxMesh, newest first. Builds are named by their date and time, which the
device shows under Settings, System, About. The version string of a build is the Meshtastic
version followed by the JinxMesh firmware commit.

## Unreleased

## 2026-12-03

Builds: JinxMesh for Meshtastic `2026-12-03-1634`, JinxMesh for MeshCore `2026-12-03-1607`, JinxMesh for Reticulum
`2026-12-04-0754`, all from firmware `2.8.3.4bc70e7`. Reticulum is experimental: it runs on the M9, but
not every feature has been tested. MeshCore is experimental but functional. Both probably have bugs, minor
or major, that keep them from doing everything their network's specification allows.

- **JinxMesh for MeshCore:** a third build, on a [MeshCore](https://github.com/meshcore-dev/MeshCore) mesh, with
  the same screens, maps and apps. Contacts are the nodes, MeshCore's channels are the channels (private by
  key, the public channel, hashtag channels by name), direct messages are delivered with up to three tries.
  It talks to other MeshCore devices and apps in messages, channels and adverts. TAK mode, team invitations,
  sending a channel to a node and waypoints work between JinxMesh devices on MeshCore, on a private channel.
  Settings, MeshCore has the key, the name, adverts, the status and the radio settings. Described in
  `meshcore/README.md` of the firmware. On first start it asks for the region and keeps the radio off until
  one is chosen; an unnamed device calls itself "MeshCore" and its number. Experimental but functional: on
  an M9 it has exchanged messages with other MeshCore clients on the public channel and a hashtag channel;
  the rest was tried in the simulator only.
- A received message shows how many hops it took, beside its time in the chat and in its details.
- JinxMesh for MeshCore: hashtag and private channels are added by name under Settings, Channels; the first
  channel is named Public; a channel message shows "sent" and no longer claims it was relayed; the GPS
  runs on a fresh install.
- A private channel can be sent to another device as a direct message: "Send to a node" in the channel's
  menu (Settings, Channels, hold OK). It goes encrypted to that device's own key; the device asks before it
  adds the channel, and an offer that waits is the first row of Settings, Channels.
- The MECP tile stays lit red, with the number and the newest message, while emergency messages of others
  are not acknowledged: until the list is opened or one of them is answered.
- Home: the Inbox tile opens the list of chats. It used to open the chat with the newest unread message.
- A reply for range tests: a received message's menu starts with "Reply: 2 hops to Montpelier, VT", how
  many hops the message took and the town and state this device is in, sent as a reply to it. The hops are
  kept with the message across restarts; a message that does not say how far it came is answered with the
  hops its sender was last heard over. The town needs the town data on the card.

## 2026-12-01-1557 (2.8.3.9e2eee3)

Team: TAK on the mesh (new, JinxMesh for Meshtastic). The Team app has a switch, **TAK mode**. With it on, the
device reports its position as a TAK team member (its long name as the callsign, a team color and a role
of your choice) in place of the ordinary position report, so that ATAK and the Meshtastic apps show it; and
it reads the TAK packets of others: team members with callsign, color, role, battery and position in a
roster and on the map (which gets a Team view), alarms with a sound, and chat messages as messages of
the channel. Packets from phones are compressed with the dictionary of Meshtastic's TAKPacket-SDK 0.11.0;
a newer dictionary in the apps needs a newer firmware. Chat messages of TAK are kept across a restart like
any others. While TAK mode is on, Home is a TAK screen of its own: the own callsign, team and role, a plot of
the members around the device, the roster by distance, and one letter per action (C a message to the team,
S the alarm or its cancellation, M the map on the team, E the settings, T the ordinary tiles). Alarms and
chat messages are sent as well as read. A team is set up on another device from the Team screen: "Invite a
node" sends the team's channel to one device, encrypted to that device's own key, and the device asks
before it joins; the team can also be saved to the card and loaded from it (`/apps/team/team.cfg`, which
holds the channel's key), and phones scan the channel's QR code. Not read yet: markers, drawings, routes, aircraft
tracks and messages sent in fragments.

Fetch missed messages (JinxMesh for Meshtastic): a channel's menu asks a store-and-forward server for the
messages of the last hour to the last day. What comes back is filed into its chats, kept across a restart
and not taken twice. The server is the one that was heard (by its heartbeat or an earlier answer); with
none heard, routers and favorites are offered to try. A server answers only on a private channel, and it
does not send when a message was written, so a fetched message carries the time it came in.

Plugins (new, interface version 1, in both builds): apps written in Lua, one text file each. They are
listed on the Apps tab below the firmware's apps and come from `/plugins/` on the card or with the
firmware. A plugin draws its screen, takes keys, reads the node list and keeps a little data; it cannot
send, reach files or settings, and an error or an endless loop only closes the plugin. "Radar" comes with
the firmware: the nodes around the own position on a dial. Described in `docs/PLUGINS.md`.

A new look, in both builds:

- A backdrop that runs from one color into another, rounded tiles and list rows, rounder chat bubbles.
- Icons: the tabs, the marks in the status bar and every Home tile have one. They are drawn from the
  Lucide icon set (ISC license); `tools/gen-icons.py` makes the icon fonts.
- Home: the Inbox tile (it was "Unread") shows the number of unread messages as a small badge and names
  the chat with the newest one. Every channel can have a tile of its own, with its last message and its
  own badge: "Add to Home" in the channel's menu, or the tile picker of the Home manager.
- A single message can be deleted: "Delete this message" in a message's menu. The emergency messages
  list (MECP) has a menu on OK held: open in its chat, delete this message, delete all emergency
  messages. A deletion is a record of its own in the stored messages; firmware older than this shows
  such a record as an empty message.
- Settings, Display: how long the keys stay lit after a key press (5 s to 10 min); "Larger text", all
  text a tenth larger; the backdrop of the dark and of the light look, each from a few or none; a look
  that follows the time of day, light from one time and dark from another.
- Text that does not fit its place scrolls through it on the item that has the focus (a tile, a row of
  a list, of the settings or of a menu), where it ended in dots. Elsewhere it still ends in dots.
- The charge of the battery is shown while the device charges, with a bolt next to it, where it said
  "PWR". The figure comes from the battery's voltage and runs ahead of the real charge while charging.

JinxMesh now comes as two builds from one source: **JinxMesh for Meshtastic** (what it has been) and
**JinxMesh for Reticulum** (new, experimental). The start screen and About say which one a device runs.

JinxMesh for Reticulum (environment `thinknode_m9-tft-rns`; described in `reticulum/README.md` of the
firmware branch):

- The same screens, maps and apps on the Reticulum network: an LXMF address that announces itself is
  a node, an LXMF message a direct message, with "sent", "delivered" and "failed" as before. No
  channels. Tested against Reticulum 1.6.1 and LXMF 1.3.1.
- LoRa in the RNode on-air format (default 915.000 MHz, 125 kHz, SF8, 4/5, 14 dBm), and a Reticulum
  server over Wi-Fi.
- Propagation nodes: a message for someone who is away is left with the node, and what the node
  holds for the device is collected.
- Positions in Sideband's telemetry format: the sender's goes on the map; the own one can go with
  every message.
- Files, pictures and voice recordings that come with a message are stored in
  `/attachments/<sender>/` on the card.
- Paper messages: a message as a QR code for the other side to scan.
- Network name and passphrase per interface. Relaying for others can be switched on.
- Settings, Reticulum: address (with a QR code), name, contacts by address, radio profile, server,
  propagation node, status.
- An M9 on this build neither hears nor is heard by Meshtastic devices. Going from one build to the
  other is a first install.

Both builds:

- A node heard for the first time while the device is running gets its names at once, not at the
  next start.
- The firmware image no longer contains paths of the machine it was built on.

Web site: the flasher offers both builds; the home page describes them.

Map browser (on the web site, at `/map/`): the maps drawn in the browser straight from the map
repositories, and any area of them saved as a `.jmv` file of its own.

Map tools:

- `tools/jmv-convert.py` turns `.jmv` files into GeoJSON, GPX or KML. Python 3, nothing to install.

- A map over 4 GB can be built: it is written with 64-bit offsets for `split.py` to cut into
  ordinary pieces. British Columbia and the territories needed this.
- Contour lines are made in parallel even when memory allows only one block to be built at a
  time, and elevation tiles are removed as the build moves east, so the far north no longer
  takes days or fills the disk.
- A build that was stopped goes on from the blocks it had finished.
- A state that crosses the 180th meridian (Alaska) builds.
- Elevation tiles are retried for about an hour, so a network outage no longer ends a build.
- The link can be spared: `M9_UPLOAD_KBPS` limits what `publish.py` sends, `M9_DOWNLOAD_KBPS`
  what the build takes for elevation tiles, both in kB a second.

## 2026-11-24-1246 (2.8.3.9485eff)

### Added
- Bluetooth and the screen work at the same time. Stock firmware stops feeding the screen
  while Bluetooth is on; the screen now has its own packet queues.
- Text messages and waypoints sent from a paired phone show on the device, and those sent
  from the device show on the phone.
- Vector maps: maps drawn on the device from `.jmv` files on the card, with contour lines,
  water, roads and trails, rail, borders and names. A state or province can be split into
  pieces, and only the pieces you need have to be on the card.
- Navigate: a destination by typed coordinates or from a waypoint; routes of up to 1,024
  stops, saved by name on the card; the whole route and the next turn on the map; a prompt
  to navigate to the first stop when you start away from it.
- A Bluetooth inbox that takes destinations and routes from another device.
- The build date and time under Settings, System, About.
- A memory line in the serial log every 30 seconds.

### Changed
- Turning Bluetooth on no longer takes the screen over. The pairing screen comes up when a
  phone asks for a PIN.
- Settings: Radio moved from the top of the list to just above System, so that a slip of
  the OK key no longer lands in it. On the Radio page, Region and Modem preset are now last.
- Frequency slot: the list starts with the public slot of the preset, by name. "Automatic"
  is now called "By channel name", which is what it does.
- Small memory allocations go to external RAM, which leaves about 50 kB of internal memory
  free with Bluetooth on, where there had been under 12 kB.

### Fixed
- Picking the modem preset, bandwidth or region a device already had reset its frequency
  slot. With a primary channel of a custom name that moved the device to another frequency,
  where it heard nothing.
- The task that saves chat messages could fail to start when memory was short, and then
  flooded the log. It now tries again once in ten seconds.

## 2026-11-20-1454 (2.8.3.a2c00a4)

### Added
- Files for the SD card over the USB cable: send, list, delete, read back and compare,
  without taking the card out.
- A tune per kind of notification (channel message, direct message, emergency message,
  timer), including your own tunes from `/tones` on the card.
- A setting for whether chats name people by their short or their long name.

### Fixed
- Large uploads over Wi-Fi failed after a few megabytes with a card write error. Failed card
  writes are now retried, and the card runs at a clock rate within its specification.

## 2026-11-20-0734 (2.8.3.d210c21)

### Added
- Navigate: a route by road, or on foot over roads and trails, to a node's last reported
  position, turn by turn, with the route on the map. Needs `/geo/roads.bin` on the card.
- A magnetic declination table, so the compass can show true north without typing a value.

## 2026-11-19-2300 (2.8.3.faf4443)

### Added
- Apps: MECP emergency messages in plain words, Town locator, Trip odometer, Wardrive signal
  log, Compass, Stopwatch and Timer.
- Twelve Home tiles that can be arranged, pinned chats, map views by channel, dark and light
  looks, colors for tiles and nodes.

### Changed
- Power: the processor goes back to sleep sooner behind a dark screen, and a radio packet no
  longer counts as a key press.

### Fixed
- Thirty defects of state, bounds and sleep found in a review of the whole code, among them a
  keyboard light that had stopped working.

## 2026-11-19-1727 (2.8.3.0f55cc0)

### Added
- Nearby: nodes by distance and bearing, as a list, as lines around your own position, and
  with a pointer page.
- RF monitor: channel use and own airtime with a ten-minute history, the radio's counters,
  who was heard directly.
- Trace route shows its result, or why it failed, in a window that stays.

### Security
- A Wi-Fi password typed on the device is stored sealed (ChaCha20-Poly1305, key outside the
  file system), typed behind stars and never shown again.
- Bluetooth turned on from the screen uses a new PIN for every pairing. The PIN is shown
  only while a phone pairs, and is written to no log.

## 2026-11-19-1500 (2.8.3.d1b5147)

First build: the keyboard-driven interface with Home, Chats, Nodes, Map and Settings, a
control center, a lock screen, raster maps from the SD card, and an upload page over Wi-Fi.
