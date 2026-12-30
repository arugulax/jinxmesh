# Changelog

What changed in JinxMesh, newest first. Builds are named by their date and time, which the
device shows under Settings, System, About. The version string of a build is the Meshtastic
version followed by the JinxMesh firmware commit.

## Unreleased

- Contour lines and hillshade of a region can be downloaded apart: "Contours + hillshade", "Contours", or "Hillshade",
  each with its size, also for several regions at once. "Add hillshade" or "Add contours" in the region's menu fetches
  the other one later. Hillshade shows over picture maps (OSM, topo) without contour lines too;
  that part is not yet tried on a device.
- Map downloads survive a bad connection. A connection that fails is tried again and the file picks up where it
  stopped; Wi-Fi that drops pauses the download. The finished files of a region are kept across a restart, and
  "Continue" fetches the rest. On an M9, a region of 2.3 GB came whole over a connection that was lost 15 times.
- OpenFreeMap maps show the names of roads and trails, along the road, and the numbers of routes when zoomed out. They
  were not drawn before, with or without contour lines. Names no longer run into each other.
- The list of regions on the card can be read again on the device. Every list an M9 wrote was invalid, so finished
  regions did not appear in Maps, could not be updated, and were downloaded again after an interruption. Maps that are on
  the card already are recognized by their files, and the area around the device is not offered again once it is there.
- "Update" in a region's menu compares the checksums of its files with Contournado's list and downloads only those that
  changed. When none did, it says so.
- Long downloads no longer stop after some hours for want of internal memory: small objects are kept in PSRAM, and the
  list of regions is let go of once a choice is made. Not yet confirmed on a device.
- "Download a region" no longer stops the screen while it connects. Contournado's lists are kept on the SD card and show
  at once; a newer list is fetched behind them. Connections, lists, update checks, and OpenFreeMap tiles are fetched by a
  task of their own, for downloads as well. The lists of countries and of your own country are fetched ahead of time.
  On an M9 a list takes 5 to 13 seconds, and the keys work meanwhile.
- The Location key (the map marker) shows the map on your own position, from any screen. Settings, Display, Location key
  gives it another job; announcing the device, what it did before, is one of them and is also under Position.
- The map stays drawn while other tabs are shown: coming back to it, or passing over it on the tab bar, no longer draws
  it anew or interrupts a download. Moving the map draws only what comes into view, tiles out of sight are not drawn,
  and keys are handled between tiles. A download that waits while the map is open says so on the map, and continues when
  the screen is off.
- The online map closes its connection when the Map tab is left, so that a download has the memory for its own.
- A Wi-Fi password shows while it is typed; Up hides it.
- Clearer wording on all screens. Long messages and notes wrap inside the screen.

## 2026-12-04

Builds: JinxMesh for Meshtastic `2026-12-04-1608`, JinxMesh for MeshCore `2026-12-04-1610`, JinxMesh for Reticulum
`2026-12-04-1551`, all from firmware `2.8.3.7e801e1`. Reticulum is experimental: it runs on the M9, but
not every feature has been tested. MeshCore is experimental but functional. Both probably have bugs, minor
or major, that keep them from doing everything their network's specification allows. The three builds were
each run on an M9; most of what is listed here was checked in the simulator only, against stock peers of
each network.

All three builds:

- An unnamed device takes the name of its build's network and the end of its number ("Meshtastic 1a2b",
  "MeshCore 1a2b", "Reticulum 1a2b") at its first start, whichever build it came from. A name that was set
  is left alone. Not run on a device yet.
- Going from one build to another needs a first install with an erase. An update, or the full image written
  at `0x0` without an erase, keeps the other network's nodes, channels, and chats.

JinxMesh for Meshtastic:

- TAK mode: the position goes out on the team's channel and on no other, and the ordinary broadcast on the
  first sharing channel stops while the mode is on. It is as exact as that channel's Position setting, in
  the broadcast, in alarms, and in chat (it was always exact, and went out on the first channel that shared
  a position, often the public one). A team channel with position off sends none. Switching the mode on says
  where the position goes and warns of a channel that shares no position or is public.
- TAK mode: a node that asks for the position gets an ordinary position, and the wardrive ping is one too.
  Team chat lands in ATAK's "All Chat Rooms". Not tried against ATAK.
- TAK alarms: every alarm is shown; the sound and the screen wake-up happen at most once per sender in
  5 minutes and once in 20 seconds overall.
- "Send to a node" (a channel) and "Invite a node" (a team) send a direct message with the standard
  Meshtastic channel link, encrypted to that node: `Channel # name: https://meshtastic.org/e/...` or
  `TAK team # name: ...`. A Meshtastic app shows a link to tap; JinxMesh asks "Add the channel # name?" or
  "Join the team # name?" for any such link in a direct message encrypted to it. The message is in the chat
  on both devices, key included, and nothing claims the channel was added. Invitations of older builds are
  still taken. The encrypted message on the air and the Android and iOS apps were not tried. No warning
  when the link's radio settings differ from the receiver's.
- "Invite a node" and "Save the team to the card" refuse a channel whose key is public in any form: the
  default key, also written out, or no key on a public primary channel.
- Ping (node menu) goes out with the configured hop limit and crosses relays. A node that shares no position
  answers "... is reachable (it shares no position)" where it said "did not answer". A stock 2.8.3 relay can
  drop the answer on a public channel as a repeat.
- Direct messages and reactions go out with the configured hop limit (3 when unset), not one guessed from
  how far the node was last heard.
- Waypoints: one this device shared has "Delete for everyone" and "Delete on this device only". Only for
  waypoints shared from this build on.
- Wardrive: the ping defaults to the first private channel that shares the position (it was the public
  one). Public channels are marked "(public)", and "Ping now" on one says "(public: few answer)".
- Fetch missed messages: a fetched reply shows its quote, a fetched reaction sits on its message. With no
  server heard, every known node is offered (30 at most), routers and favorites first.
- Settings, Radio, Frequency slot: the number of slots, the public slot, and the frequencies are the radio's
  own. This corrects EU_866, EU_N_868, and the amateur regions; TinyFast and TinySlow are 15.6 kHz wide. In
  regions with a fixed public slot the row still reads "By name (n)".
- "Announce me now" (Settings, Position) reads "Sends my node info"; it and the Location key say "Node info
  sent". Settings, Position names the channel that broadcasts and those that answer on request.

JinxMesh for MeshCore:

- Fixed: a received channel message could restart the device (build `2026-12-03-1607`).
- The region list is the one MeshCore's own apps offer, 27 entries under their names there. "USA and
  Canada" is now "USA" and "Canada", Australia and New Zealand are separate. Spreading factor 5 to 12. The
  list changes now and then and is taken anew with a release.
- New settings: "Path hash size" (1 to 3 bytes, set by the region) and "Region scope" (what is sent through
  the mesh is marked for a named region). The scope was checked against MeshCore's formula, not against a
  repeater that filters by region; private regions with a key of their own are not supported.
- Adverts through the mesh go out only when asked, by default; the choices are 12, 24, and 48 hours. A device
  on the old default of 12 hours is now on "Only when asked". After the first region choice a note says how
  to advert through the mesh.
- Hashtag channel names are case-sensitive, as on stock MeshCore: a channel typed "Vermont" was `#vermont`
  on the air and is `#Vermont` now. Channel names run to 31 bytes when typed on the device.
- A typed channel key is 32 hex digits or base64, and 16 bytes. "Share by QR code" shows a `meshcore://`
  link for MeshCore apps, and "My key" shows one that adds this device as a contact. A channel with a
  32-byte key still works between JinxMesh devices and cannot be shared. The codes were not scanned with a
  MeshCore app.
- Direct messages show "sent", then "received" when the other side confirmed, or "not confirmed". The
  answer to any of the three tries confirms a message, a message repeated by its sender is shown once, and
  a long message is never cut beyond the limit.
- A message to a repeater, room server, or sensor is not sent: "failed: needs a login". A post of a room
  shows its author in front.
- Contacts: favorites and everyone there is a direct chat with are kept when the list is full. "Remove"
  removes the contact for good, until its next advert.
- A private-channel member whose advert was not heard shows as "Member aabbccdd". When many new names come
  up on a channel at once, their messages are shown under "Others on the channel"; 40 names are remembered.
- A channel message from someone with this device's name is shown, and a name is matched to the contact of
  that name heard last. A contact's changed position is taken at once.
- Waypoints, TAK packets, and invitations to a contact not known to run JinxMesh are tried once, not three
  times.
- No "Position" and no "Fetch missed messages" in channel menus; waypoints and the team's channel take
  private channels only.
- The clock is kept across restarts and never goes back. The radio send no longer holds the device up while
  a frame goes out; this was not checked on a device by itself.
- Not fixed: the packets JinxMesh devices use among themselves have no type assigned by the MeshCore
  project (other MeshCore programs receive them and make nothing of them; a clash with a future type is
  possible); logging in to repeaters and room servers is not built; the Bluetooth row is still shown.

JinxMesh for Reticulum:

- Network stamps, which RNS 1.6.2 asks for: announces, path requests, and link requests carry them, made in
  the background. The announce stamp is made once per identity and kept; on an M9 it took 209 seconds. Until
  it exists the status says "stamp in work" and nodes on RNS 1.6.2 or later do not hear the device; older
  ones do. Checked in the simulator against RNS 1.6.2 with LXMF 1.3.2 and RNS 1.6.1 with LXMF 1.3.1.
- Those heard and the paths to them are kept across a restart: a contact can be written to right after
  one (it failed until the contact announced again).
- A message from a sender not heard yet is shown at once, marked "[Unverified sender] ", and checked when
  the sender's announce comes (it was withheld, and could be lost while the sender saw "delivered").
- Messages carry the stamp or ticket their recipient asks for (they were dropped by recipients that
  enforce stamps). Too high a cost fails with "the recipient asks for too costly a stamp". Tickets are
  forgotten at a restart.
- Propagation nodes on LXMF 1.3.2 work; leaving a message with one is estimated at 1 to 3 minutes of work
  on the device. With "auto", a node that has held or handed over a message is kept ("(used before)") and
  not replaced by a nearer one. A device that has never used a node still takes the first it hears.
- The Wi-Fi server is given by host name or address. A server that goes silent without closing the
  connection is noticed within about half a minute, and the device connects again, looking the name up
  anew. A connection that keeps dropping brings one announce at once and one more after 3 minutes.
  Simulator only.
- LoRa: an airtime limit per hour that follows the region's duty cycle (`airtime_percent` in
  `/prefs/rns.cfg`), and RNode's preamble rule. Not run on a radio.
- With no frequency set, the default is the middle of the band of the Meshtastic region the device carries
  (869.525 MHz for EU_868); US and unset stay at 915.000 MHz. A device in another region that never saved
  its Reticulum settings changes frequency with this update.
- Messages outside a link are encrypted to the ratchet key a peer announces. A flood of link requests is
  answered only up to a small allowance. A relayed path request keeps its stamp (not run).
- The node list says "LXMF" and shows Reticulum's hop count; MECP does not open and says why; the Bluetooth
  row reads "Bluetooth (Meshtastic app only)"; the Home radio tile shows how many were heard; a message with
  nothing to read is not shown; names are cut at a whole character; a device without a clock takes the time
  from the announces it hears.
- Not fixed: the LoRa receive path is still polled, and the send blocks; the device publishes no ratchets
  of its own, so a single packet to it has no forward secrecy; unverified messages cannot be refused by a
  setting.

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
