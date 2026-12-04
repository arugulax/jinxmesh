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
  its name the advertised name. Repeaters and room servers are nodes too, marked as routers.
- A message to this device is a **direct message** from that node. One sent is tried up to three times, the
  last time flooded; "sent", "delivered" and "failed" come back as the routing answers the view shows.
- The firmware's eight **channels** are MeshCore channels. A channel with a key of its own (16 or 32 bytes)
  is a private MeshCore channel with that key. The first channel, while it has no key of its own, is
  MeshCore's public channel. Any other channel without a key of its own is the "hashtag" channel of its name.
- A **channel message** is a text message on that channel. MeshCore says who wrote it by name only: the name
  is matched to a contact, and failing that the writer becomes a node known by name alone, which cannot be
  written to directly.
- What the view sends besides text (TAK packets, waypoints, team invitations) travels as **datagrams of this
  firmware's own kind**: on channels with a key of their own, and to single contacts. Only JinxMesh
  devices on MeshCore read them; other MeshCore programs drop them. Nothing of the kind goes out on the public channel
  or on a hashtag channel.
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
| `/prefs/mc-contacts` | the contacts, each with its node number, its path and when it was heard |
| `/prefs/mc-clock` | the last time of day known, for starts without a clock |

The identity file is stored as it is, not encrypted. Channel keys are the firmware's own channel settings.

The radio defaults to MeshCore's setting for the USA and Canada: 910.525 MHz, 62.5 kHz, SF7, 4/5. Settings,
MeshCore has the settings of other regions and every value by itself.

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
