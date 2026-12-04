# JinxMesh for MeshCore: the MeshCore backend

This folder turns the firmware into **JinxMesh for MeshCore**: the same keyboard view, maps and apps as
JinxMesh for Meshtastic, on a [MeshCore](https://github.com/meshcore-dev/MeshCore) mesh instead of the Meshtastic
mesh. It is compiled only into the `thinknode_m9-tft-mc` and `native-tft-mc` (simulator) environments; every
other environment is untouched by it.

A device runs one of the three (Meshtastic, Reticulum, MeshCore). They cannot hear each other, and going from
one to another is a first install.

## How it fits together

```
keyboard view (device-ui)          unchanged: it goes on speaking Meshtastic's messages to the firmware
        |
jinx/JinxMc.cpp                    the bridge: nodes, channels, messages and delivery answers <-> MeshCore
        |
jinx/McCore.cpp                    identity, contacts, channels, sending with retries, adverts
        |
vendor/                            MeshCore's mesh core and chat helpers, as they are
        |
jinx/McRadio.cpp                   the LR1110 with MeshCore's settings; in the simulator a UDP group as the air
```

- A **contact** (someone whose advert was heard) is a **node**: its number is four bytes of its public key,
  its name the advertised name. Repeaters, room servers and sensors are nodes too (the first two marked as
  routers), but they cannot be written to: they read only what comes after a login, which is not built.
- The contact list holds 200. When it is full, a new contact takes the place of the one heard longest ago,
  but never of a favorite of the view or of someone there is a conversation with (they carry MeshCore's
  "favourite" mark). "Remove" in the view removes the contact.
- A message to this device is a **direct message** from that node. One sent is tried up to three times, the
  last time flooded; the answer to any of the tries confirms it. "sent", "delivered" and "failed" come back
  as the routing answers the view shows. The same message sent again by its sender (same time, same text) is
  shown once.
- The firmware's eight **channels** are MeshCore channels. A channel with a key of its own is a private
  MeshCore channel with that key: 16 bytes, as MeshCore's apps share them (a key of 32 bytes still works
  between JinxMesh devices, but no MeshCore app takes it). The first channel, while it has no key of its own,
  is MeshCore's public channel. Any other channel without a key of its own is the "hashtag" channel of its
  name: the key is made from "#" and the name exactly as typed, upper and lower case included. Names run to
  31 bytes; the firmware's channel record holds the first 11 and `mc.cfg` the whole name.
- A **channel message** is a text message on that channel. MeshCore says who wrote it by name only: the name
  is matched to the contact of that name heard last, and failing that the writer becomes a node known by name
  alone, which cannot be written to directly. 40 such names are remembered; when many new ones come up at
  once, their messages are shown under one node, "Others on the channel", with the name in the text.
- What the view sends besides text (TAK packets, waypoints, team invitations) travels as **datagrams of this
  firmware's own kind**: on channels with a key of their own, and to single contacts. Only JinxMesh devices
  on MeshCore make sense of them. On a private channel they are MeshCore channel data of type 0xFFFF, the
  range MeshCore keeps for experiments: a stock companion passes them to its app, which has no use for them.
  To a single contact they are a message of a type no stock program knows: it decrypts it and does not
  answer. So a datagram goes three times only to a contact known to run JinxMesh (it sent a datagram or
  answered one); anyone else gets one try. Nothing of the kind goes out on the public channel or on a
  hashtag channel.
- What is flooded carries the mesh's **path hash size** (1 to 3 bytes per hop) and, when a **region scope** is
  set, the region's transport code, as MeshCore's companion firmware does with its default scope.
- Positions, telemetry and node information of Meshtastic's kind are not sent. Who and where is what
  MeshCore's adverts say; the own position goes into them only when that is switched on.
- Meshtastic's own radio code is not started (`Router::sendLocal` hands everything to the bridge).

`JinxMc.cpp` sees the firmware's headers and none of MeshCore's; `McCore.cpp` is the other way round. They
talk through `McCore.h` (plain C++ types) and `McPort.h` (plain C: clock, random bytes, position, radio).

## What works with whom

| | Other JinxMesh devices on MeshCore | Other MeshCore devices and apps |
|---|---|---|
| Direct messages, with delivery | yes | yes |
| Channel messages (public, hashtag, private) | yes | yes |
| Adverts, with position | yes | yes |
| TAK mode: team positions, alarms, team chat | yes, on a private channel | no |
| Team invitation, a channel sent to a node | yes | no |
| Waypoints | yes, on a private channel | no |
| Replies and reactions | arrive as plain messages | arrive as plain messages |

Not there: logging in to room servers and repeaters, remote administration, telemetry requests, path
tracing, relaying for others (the device is a client, as MeshCore's companion radios are), the companion
protocol for a phone app.

## Settings and files

On the internal file system:

| File | |
|---|---|
| `/prefs/mc.cfg` | settings, lines of `key=value` (see `applySetting` in `jinx/JinxMc.cpp`) |
| `/prefs/mc-identity` | the device's key pair, 96 bytes. It is who the device is; it never leaves the device |
| `/prefs/mc-contacts` | the contacts, each with its node number, its path, when it was heard, and whether it runs JinxMesh or was talked to |
| `/prefs/mc-clock` | the latest time MeshCore went by: the clock never starts before it, so no advert is older than the last |

The identity file is stored as it is, not encrypted. Channel keys are the firmware's own channel settings.

The radio stays off until a region is chosen. Settings, MeshCore has the list of regions MeshCore's own apps
offer (the published presets, with their path hash sizes; `KeyboardViewMeshCore.cpp` in device-ui, to be
taken anew with a release) and every value by itself. An advert goes through the mesh only when asked for,
as with MeshCore's companions, unless an interval is set.

The view reads and changes all of this through the `jinxmesh_mc_*` functions declared in `jinx/JinxMc.h`.
They are weak symbols on the view's side: a firmware without them shows no MeshCore page.

## Building

```
pio run -e native-tft-mc           # simulator
pio run -e thinknode_m9-tft-mc     # ThinkNode M9
```

Several simulators on one machine hear each other: their air is the UDP multicast group 239.77.67.1:47671 on
the loopback interface (`JINX_MC_AIR=group:port` for another, `JINX_MC_AIR=off` for none). Give each its own
file system (`-d`), hardware id (`-h`) and API port (`-p`).

## Where the code comes from

`vendor/` is MeshCore's own code (MIT); see `vendor/README.md` for the commit and the one addition. Everything
in `jinx/` was written for JinxMesh. JinxMesh is not affiliated with the MeshCore project.
