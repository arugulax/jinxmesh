# JinxMesh user guide

JinxMesh is a keyboard-driven interface for the Elecrow ThinkNode M9. It replaces the stock touch
interface with one that is worked entirely from the keys and the d-pad. This guide is for someone
who owns an M9 and has just flashed JinxMesh onto it.

JinxMesh comes as three builds with the same screens, maps, and apps. An M9 runs one of them, and
the start screen and **Settings > System > About** say which.

| Build | Network | State |
|---|---|---|
| JinxMesh for Meshtastic | The Meshtastic mesh (firmware 2.8.3) | The main build |
| JinxMesh for Reticulum | Reticulum, with LXMF messages | Experimental |
| JinxMesh for MeshCore | A MeshCore mesh | Experimental but functional |

"Experimental" means the build runs on the M9, but not every feature has been tested. "Experimental but
functional" means it works. Either probably has bugs, minor or major, that keep it from doing everything
its network's specification allows.

The three cannot hear each other, and going from one to another is a first install that erases the
device ([INSTALL.md](INSTALL.md)). An update, or the full image written without an erase, keeps the
other network's nodes, channels, and chats, which mean nothing on the new one. Most of this
guide is the same for all three. It is written for the Meshtastic build; what differs on the other
two is in [section 15](#15-jinxmesh-for-reticulum) and [section 16](#16-jinxmesh-for-meshcore), and TAK mode
on each build is under [Team](#team-tak-mode).

JinxMesh is an unofficial hobby project. Meshtastic is a trademark of Meshtastic LLC; JinxMesh is
not affiliated with or endorsed by Meshtastic LLC, the MeshCore project, or the Reticulum project.

Related documents: [INSTALL.md](INSTALL.md) for flashing, [MAPS.md](MAPS.md) for building vector
maps, [REFERENCE.md](REFERENCE.md) for file formats and protocols, and the
[README](../README.md) for an overview.

## 1. First start

After a full install the device has no region set. Until you set one, the radio and the GPS stay
off: you see no nodes, no position, and nothing you send goes anywhere. The Radio tile on Home
says "No region".

1. Go to the Settings tab. While no region is set, **Radio** is the first row and says "Set the
   region".
2. Open it and choose **Region**. Pick where you are; this sets the legal frequency band. The
   radio restarts.
3. Under **Settings > Device**, give the device a long name and a short name (up to four
   letters). Renaming restarts the radio after a few seconds. A device that was never named calls
   itself after its build's network and the end of its number, for example "Meshtastic 1a2b",
   "MeshCore 1a2b", or "Reticulum 1a2b", whichever build it came from. A name you set is left alone.

Other things worth knowing on day one:

- Position sharing is off on the default channel after a full install. Turn it on under
  **Settings > Position** if you want others to see you.
- On its very first start the firmware updates the radio chip's own firmware. This takes about
  8 seconds. Leave the device powered.
- A later update keeps your settings, channels and chats. A full install wipes everything, as long
  as the device is erased first: the full image written at `0x0` without an erase leaves the
  settings where they were.

## 2. The keys

| Key | Does |
|---|---|
| d-pad | Move |
| OK (Enter) | Open, choose, send |
| OK held | The menu for whatever has the focus |
| BACK | One step back; closes a popup |
| Home | The Home tab. Pressed on Home with nothing open, it turns the screen off |
| Chat | The Chats tab |
| Preset | In a chat: quick replies. Elsewhere: mentions and unread messages |
| Location (the map marker) | The map on your own position, following it. Settings, Display, Location key gives it another job: announce this device, Nearby, Compass, Navigate, Emergency messages, Trip, or no action |
| Location held | GPS on or off |
| MAP | The Map tab. On the map, switches between moving the map and the tab bar |
| Del | Backspace |
| CTRL | The control center, from anywhere; again closes it |
| `@` | The list of mentions and unread messages |

A key the interface has no use for shows a small note, "Key 0xNN", with the code it sends.

## 3. Moving around

**Tabs.** There are six: Home, Chats, Nodes, Map, Apps, Settings. On the tab bar, Left and Right
change the tab and Up or OK goes back into the screen. In lists, Left and Right move to the
neighboring tab directly. From the Home tiles, Down from the bottom row reaches the tab bar.

**The rule for OK.** OK does the obvious thing: open, choose, send. Holding OK opens a menu of
everything else you can do with the item in focus. If you are looking for a function, hold OK.

**Popups.**

- List: Up and Down move (and wrap around), Right or OK chooses, Left or BACK closes. Typing a
  letter jumps to the next entry that starts with it. Home closes the popup and goes Home.
- Text field: type, Left and Right move the caret, Del deletes, OK applies, BACK cancels.
- Info page: Up and Down scroll.

**Top bar.** It shows the device's name, battery or power, the clock, and small symbols for
Bluetooth, Wi-Fi (dim while it connects) and GPS (dim while there is no fix). Marks appear for
muted sound and for a running Wardrive log ("Log").

**Apps run on top of Home.** BACK inside an app returns to where you opened it from. Trip,
Wardrive, Stopwatch and Timer keep running when you leave their screens, with the screen dark,
and behind the lock.

## 4. Home and its tiles

Home is a grid of twelve tiles, four wide and three high. Each tile shows a live value and opens
its page with OK. The default layout is Time, Inbox, Radio, GPS, Battery, Nodes, Nearby, Town,
MECP, Compass, Trip, Timer.

Available tiles: Time, Inbox, Radio, GPS, Battery, Nodes, Nearby (the closest node), Airtime
(channel use and your own transmit share), Town, Trip, MECP, Compass, Wardrive, Stopwatch, Timer,
Navigate, and Empty for a place you want left free. Apart from Empty, no tile can be on Home
twice.

What OK opens: Time opens the time zone, Inbox the list of chats, Radio the region, GPS the map,
Battery this device's details, Nodes the node list. An app's tile opens the app. An empty place
opens the Home manager.

**OK held on a tile** offers:

- **Color of ...**: a border in one of eight colors, with the tile in a shade of it.
- **Arrange tiles**: the Home manager.
- **Apps**: the Apps tab.

**Home manager ("Arrange tiles").**

- Arrows move over the twelve places. Below the last row is "Default layout".
- OK on a place opens the catalog; the tile you pick goes there, swapping places if it is on
  Home already.
- OK held on a place picks the tile up. The arrows carry it; OK, OK held or BACK puts it down.

Every change is saved at once. You can also add or remove an app's tile from the Apps tab: hold OK on the app and choose "Add to
Home" or "Remove from Home". On a full Home it asks which tile should make room.

## 5. Chats

**The list**

- Up and Down move; OK opens the chat.
- Typing searches all messages. `@` opens mentions and unread messages.
- OK held on a channel: Mark as read, Pin to top, Quick reply, Mute, Position (precision), Show
  on the map (only the nodes heard on this channel), Channel settings, Search messages, Delete
  the messages.
- OK held on a direct chat: Mark as read, Pin to top, Quick reply, Mute, Node details, Search
  messages, Delete chat.

**Pinned chats** lead the list in the order you put them. New messages do not reorder them. A
pinned chat offers Unpin, Move up and Move down in its menu, and the menu stays open so you can
move a chat several places. You can pin up to 16 chats. Below the pins, chats with unread
messages come first, then the most recent.

**Inside a chat**

- Type to write. Left and Right move the caret. OK sends.
- Up and Down pick a message. OK on a picked message quotes it in your next message. On an empty
  draft, Del removes a pending quote.
- OK held on a picked message: Reply, React, Details.
- OK held in the composer (or the Preset key): quick replies, sent right away; your draft stays.
  The same list ends with "Emergency message (MECP)" and "Edit this list".
- Drafts are kept per chat, up to 200 bytes. Each chat keeps 1,000 messages across restarts.

**How far your message got.** Under your own messages a short status shows: "sending", "sent to
mesh" (another node relayed it), "received" (a direct message that the addressee itself confirmed; a
confirmation from any other node only counts as "sent to mesh"), "sent
to mesh, not confirmed", "failed to send to mesh", or "failed:" with the radio's reason (no such
channel, too long, airtime limit, key not known, and so on). The message details spell it out.

Direct messages and reactions go out with the hop limit set under Settings > Radio (3 when none is
set), however near or far the other node was last heard.

## 6. Nodes

- Up and Down move. Typing filters by name; Del edits the filter.
- OK opens the details: when it was last heard, hops, signal, battery, position, the channels it
  was heard on.
- OK held opens the node menu: Message, Details, Show on map, Arrow to last reported position,
  Navigate to last reported position, Trace route, Ping, Add to favorites, Mute, Signal history,
  Color, One of my nodes, Ignore, Remove.

**Color** sets the color of the node's chip in lists and its mark on the map. **One of my
nodes** puts a green ring around both, so your own devices stand out.

**Trace route** opens a popup that stays up and reports what was sent, how far it got, the route,
or why it failed. You can leave it with BACK; the answer shows when it comes.

**Ping** asks the node for its position and goes out with the hop limit of Settings > Radio, so it
crosses relays. Any answer counts: "... is reachable", or "... is reachable (position not shared)"
when the node answers that it has none to give. "... did not respond" means nothing came back. On a
public channel a stock relay can drop the answer as a repeat of the node's last position report; on a
private channel that does not happen.

## 7. Map

**Keys**

| Key | Does |
|---|---|
| Arrows | Pan (this leaves follow mode) |
| `+`, `=` or `i` | Zoom in |
| `-` or `o` | Zoom out |
| OK | Follow your own position |
| `n` | Jump to the next node that has a position |
| `v` | Next view: all nodes, favorites, then each channel |
| OK held | The map menu |
| MAP | Switch between moving the map and the tab bar |

The chip at the top left shows the zoom, "stretched 2x" or "4x" when the picture is enlarged from
a lower zoom level, Follow or Free, and Online while tiles are being fetched. The chip at the top
right shows the node you are looking at with its distance, or how many nodes are on the map.

**The map menu (OK held):** the target node, Show (the view), Map style, Layers, Drop a waypoint
here, Waypoints, Show or hide my trail, Clear my trail, Download missing tiles over Wi-Fi.

**Map styles.** Every folder below `/maps` on the SD card is a map style, and Map style lists
them. There are two kinds:

- **Vector maps** (`.jmv` files) are drawn on the device: contour lines, water, roads and trails,
  rails, borders and names. **Layers** in the map menu switches Contours, Water, Roads, Trails,
  Boundaries and Names on or off. Copy the pieces for the land you are in to `/maps/state/` or
  `/maps/province/`. [MAPS.md](MAPS.md) explains where maps come from and how to build your own.
- **Raster maps** are ordinary PNG tiles, loose or packed into one PMTiles archive per style.
  [MAP-DATA.md](MAP-DATA.md) explains how to make one.

Without a card or a map the screen says so; nodes, waypoints and your trail still work on a blank
background.

Map style marks the style in use with ">" and "in use".

**Maps, the map manager.** Settings > Maps, or the Maps tile, lists the regions you downloaded and
every other map on the card with its kind and size. A set of individual tiles shows no size. The ">" marks
the one on the map, and the title shows the free space on the card. A map that is no region offers
**Show on the map** and **Delete**. Every deletion asks first. **Delete all maps** asks "Are you
sure?" and removes every map, contour line, and hillshade, but leaves towns, roads, and waypoints.
Nothing is deleted while a map download runs: stop the download first.

A deleted map is gone from the list at once. Its files are cleared in the background, which can
take minutes for thousands of individual tiles. Maps shows "Deleting: N files so far" meanwhile, and the
work continues after a restart. Until it is done, the files lie in the folder `/.deleted` on the card
and still take up space.

**Downloading maps.** This needs Wi-Fi and a card. Settings > Maps offers:

- **Download a region:** contour lines and hillshade of a state or province, from Contournado. With town data and a
  position, the state you are in comes first ("Here: ..."), unless you have it already. After you pick a region, choose
  **Contours + hillshade**, **Contours**, or **Hillshade**, each with its size. Hillshade is by far the larger: for
  Vermont 2.3 GB, against 81 MB for the contour lines. What you leave out can be added later with **Add hillshade** or
  **Add contours** in the region's menu. Then the region's neighbors are offered: OK marks the ones you also want, with
  the same choice. They download one after another. A region's OpenFreeMap map
  comes in parts of up to 50 MB, each started by you.
  The lists of countries and regions are kept on the card (`/geo/contournado`). They open at once, and one older than a day
  is brought up to date in the background. The first time, a list says "Loading the list..." for some seconds: you can
  leave it and do something else.
- **Map, 25 miles around <town>:** the OpenFreeMap map of the area around you, as one download. It is offered when your
  position is known and no map on the card covers it.

An OpenFreeMap map shows route numbers when zoomed out, the names of main roads from zoom 13, of streets from 14, and of
trails, tracks, and service roads from 15.

A download continues behind a dark screen and pauses while the Map tab is open. When Wi-Fi drops, Maps says "Wi-Fi
disconnected" and the download continues by itself once it is back. Other trouble with the connection is tried again for
some minutes. After that the region is listed as "Paused": open it and choose **Continue**. A restart or **Stop** keeps
the files of a region that are complete ("3 of 10 files"), and **Continue** in the region's menu fetches the rest.

**Update** in a region's menu compares its files with the ones Contournado has now, by their checksums, and downloads
only those that changed. It keeps to your choice: a region with contour lines alone gets no hillshade from it.
Contournado's maps change only rarely, so most of the time there are no updates. For an OpenFreeMap map it downloads the newest map, which changes about every week, from the start.

**Views.** A view limits which nodes the map shows: all nodes, your favorites, or the nodes heard
on one channel. The radio keeps no member list for a channel, so a channel view shows nodes that
have been *heard* on that channel. Someone who has the channel and has sent nothing does not
appear until they do. Your own position, trail and waypoints are in every view.

**Waypoints.** "Add a waypoint here" asks for a name, then whether to keep it on this device or
share it on a channel. Waypoints sent by others, including from a paired phone, are added to the
list. From the Waypoints list you can show one on the map, navigate to it, or delete it. A waypoint
this device shared on a channel offers **Delete for everyone** (the others on that channel drop it
too) and **Delete on this device only**; this works for waypoints shared from the build of 2026-12-04
on, because the channel is remembered from then. The device keeps up to 32.

**Trail.** Your own track is drawn as you move. You can hide it (which also pauses it) or clear
it.

**Border warning.** With vector maps in use, the device tells you when a country's border is
500, 250 and 100 m away and when you have crossed it. Switch it under Settings > Sounds, "Warn
near a country's border".

## 8. Apps

The Apps tab lists the apps, each with a line about what it is doing right now. Up and Down
move, a letter jumps to the next app starting with it, OK opens.

### Navigate

Navigate finds a route by road, or on foot over roads and trails, and guides you turn by turn. It
needs road data for your area as `/geo/roads.bin` on the card and a GPS fix. Without the file the
screen tells you where it goes.

**Choosing where to go**

- **A node:** hold OK on it anywhere, then "Navigate to last reported position". You are offered
  a straight line (the arrow), by road, or on foot.
- **Anything else:** press OK in Navigate while no route is active. The choices are Coordinates,
  A waypoint, Saved route, and Plan a route with several stops.
- **Coordinates** are typed as decimal degrees, latitude first, for example `44.2601, -72.5754`
  or `44.2601 N 72.5754 W`.

**While a route is active**

- The screen shows the next turn with its distance and the road it leads onto, then what is left
  and an estimated time.
- OK switches between the next turn and the list of all turns.
- The route is drawn as a line on the map.
- If you stay off the route for 8 seconds (70 m by car, 40 m on foot), a new route is found.
- OK held: Show on the map, Recalculate route, Switch between driving and on foot, Straight line,
  Next stop, Previous stop, Other destination, End navigation.
- BACK leaves the screen; the route stays until you end it.

**Routes of several stops.** A route can have up to 1,024 stops. In the planner you add stops by
coordinates, from a waypoint, or "where I am", name them, reorder or remove them, and save the
route by name on the card. On arrival at a stop the device names the next one and carries on. If
you start a route more than 50 m from its first stop, it asks whether to go to the starting point
or join the route from where you are. Saved routes are plain text files, so you can also write
them on a computer (see [REFERENCE.md](REFERENCE.md)).

Routes are worked out on the device and are estimates: the road data has no turn restrictions,
speed limits or seasonal closures. Use your own judgment.

### Nearby

Who is close, how far, and which way.

- The list shows every node with a known position, nearest first, with bearing, distance, age,
  and the signal of nodes heard directly. Typing filters by name.
- A position shared with reduced precision shows its radius ("±") and is never shown closer than
  that.
- Right switches to the line view: your device in the middle, north up, a line to each of the
  nearest 24 nodes, and a ring whose distance is named at the lower right. Left goes back to the
  list. The line view needs your own GPS fix.
- OK opens the pointer page for a node: an arrow on a ring, distance, bearing and age. OK held
  opens the node menu.
- Without a GPS fix the list is sorted by last heard and shows no distances.

"fix 5 min" is the age of the position itself. A bare "5 min" is when the node was last heard;
after a restart all ages are of that kind until the node reports again.

### RF monitor

- Two gauges at the top: "Channel" is channel utilization, "Own TX" is the share of the last hour
  your radio transmitted. Each has ten minutes of history.
- Below: the radio's counters (packets sent, received, bad, duplicates, relayed, dropped), noise
  floor, nodes online, uptime, free memory.
- Then the last 20 packets heard directly, newest first, with time, RSSI and SNR.
- OK on a counter asks the radio for fresh numbers. OK on a heard node opens its menu.

### MECP (emergency messages)

MECP is an open format for short emergency messages that any mesh client can carry. JinxMesh
lets you write one by picking plain-English phrases, and shows incoming ones as cards instead of
raw codes. Open it from Apps, or in a chat with OK held in the composer.

Writing takes four steps. BACK or Left goes one step back and keeps everything.

1. **How serious:** Routine, Safety, Urgent, or Mayday. The last row switches "This is a drill".
2. **What:** 109 phrases under their categories. Left and Right jump a category. Typing searches
   phrases, categories and everyday words such as "hurt" or "stuck". OK picks or unpicks, up to
   eight. OK held, or the row "Continue with n picked", goes on.
3. **Details,** all optional: number of people, your position, the time, a call sign (remembered
   for next time), a reference, how long until you arrive, and a note. The top line counts bytes
   out of 200; only the note is ever cut.
4. **Review and send:** the card as a receiver sees it and the exact line that goes on air. "To"
   starts on the public channel, or on the chat you came from. For Urgent and Mayday you must
   hold OK to send, so a slip cannot raise an alarm.

On a received card, OK held offers Show on the map, Show direction, Answer: Acknowledged, Reply with other phrases, and View original message.

An Urgent or Mayday message that is not a drill alerts and wakes the screen even in a muted chat,
unless the alert mode is Silent. Nothing is ever sent without a key press; there is no automatic
beacon. Phrases are in English only; the codes on air are the same in every language.

### Town locator

Says in words where you are. It needs `/geo/towns.bin` on the card.

- The top shows the town, county and state your device is in, and "Near the ... line" when you
  are close to a town line.
- Below are the towns around you, nearest first, with distance and direction.
- Typing finds towns by the start of their name. OK on a town opens the pointer page; OK there
  shows it on the map.
- Town names also appear on MECP cards that carry a position, in node details, and on the pointer
  page.

### Trip

- OK starts, pauses and resumes. OK held: Reset the trip, Reset the odometer (asks again), Send
  the track by Bluetooth.
- Shows trip distance, elapsed time, moving time, average while moving, fastest stretch, and a
  lifetime odometer that counts whether or not a trip is running.
- It needs a GPS fix with at least four satellites and the time.
- Distance is counted from fix to fix, and fixes reach the screen about once a minute, so a
  winding path reads short. Steps under 20 m are ignored so that standing still does not add up.
- A running trip also writes its track to `/apps/trip/` on the card. The trip survives a restart.

### Wardrive

Wardrive logs where the mesh is heard and how well, as a CSV file on the card for mapping on a
computer later.

- OK starts or stops logging. It keeps logging on every screen, with the screen dark, and after a
  restart. "Log" shows in the top bar.
- One row is written for each packet heard directly (at most one per node every 5 seconds), and
  one for every quiet minute, so you also record where nothing was heard.
- By default it only listens and sends nothing. In the menu (OK held) you can choose a mode that
  also pings every 1 to 30 minutes on a channel of your choice, asking nearby nodes to answer.
  No ping is sent while the channel is busy.
- The ping goes out on the first private channel that shares your position, unless you choose
  another. Only nodes that have the channel answer. The list marks public channels "(public)": on
  those few nodes answer, because stock relays drop such answers as repeats, and "Ping now" says
  "(public: few responses)".
- The menu also has Ping now, Mark this place (a numbered row in the log), and Send the log by
  Bluetooth.
- It needs an SD card and the time, and stops by itself below 50 MB free.
- Rows are written to the card every few seconds, so a row can reach the file up to about 5 seconds
  late. Shut down from the menu writes the rows still held. Pulling the power does not, and can lose
  the last seconds.

The file holds positions and node names. Treat it accordingly.

### Compass

- Shows the heading in degrees and as a direction. The mark at the top of the rose is the device;
  the letters turn around it. Hold the device flat.
- OK opens Calibrate (turn the device every way for 30 seconds), Declination, and Turn the
  reading (0, 90, 180 or 270 degrees, in case north shows up a quarter turn off).
- Declination is taken from your GPS position by default, or you can type it (west is negative).
  Until one is known the heading is labeled "Magnetic north", afterwards "True north".
- With a working compass, the pointer pages in Nearby, Town locator and MECP turn with the device
  and say "Heading up". Otherwise they say "North up".

### Stopwatch

- OK starts and stops. Space or Right takes a split while it runs. Up and Down scroll the splits.
- OK held: Reset, Save splits to SD card, Clear splits.
- It measures to a tenth of a second and holds up to 99 splits. From three splits on, the fastest
  and slowest laps are named.
- A restart ends it.

### Timer

- Type digits to set a length, read from the right as seconds, minutes, hours: `500` is 5:00,
  `13000` is 1:30:00. Del corrects, OK starts.
- OK starts, pauses and resumes. OK held: Reset, Repeat on or off, Change duration (a list of
  common lengths and the last one used).
- At zero the screen wakes and shows "Time is up" until you press a key, the keys flash if Flash
  is on, and the buzzer sounds unless sound is off. With Repeat on, the next round is already
  running.
- A dark, sleeping device may notice late that a timer is nearly due. Start timers shorter than
  about five minutes with the screen left on.

### Team (TAK mode)

TAK mode makes the M9 a team radio: it reports its position with a callsign, a team color, and a
role, shows the team members it hears, raises and shows alarms, and has a team chat. The full
description is in [TEAM.md](TEAM.md); this is the short form.

- **Switching it on:** Apps > Team (or the Team tile) > **TAK mode**. Choose your team color and
  role there. The callsign is the device's long name.
- **The team's channel:** a team is whoever shares one private channel and has TAK mode on. Choose
  it in the **Team channel** row. Position, alarms, and chat go out on that channel and on no other;
  the ordinary position broadcast on your first sharing channel stops while TAK mode is on. The
  position is as exact as that channel's Position setting. A team channel with position off sends
  no position at all (the row turns orange), and switching TAK mode on says so. It also warns when
  the team channel is public: anyone then sees the team and can raise alarms. With "The first that
  shares my position" in place of a chosen channel, the position goes where the ordinary one went,
  with that channel's precision.
- **Alarms:** every alarm is shown. The sound and the screen waking up happen at most once per
  sender in 5 minutes and once in 20 seconds overall, so a flood of alarms cannot keep the device
  ringing.
- **The team screen:** while TAK mode is on, Home is the team's screen: a plot with you in the
  middle and north at the top, and the members by distance beside it.

| Key on the team screen | |
|---|---|
| Up, Down | Pick a member |
| OK | The member's menu: message, show on the map, arrow, navigate |
| Left, Right | The range of the plot |
| C | A message to the whole team |
| S | Raise the alarm, or cancel your own. It asks first |
| M | The map, showing the team |
| E | The Team settings |
| T | The ordinary tiles, and back |

- **Bringing others in:** **Invite a node** sends the team's channel to one other node as a direct
  message, encrypted to that device alone: "TAK team # name:" and the standard Meshtastic channel
  link. A JinxMesh device asks "Join the team # name?"; a Meshtastic app shows a link to tap, which
  adds the channel. The message is in the chat with that node on both devices, key included, and
  its status is that of any message: "received" means the node itself confirmed it, not that anyone
  joined. The join prompt names the sender and gives the node number. In the chat the link is not
  shown: the line reads "Channel invitation from <name> (!<node number>)", or "Channel invitation sent"
  under your own. The link is not stored, so after a restart the sender has to send it again. **QR code for phones** shows the channel for the Meshtastic app. **Save team to SD
  card** and **Load team from SD card** move it as a file, which holds the channel's key.
  Invite a node and Save the team refuse a channel whose key is public in any form: the default
  key, also written out, or no key of its own on a public primary channel.

What TAK mode reaches depends on the build:

| | Meshtastic | MeshCore | Reticulum |
|---|---|---|---|
| Team screen, alarms, team chat between M9s | Yes | Yes, between JinxMesh devices on MeshCore | No TAK mode |
| Seen by ATAK and the Meshtastic apps | Meant to be; not tried against ATAK yet | No | No |
| Invite a node | Yes, as a direct message with the channel link; any Meshtastic node can take it | Yes, to JinxMesh devices only | No |
| QR code for phones | Yes | Shown, but no phone app reads it for MeshCore | No |
| The team's channel | A private Meshtastic channel | A channel with a key of its own | None |

On the Meshtastic build the position goes out as a TAK packet **in place of** the ordinary position
broadcast while the mode is on, so Meshtastic devices outside a TAK application stop seeing you
move on their maps. A node that asks for your position still gets an ordinary one, and the wardrive
ping stays an ordinary position too. A TAK packet has no field for precision, so ATAK draws a reduced
position as if it were exact. Team chat lands in ATAK's "All Chat Rooms". On the MeshCore build TAK packets go only to a channel with its own key, never to the
public channel or a hashtag channel, and only other JinxMesh devices on MeshCore read them.

### Newer apps, described in their own documents

- **Plugins:** apps written in Lua, from `/plugins` on the card or built in (Radar), listed below the others.
  See [PLUGINS.md](PLUGINS.md).
- **Fetch missed messages:** in a channel's menu (Chats, hold OK): asks a store-and-forward server for the
  messages of the last hour to the last day. A fetched reply shows its quote and a fetched reaction sits
  on its message. With no server heard, every known node is offered, routers and favorites first, then
  by last heard (30 at most); only a node that is a server answers.
- A single message is deleted from its menu (hold OK on it), an emergency message also from the MECP list.

## 9. Settings

Up and Down move, Right or OK opens or changes a row, Left goes back to the list of pages. The
pages are in alphabetical order, with System at the end. Radio is first only while no region is
set. On the Reticulum build a Reticulum page takes the place of Channels and Radio; on the MeshCore
build a MeshCore page takes the place of Radio.

A channel's menu (hold OK on it under Channels) has **Send to a node**: the channel with its key
goes to one other node as a direct message that only that device can read, "Channel # name:" and
the standard Meshtastic channel link. A Meshtastic app shows a link to tap. A JinxMesh device asks
"Add the channel # name?" for any such link that comes in a direct message encrypted to it, and
keeps the offer as the first row of Channels ("Offered: # name") until you answer. The prompt names
the sender and gives the node number. The chat shows "Channel invitation from <name> (!<node number>)"
(under your own message, "Channel invitation sent"), never the link, and the link is not stored: after
a restart the sender has to send it again. "Received" under it means the node itself confirmed the
message, not that the channel was added. Nothing warns
when the link carries radio settings that differ from yours.

Settings for the firmware's modules (MQTT, telemetry and the rest), security keys and remote
administration are not in JinxMesh. Use a phone app or the Meshtastic command line for those.

### Channels

Lists your channels and "Add a channel". Adding asks for a name and then a key. OK held on a
channel: Open chat, Rename, Change key, Share by QR code, Mute, Position, Delete (not for the
primary). Deleting a channel moves the later ones down a slot. Changes made from a phone show up
here without a restart.

### Sounds

- **Notifications:** which messages sound: all, direct messages only, or off.
- **Notification tone,** and separate tones for a direct message, an emergency message and the
  timer. You hear each tune as you move through the list. Besides the built-in tunes, the lists
  include your own from `/tones` on the card.
- **System sounds** (start and shutdown tunes, GPS, keys) and **Screen on and off sound.**
- **Flash keyboard for new messages, Wake screen for new messages, Country border alert.**
- One row per channel: alerts as usual, muted, or a tune of its own.

### Device and Display

**Device:** long name, short name, role (Client suits a handheld), time zone.

**Display:** look (dark or light), brightness, screen off after, units (metric or imperial), 12
or 24-hour clock, keyboard light (Off, On, Auto), lock when the screen sleeps, names in chats
(short or long), your list of quick replies, and what the Location key does.

### Position and Bluetooth

- **GPS** on or off (the radio restarts), **Share every** (how often your position is
  broadcast), **Announce now** (sends your node info: "Node info sent"), **My position**
  (coordinates, altitude, satellites).
- One row per channel with the precision your position is shared at. The radio broadcasts only
  on the first channel that shares; the others answer when asked. Each row says which: "Broadcast"
  or "On request". In TAK mode the broadcasting channel is the team's channel. Channels with the
  public default key are limited to about 700 m precision.
- **Bluetooth** is a single row, on or off. See [Bluetooth and phones](#12-bluetooth-and-phones).

### Radio

In order: Transmit power, Hop limit, Transmit (on, or off for listening only), Frequency slot,
Override MHz, Modem preset, Region. Choosing the Custom preset adds rows for bandwidth, spread
factor and coding rate. Everyone on a mesh needs the same preset and the same frequency. The hop
limit applies to everything the device sends itself: channel messages, direct messages, reactions,
and pings.

**The frequency slot needs a moment of attention.** The list starts with the public slot of your
preset by name, for example "20 · 906.875 MHz · LongFast". Then comes "By channel name (n)", then
all the numbered slots. How many slots there are, which one is the public slot, and each slot's
frequency are the radio's own figures for your region and preset, so the list matches what the radio
tunes to, also in the regions with a fixed public slot (EU_866, EU_N_868, the amateur bands). In
those regions the row still reads "By name (n)".

- The **public slot** is where the public mesh of that preset lives.
- **By channel name** makes the radio work out the slot from the name of your primary channel.
  If your primary channel still has the default name, that is the public slot. If you gave your
  primary channel a name of its own, "By channel name" lands on a *different* frequency than the
  public mesh. That is fine for a private group whose members all use the same channel name, and
  it is the usual reason a device suddenly hears nobody.
- If you want a custom primary channel *and* to stay on the public mesh's frequency, pick the
  public slot explicitly.

An override frequency, when set, wins over the slot.

### Wi-Fi and files, System

**Wi-Fi and files:** Wi-Fi on or off, Network (scan and pick, or type a name), Password, Saved
networks, Status, Fetch missing map tiles, Receive files, Browse the SD card. See
[Wi-Fi and files](#13-wi-fi-and-getting-files-onto-the-card).

**System:** SD card (free and total space; OK opens the files), Restart, Shut down, Reset the node
list, Clear all chats, Factory reset, About. About
shows the firmware version, "Built yyyy-mm-dd hh:mm" for the build you are running, your node,
the radio settings, and below that the license and credits.

## 10. Control center

CTRL opens the control center from anywhere. Up and Down move, Left and Right change a value, OK
steps to the next value. The rows are Turn the screen off, Keyboard light, Alert (Sound, Flash,
Sound + flash, Silent), Brightness, Screen off after, GPS, Bluetooth, Wi-Fi, Lock the screen.
GPS and Bluetooth restart the radio, so they ask first.

## 11. Lock screen

Lock the screen from the control center, or let it lock whenever the screen sleeps (Settings >
Display). The lock screen shows the clock and what is waiting. Only holding OK unlocks. This is a
guard against keys pressed in a pocket, not a security feature: there is no code.

## 12. Bluetooth and phones

Turn Bluetooth on under Settings > Bluetooth or in the control center; the radio restarts once.

- Bluetooth and the screen work at the same time. Text messages and waypoints you send from a
  paired phone show on the M9's screen, and what you send from the M9 shows in the phone app.
- Turning Bluetooth on does not take the screen over. The pairing screen appears by itself when a
  phone asks to pair, and shows the PIN to enter on the phone.
- JinxMesh uses one-time PINs: a new one for each pairing, shown only while a phone pairs and for
  at most 60 seconds. If a fixed PIN or no PIN was set from an app, the Bluetooth screen offers to
  change to one-time PINs with OK. A fixed PIN is never displayed.
- On the lock screen the PIN stays hidden until you hold OK.
- On the Bluetooth screen, BACK closes it and keeps Bluetooth on. Holding OK turns Bluetooth off.
- The device accepts one Bluetooth connection at a time.

A web page or tool can also use Bluetooth to send a destination or a whole route to Navigate, and
to fetch the logs in `/apps` from the card. The protocol is in [REFERENCE.md](REFERENCE.md). This
route inbox has only been run in the simulator so far.

## 13. Wi-Fi and getting files onto the card

Maps and data files are large. The M9's SD card is built in and cannot be taken out, so files go
onto it through the device, in one of three ways.

| Way | Speed | Good for |
|---|---|---|
| The upload page over Wi-Fi | About 300 kB a second | Maps and anything large |
| The USB cable, with a tool that speaks the serial file protocol | About 3.5 MB a minute | Small files, no Wi-Fi |
| Bluetooth | Slow, and from the card only | Fetching logs |

**Joining a network.** Settings > Wi-Fi and files > Network scans and lists what it finds; pick
one and type the password. The password shows while you type it; Up hides it behind stars and shows it again. Once saved it is never shown. Up to eight
networks are remembered, and out of reach of one the device takes the strongest of the others.
If Wi-Fi was configured through a phone app instead, the page says "Managed by the radio" and leaves
it alone.

**The upload page.**

1. Turn on **Receive files**. The screen shows an address, port 8080, and a six-digit code that
   is new each time.
2. Open that address in a browser on the same network, enter the code, and choose files and
   where they go.
3. The first time a computer gives the right code, the M9 asks "Accept files from <address>?". Answer
   on the device: Enter says yes, and Esc or anything else that closes the question says no. Until
   then the page waits. Each computer is asked on its own.
4. Turn Receive files off when you are done. While it is on, the device does not sleep.

The page is plain HTTP, not encrypted: the code and the files can be read by others on the network.
Use it only on a network you trust. Wrong codes lock it ("Locked: too many wrong codes" on the
screen); the lock eases with time, one wrong code forgiven about every 30 seconds, and turning
Receive files off and on again clears it. A name with a "~" and a digit is refused, because the card
could read it as the short name of another file. An upload overwrites an existing file of the same
name without asking.

**Browse the SD card** lists folders and files. OK opens a folder, or shows the first 24 kB of a text
file. OK held on a file or folder offers **Open**, **Rename**, and **Delete**. Delete asks first, and
a folder goes with everything in it. A deleted folder is gone from the list at once and is cleared
in the background, as described under Maps. Something in use is refused with a message, for
example a file that is arriving, a map while a map download runs, or the road data while a route
uses it. Sizes are counted in thousands (1 GB is 1,000 MB), as on the card's label. If the card stops answering
(it was pulled without Eject), the device notices after a few failed reads and the list offers "Mount
the card again". **Download missing tiles over Wi-Fi** in the map menu creates an online style that downloads the tiles you look at and keeps
them on the card as a raster map.

**Downloads from the internet** (the map lists and files, and the online tiles over https) are
checked: the M9 verifies the server's certificate and name, and never falls back to an unchecked
connection. "The server's certificate could not be checked" means the check failed, and nothing was
taken from that server. Try another network. The usual causes are a captive portal (a hotel or cafe
sign-in page that must be accepted first), a filter or proxy that intercepts https, or a network
that serves another site's certificate. The clock need not be set.

**What goes where.** Vector map pieces go to `/maps/state/` or `/maps/province/`, a raster style
to `/maps/<style>/`, road and town data to `/geo/roads.bin` and `/geo/towns.bin`, your own tunes
to `/tones/`. The device writes its own files below `/apps/`. [REFERENCE.md](REFERENCE.md) has
the full layout and [MAP-DATA.md](MAP-DATA.md) explains how to make the raster, town and road
files.

If you replace the archive of the raster style that is on screen, pick the style again in Map
style or restart; until then the map can show broken tiles.

## 14. Battery tips

Battery life has not been measured, so there are no numbers here, only what is known to cost
power, most expensive first:

1. **Wi-Fi.** Leave it off when you are not moving files or fetching tiles.
2. **The backlight.** Lower the brightness and use a short "Screen off after". Home pressed on
   Home turns the screen off at once.
3. **GPS without a view of the sky.** Indoors it keeps searching for a long time. Turn GPS off
   (hold Location) when you do not need it.
4. **The upload page left on.** It keeps the processor awake.
5. **Bluetooth.**

Behind a dark screen the processor sleeps while the radio keeps listening; a packet or a key
wakes it, so nothing is lost by letting the screen go dark. An active Navigate route keeps the
GPS receiver and the processor on, so end the navigation when you arrive. The battery percentage uses a curve for the M9's 4.35 V cell. It has not been checked against a
full measured discharge, so treat the last few percent with caution.

## 15. JinxMesh for Reticulum

The same interface on the [Reticulum](https://reticulum.network) network, with LXMF messages: the
people you reach are users of Sideband, MeshChat, NomadNet, and other JinxMesh devices on Reticulum,
over LoRa (RNode devices are peers) or through a Reticulum server on Wi-Fi. It is experimental: it runs on the M9, but not every feature has
been tested, and it probably has bugs, minor or major, that keep it from doing everything Reticulum
allows. In the simulator it exchanges messages with RNS 1.6.2 and LXMF 1.3.2, and with RNS 1.6.1 and
LXMF 1.3.1.

What is different from the rest of this guide:

- **The network stamp, once.** Reticulum 1.6.2 and later listen only to nodes whose announce carries
  a stamp, a piece of work that is costly to make and quick to check. The device makes its own in
  the background on its first start: 209 seconds on the M9 it was measured on, and it can take
  longer. It is made once per identity and kept. Until it exists, the Status row says "stamp in
  work", the Home radio tile says "Stamp in progress", and nodes on RNS 1.6.2 or later do not hear the
  device; nodes on older versions hear it at once. When the stamp is there the device announces
  again by itself. The Status page shows "Network stamp: in progress" with the tries so far, then its
  worth in bits (", improving" while the device works on a better one, which it does once).
- **No region to set, and no channels.** Reticulum has no key that everyone shares, so there are
  only direct messages. The Chats tab lists people, not channels, and there are no channel tiles.
- **Nodes are LXMF addresses.** Whoever announces itself appears on the Nodes tab under its
  announced name, marked "LXMF", with Reticulum's own hop count (1 hop is a direct neighbor). A
  favorite is a **contact**: it is kept when the list of those heard is thinned out. Those heard and
  the paths to them are kept across a restart, so you can write to a contact right after one. A
  node's menu has **Find a path** and **Paper message (QR code)**, a message shown as a code for the
  other side to scan. The Home radio tile shows how many were heard.
- **Settings > Reticulum** has everything of the network:

| Row | |
|---|---|
| My address | Your LXMF address, also as a QR code. It is what others type to write to you |
| Display name | Sent with every announce. Empty: the device's name. Up to 32 bytes |
| Announce now, Automatic announce | Tells the network you are there |
| Add a contact by address | For someone you have not heard yet |
| Status | The links, the network stamp, what was heard, sent, and received, the propagation node, the airtime used, and what was not taken or not answered |
| Send my position with messages | Whoever you write to sees where you are (Sideband's format) |
| Propagation node, Collect stored messages now, Automatic collection | A propagation node holds messages for whoever is away. "auto" takes the nearest one heard, shown as "(nearest, new)", and stays with a node once it has held or handed over a message, shown as "(used before)" |
| LoRa radio, Frequency, Bandwidth, Spreading factor, Coding rate, Transmit power | The radio. Default 125 kHz, SF8, 4/5, 14 dBm, on 915.000 MHz or, when the device carries a Meshtastic region other than US, on the middle of that region's band (869.525 MHz for EU_868) with no more power than the region allows. Everyone on your network needs the same |
| LoRa network name and passphrase, Server network name and passphrase | Close an interface to everyone without the same pair |
| Server on Wi-Fi, Server port | A Reticulum TCP server to connect to, by host name or by address |
| Relay for others | Makes the device a transport node. Off by default. It relays without checking stamps |

- **Messages:** "sent", "delivered", and "failed" show as on the other builds. A message for
  someone who is away can be left with the propagation node. Positions that come with messages go
  on the map; files, pictures, and voice recordings that come with a message are stored in
  `/attachments/<sender>/` on the card. A message that holds nothing to read (an icon, a command)
  is not shown.
- **Unverified senders.** A message from someone whose announce the device has not heard yet is
  shown at once, starting with "[Unverified sender] ", and the device asks for the announce. If the
  signature then does not fit, the chat gets "[The unverified message above was NOT signed by this
  sender.]". Such messages are always shown, and their attachments are stored like any other.
- **Message stamps.** Some recipients ask for a stamp on every message. The device makes it in the
  background before the message leaves: no wait to speak of for a low cost, seconds to half a minute
  for a high one (estimates, not measured on a device). A cost beyond what the device will work for
  fails with "the recipient asks for too costly a stamp"; a link can fail the same way with "the
  peer asks for too costly a link". Current propagation nodes (LXMF 1.3.2) ask for a costly stamp:
  leaving a message with one is estimated at 1 to 3 minutes of work on the device.
- **The Wi-Fi server** is given by host name or address. A server that goes silent without closing
  the connection is noticed within about half a minute, and the device connects again, looking the
  name up anew. A connection that keeps dropping brings one announce on its return and at most one
  more 3 minutes later.
- **Airtime limit on LoRa.** The share of an hour the device may spend sending follows the duty
  cycle of the Meshtastic region the device carries (10 % for EU_868, no limit for US). Over the
  limit a packet is held back, and Status shows "Airtime: ... held back". `airtime_percent` in
  `/prefs/rns.cfg` sets another limit.
- **The clock.** A device with no time from GPS, Wi-Fi, or a phone takes it from the announces it
  hears, but only cautiously: from a favorite, or when three different nodes agree within 10 minutes.
  Without GPS or a phone the time can therefore stay unset for longer. It only moves forward, and a
  real source replaces it.
- **Not there:** TAK mode, MECP (it needs a channel; the app says so and stays off), fetch missed
  messages (the propagation node does that job), trace route and ping, the Meshtastic phone app (the
  Bluetooth row says "Meshtastic app only"), NomadNet pages, voice calls, and group chats.
- **Known limits.** The device uses the ratchet keys its peers announce and publishes none of its
  own, so a message sent to it outside a link has no forward secrecy. The LoRa receive path is still
  polled, not driven by the radio's interrupt. A device that has never used a propagation node
  takes the first one it hears. Tickets that spare a stamp are forgotten at a restart.
- The identity and the passphrases are stored on the device unencrypted.

Maps, Navigate, the Town locator, Trip, the compass, plugins, the upload page, and the display and
sound settings work as described in the other sections.

## 16. JinxMesh for MeshCore

The same interface on a [MeshCore](https://github.com/meshcore-dev/MeshCore) mesh. It talks to other
MeshCore devices and apps in direct messages, channels, and adverts. It is experimental but functional:
it works, but it probably has bugs, minor or major, that keep it from doing everything MeshCore allows.
On an M9 it has exchanged messages with other MeshCore clients on the public channel and on a hashtag
channel; most of the rest has run in the simulator only, against stock MeshCore peers and a stock
repeater.

What is different from the rest of this guide:

- **Region on first start.** MeshCore's radio settings differ by region, so on first start the device
  asks "Device location" and lists the 27 regions MeshCore's own apps offer, under their names
  there: "USA" (910.525 MHz, 62.5 kHz, SF7, 4/5), "Canada", "EU/UK (Narrow)", "Australia", "New
  Zealand (Narrow)", and the rest. A region sets frequency, bandwidth, spreading factor, coding
  rate, and the path hash size its mesh has agreed on. The radio stays off until you choose, and
  starts as soon as you do. Use what your local MeshCore group uses. The settings are under
  **Settings > MeshCore**; later changes to the radio rows apply after a restart.
- **Adverts only when asked.** Nothing adverts through the mesh by itself unless you choose an
  interval. After the first region choice the device tells you how to be found far away: **Advert
  through the mesh** in Settings > MeshCore. A device that was set to the old default of 12 hours is
  now on "On request only"; choose 12 hours again if you want it.
- **Nodes are contacts.** Whoever's advert was heard appears on the Nodes tab under its advertised
  name, repeaters and room servers included (marked as routers). Details shows the kind, the key,
  and how it is reached. **Clear path** in a contact's menu makes the next message find a new
  one. Up to 200 contacts are kept. When the list is full, your favorites and everyone you have a
  direct chat with stay; of the others, the one heard longest ago gives way. New contacts are taken
  in at a limited rate: 20 at once, then one every 10 seconds. One that is refused is taken from a
  later advert. **Remove** in a node's
  menu removes the contact for good, until its next advert is heard.
- **Direct messages** are tried up to three times, the last time flooded through the mesh. A
  message shows "sent" until the other side confirms it, then "received"; "not confirmed" when
  nobody answered. A direct message that arrives again (a retry) is shown once. A message that
  carries an old date is marked "[dated yyyy-mm-dd hh:mm UTC] " in front. A long message goes out in parts and is "received" when all parts are. A
  message to a repeater, a room server, or a sensor is not sent: it shows "failed: login required",
  and the node's details say "Cannot receive messages: login required". Logging in is not built.
- **Channels** are the eight channel slots, as MeshCore channels:

| The slot | Is |
|---|---|
| The first one, with no key of its own | MeshCore's public channel |
| Any other with no key of its own | The hashtag channel of its name (`#name`): anyone who knows the name has it |
| One with a key of its own | A private channel with that key |

  To join or make one: **Settings > Channels > Add a hashtag or private channel**, type the name (with
  or without the `#`), then choose **Hashtag: open by its name**, **Private: new random key** (16 bytes,
  as MeshCore's own apps use), or **Private: enter a key**. A typed key is 32 hex digits, as MeshCore's
  apps show it, or base64, and must be 16 bytes. The list shows each channel as Public, Hashtag, or
  Private. A channel message is not confirmed: it shows "sent", and whether anyone got it is not
  known. A received message shows how many hops it took beside its time.

  A hashtag name counts as typed, capitals included: "Vermont" is `#Vermont`, not `#vermont`. A
  channel typed with capitals on a build before 2026-12-04 was in lower case on the air and is not
  any more; type it as the others have it. A name can be up to 31 bytes when typed on the device.

  **Share by QR code** in a channel's menu shows the channel as a `meshcore://` link for a MeshCore
  app to scan. A private channel with a 32-byte key from an older build still works between JinxMesh
  devices but cannot be shared; give it a new key.

  A channel message says who wrote it by name only, because a channel proves no sender. It is shown
  under a node known by name alone, never under a contact, even when a contact has the same name; an
  advert does not turn that node into the contact. Such a node cannot be written to directly. 40 such names are remembered;
  when many new names come up at once, their messages are shown under one node, "Others on the
  channel", with the name in the text. A member of a private channel whose advert was not heard yet
  shows as "Member" and the start of its key, for example "Member aabbccdd", until its advert comes.

  A channel's menu has no "Position" row and no "Fetch missed messages" on this build. Waypoints and
  the team's channel can only be put on a private channel.
- **Settings > MeshCore:**

| Row | |
|---|---|
| My key | Your public key: who you are on the mesh. Also as a QR code with a `meshcore://` link that a MeshCore app adds you from |
| Display name | Sent with every advert. Empty: the device's name |
| Advert to the neighbors, Advert through the mesh | Tells others you are there. Through the mesh is repeated by every repeater: use it rarely |
| Automatic advert | How often an advert goes through the mesh by itself: On request only (the default), or every 12, 24, or 48 hours |
| My position in adverts | Off by default. On: everyone who hears your adverts sees where you are |
| Status | Radio, frames, messages, adverts, contacts, time on the air |
| Region scope | The name of your mesh's region, if its repeaters ask for one (the `#` is optional). What you send through the mesh is then marked for that region. Empty: none. Private regions with a key of their own are not supported |
| Radio settings by region, Frequency, Bandwidth, Spreading factor, Coding rate, Transmit power | The radio. Spreading factor 5 to 12 |
| Path hash size | 1 to 3 bytes per hop, as your mesh has agreed. It comes with the region's settings |

- **TAK mode, team invitations, sending a channel to a node, and waypoints** work between
  JinxMesh devices on MeshCore, on a channel with a key of its own. Other MeshCore programs
  receive them and make nothing of them. To a contact not known to run JinxMesh they are tried
  once. See [Team](#team-tak-mode).
- **Positions** of others come from their adverts. Yours goes out only in your adverts, when that
  is switched on, and in TAK mode to your team.
- **Not there:** logging in to room servers and repeaters, remote administration, trace route and
  ping, fetch missed messages, relaying for others, and a connection for the MeshCore phone app.
  Replies and reactions arrive as plain messages.
- **Known limits.** The packets JinxMesh devices use among themselves have no type number assigned
  by the MeshCore project and could clash with a future MeshCore type. The region scope was checked
  against MeshCore's own formula, not against a repeater that filters by region. The QR codes were
  checked against MeshCore's description of them, not scanned with a MeshCore app.

Maps, Navigate, the Town locator, Trip, the compass, plugins, the upload page, and the display and
sound settings work as described in the other sections.

## 17. What has and has not been tested on real hardware

JinxMesh is developed mostly in a simulator that runs the real firmware but has no radio, no
keyboard chip, no SD card and no Wi-Fi. Much of it has since been used on real M9s, but not all
of it, and you should know which is which.

**Used on real M9s**

- Flashing (update and full install), booting, the d-pad, the tabs, Home tiles, setting the
  region and names.
- The SD card with large files: uploads of tens of megabytes over the upload page and transfers
  over the USB cable, compared against the originals. Wi-Fi with a stored password.
- Bluetooth together with the screen, with messages and waypoints passing both ways.
- Vector maps drawn from the card, sleep behind a dark screen, a tune on the buzzer.
- JinxMesh for MeshCore: the region question at first start, and messages exchanged with other
  MeshCore clients on the public channel and on a hashtag channel.
- The three builds of 2026-12-04 were each run on an M9. That was not a check of every change in
  them: what the lists here name is what is known feature by feature.
- JinxMesh for Reticulum: the first network stamp was made on an M9, in 209 seconds.

**Only run in the simulator so far, or not confirmed on a device**

- The Bluetooth inbox for destinations and routes.
- Navigate on the device: reading the road file from the card, how long a search takes, and
  following a route with the GPS receiver.
- The compass: the sensors are found at start, but nobody has checked the heading, which way is
  forward, or whether the calibration fits.
- The keyboard light and the Flash alert.
- Trace route and ping answers from a real node. One trace route tried on a device did nothing,
  and the cause was not found.
- Wardrive writing to the real card, including the ping mode.
- The timer's sound, and the timer ringing on time out of sleep.
- Reading a large raster PMTiles archive on the device, and fetching tiles over Wi-Fi.
- Whether vector map pieces join cleanly at their seams.
- The Town locator reading its file from the real card.
- Memory with Wi-Fi and Bluetooth running together for hours, battery life, and the battery
  percentage over a full discharge.
- TAK mode beyond a position on the air and an invitation between two M9s: alarms and their sound
  limit, team chat, the card file, and everything against ATAK or a phone.
- A channel or a team invitation sent as a direct message with the channel link: the link was
  opened by the Meshtastic command line and by JinxMesh in the simulator; the encrypted message on
  the air and the Android and iOS apps were not tried.
- Fetch missed messages against a real store-and-forward server.
- The unnamed device taking its build's network name: this has not run on a device.
- JinxMesh for Reticulum: sending from the device's keyboard, the own position going out, and the
  Wi-Fi server link with its reconnect after a silent server, on the device. Receiving over LoRa was
  tried on an M9. The airtime limit, relaying with stamps, and the clock taken from announces ran
  nowhere: the simulator has no radio, one interface, and always a clock. The times given for
  message stamps are estimates.
- JinxMesh for MeshCore: direct messages with another MeshCore device or app, private channels, TAK mode on
  devices, the position in adverts, room servers and repeaters as contacts, the region scope and
  path hash size on a real mesh, the QR codes against a MeshCore app, and the reworked radio send,
  which was not checked on a device by itself.

If something in the second list works or fails for you, a report is welcome at
https://github.com/arugulax/jinxmesh. Keep a way to flash the stock firmware back.
