# JinxMesh for Reticulum: the Reticulum backend

This folder turns the firmware into **JinxMesh for Reticulum**: the same keyboard view, maps and apps as
JinxMesh for Meshtastic, on the [Reticulum](https://reticulum.network) network with LXMF messages instead of the
Meshtastic mesh. It is compiled only into the `thinknode_m9-tft-rns` and `native-tft-rns` (simulator)
environments; every other environment is untouched by it.

A device runs one or the other. The two cannot hear each other, and going from one to the other is a first
install.

## How it fits together

```
keyboard view (device-ui)          unchanged: it goes on speaking Meshtastic's messages to the firmware
        |
jinx/JinxRns.cpp                   the bridge: nodes, direct messages and delivery answers <-> LXMF
        |
jinx/RnsCore.cpp                   identity, announces, LXMF delivery, propagation node, fields, access codes
        |
vendor/microReticulum              Reticulum itself (identity, paths, links, resources, encryption)
        |
interfaces: LoRa (jinx/RnsRadio.cpp, RNode on-air format)  |  TCP client to a Reticulum server over Wi-Fi
```

- An LXMF address that announced itself is a **node**. Its number is four bytes of the address, its name the
  announced name. A favorite node is a **contact**: it is kept when the list of those heard is thinned out.
- An LXMF message is a **direct message** from that node; one sent to a node goes out as LXMF. "Sent",
  "delivered" and "failed" come back as the routing answers the view already shows.
- There are **no channels**: Reticulum has no key that everyone shares.
- Meshtastic's own radio code is not started. What it would have sent (positions, telemetry, node information)
  is dropped; direct text messages are taken over (`Router::sendLocal`).

`JinxRns.cpp` sees the firmware's headers and none of Reticulum's; `RnsCore.cpp` is the other way round. Both
define `LOG_ERROR` and friends, so the two never meet in one file. They talk through `RnsCore.h` (plain C++
types) and `RnsPort.h` (plain C: clock, random bytes, radio).

## What it does

| | |
|---|---|
| Messages | LXMF over a link, as single packets, and as resources for long ones; each taken once. A message carries the stamp its recipient asks for (or the recipient's ticket). One from a sender not heard yet is shown marked unverified and checked when the sender announces |
| Network stamps | what Reticulum 1.6.2 and later ask of every announce, path request and link request, made by a background worker (`jinx/RnsStamps.*`, `jinx/RnsStamper.*`). The announce stamp takes minutes on the device, once per identity; until it is found only older releases hear the device. Peers on older releases, which send no stamps, are served as before |
| Propagation node | leaves a message for whoever is away (with the stamp the node asks for) and collects what is held for this device. With no node set, the nearest one heard is used, and one that has worked before is kept |
| Positions | the sender's position from Sideband's telemetry goes on the map; the own one can go with every message |
| Attachments | files, pictures and voice recordings that come with a message are stored in `/attachments/<sender>/` on the card |
| Paper messages | a message as an `lxm://` address, shown as a QR code |
| Access codes | network name and passphrase per interface (Reticulum's IFAC) |
| Relaying | off by default (a leaf); can be switched on (a transport node). A relay passes stamps on and does not check them |
| Radio | LR1110, RNode on-air framing, so RNode devices are peers; default 125 kHz, SF8, 4/5, 14 dBm on 915.000 MHz, or on the middle of the band of the Meshtastic region the device is set to (869.525 MHz for EU_868). `airtime_percent` limits the share of an hour spent sending (default: the region's duty cycle) |

Not there: NomadNet pages, voice calls, group chats, acting as a propagation node, an RNode interface for a
phone.

## Settings and files

On the internal file system:

| File | |
|---|---|
| `/prefs/rns.cfg` | settings, lines of `key=value` (see `applySetting` in `jinx/JinxRns.cpp`) |
| `/prefs/rns-identity` | the device's private key, 64 bytes. It is the device's address; it never leaves the device |
| `/prefs/rns-peers` | which node number stands for which LXMF address |
| `/prefs/rns-clock` | the last time of day known, for starts without a clock |
| `/rns/` | Reticulum's own state: paths, known destinations, delivered message IDs; and `announce_stamp.bin` (the announce stamp), `peer_extras.bin` (peers' link costs and ratchet keys), `pnode_proven.bin` (the propagation node that last worked) |

The identity file and the passphrases in `rns.cfg` are stored as they are, not encrypted.

The view reads and changes all of this through the `jinxmesh_rns_*` functions declared in
`jinx/JinxRns.h`. They are weak symbols on the view's side: a firmware without them shows no Reticulum page.

## Building

```
pio run -e native-tft-rns          # simulator; reaches the network through a Reticulum TCP server
pio run -e thinknode_m9-tft-rns    # ThinkNode M9
```

The M9 environment switches C++ exceptions on (the Reticulum library throws), which rebuilds the framework's
libraries the first time.

## Where the code comes from

| Part | From | License |
|---|---|---|
| `vendor/microReticulum`, `vendor/microStore` | [microReticulum](https://github.com/attermann/microReticulum) and microStore by Chad Attermann, at the revisions [SolarOS](https://github.com/zerokelvin-dev/solar_os) vendors (its forks, which carry fixes not yet upstream) | Apache-2.0 |
| `vendor/MsgPack`, `ArxContainer`, `ArxTypeTraits`, `DebugLog`, `ArduinoJson.h` | their authors, see `vendor/LICENSE.*.txt` | MIT |
| `jinx/RnsFrame.*`, `RnsHdlc.*`, `LxmfFormat.*` | SolarOS, renamed | Apache-2.0, `LICENSE.solaros.txt` |
| `jinx/LxmfStamp.*`, the delivery, propagation and interface logic in `jinx/RnsCore.cpp` | written for JinxMesh after SolarOS's Reticulum and LXMF services | GPL-3.0, with SolarOS's notice |
| everything else in `jinx/` | JinxMesh | GPL-3.0 |

Changes to the vendored library, each marked `JinxMesh:` in the source:

- `Cryptography/*`: SHA-256, SHA-512, HMAC, AES-CBC, Ed25519 and X25519 on the Crypto library the firmware
  already carries; random bytes from the firmware's hardware generator.
- `Utilities/OS.h`: one clock for both platforms, kept by the firmware (`jinx_rns_time_ms`).
- `Identity.*`, `Destination.*`, `Transport.*`, `Link.*`: network stamps of RNS 1.6 (announce extension, path
  request stamps and their relaying, preset link request keys, the link cost and ratchet a peer announced,
  encryption to that ratchet), stored app data that follows a peer's announces, and an allowance on answered
  link requests.
- `microStore/Utility.h`, `FileStore.h`: record times from the firmware's clock, and records "from the
  future" kept: time since start made every stored record look so after a restart.
- `Utilities/Memory.cpp`: heap figures from the firmware, no pool allocators.
- `Reticulum.cpp`: no software random generator to seed, no time-offset file.
- `microStore/Adapters/PosixFileSystem.h`: the file system is the firmware's; it is neither mounted nor
  formatted from here.

JinxMesh is not affiliated with the Reticulum project, with SolarOS or with Meshtastic.
