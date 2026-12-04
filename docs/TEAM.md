# Team: TAK mode

TAK mode makes the M9 a team radio. It reports its position as a TAK team member, so that
[ATAK](https://tak.gov) with the Meshtastic plugin and the Meshtastic apps show it with a callsign, a team
color and a role, and it shows the team members it hears. It is part of JinxMesh for Meshtastic. It is new: it
runs between M9s, and it has not been tried against ATAK yet.

## TAK mode on the three builds

This document describes JinxMesh for Meshtastic. On **JinxMesh for MeshCore** the screens and keys are the same and a
team is still one private channel, but the packets are JinxMesh's own on a MeshCore channel with a key of its
own: only other JinxMesh devices on MeshCore are team members, and neither ATAK nor a phone app sees them.
**JinxMesh for Reticulum** has no TAK mode, because Reticulum has no channels.

## What a team is

A team is whoever shares one private channel and has TAK mode on. There is no list to be entered in and no
device in charge. Three things make a device a member:

1. the team's channel, with its key;
2. position sharing switched on for that channel;
3. TAK mode on.

While TAK mode is on, the position goes out as a TAK packet **in place of** the ordinary position report.
Meshtastic devices that are not in a TAK application do not see the device on their maps until the mode is
switched off again. Nothing about the radio changes: the modem preset, the frequency slot and the region stay
as they are, and every member needs the same ones, as for any channel.

## Switching it on

**Apps, Team** (or the Team tile):

| Row | |
|---|---|
| TAK mode | On or off |
| My team color | One of the fourteen colors of TAK |
| My role | Team member, team lead, HQ, sniper, medic, forward observer, RTO, K9 |
| Team channel | The channel alarms and chat go out on. Without a choice it is the first channel that shares the position. The row turns orange when no channel shares the position: then no one sees the device |
| Invite a node | Sends the team to one other device (below) |
| QR code for phones | The team's channel as a QR code for the Meshtastic app |
| Save the team to the card, Load a team from the card | The team as a file (below) |

The callsign is the device's long name (Settings, Device).

## The team screen

While TAK mode is on, Home is the team's screen instead of the tiles:

- **On top:** the own callsign with the team color, the role, and whether the own position is known. The band
  turns red while an alarm is up, the own or a member's.
- **Left:** a plot with the device in the middle and north at the top. Members are dots in their team's
  color; one that is farther than the plot reaches stands at its rim as a square.
- **Right:** the members by distance, with the direction. One not heard for 15 minutes is marked stale.

| Key | |
|---|---|
| Up, Down | Pick a member (it is marked on the plot too) |
| OK | The member's menu: message, show on the map, arrow, navigate |
| Left, Right | The range of the plot |
| C | A message to the whole team |
| S | Raise the alarm, or cancel the own one. It asks first |
| M | The map, showing the team (the map's views, key V, include "Team") |
| E | The Team settings |
| T | The ordinary tiles, and back |

An alarm of a member sounds the emergency tone, wakes the screen and names the member. A chat message of TAK
is a message of the channel it came on, or a direct message when it was written to this device alone; it is
kept like any other message.

## Bringing a device into the team

- **Another M9: Invite a node.** Pick the device from the list. The team's channel travels to that one device
  encrypted to its own key; the radio does not send it any other way. The device sounds, asks "Join the
  team?", and on yes adds the channel, shares its position on it and switches TAK mode on. The inviting
  device then says whether the invitation arrived. The two devices must have heard each other before, so that
  each knows the other's key; only such nodes are in the list. A channel with the default key cannot be a
  team's channel.
- **A phone: QR code for phones.** Scan it with the Meshtastic app, then use ATAK with the Meshtastic plugin
  or the app's own TAK support.
- **Several devices at a desk: the card.** "Save the team to the card" writes `/apps/team/team.cfg`; copy the
  file to the other device's card and choose "Load a team from the card" there. The file holds the key of the
  channel: whoever has it has the team.

Leaving a team is switching TAK mode off, and removing the channel when the device is to forget it. Someone
else cannot be removed: the others move to a new channel.

## What it reads and what it does not

Read: position reports, alarms and their cancellation, chat messages. Packets from phones are compressed with
a dictionary that the Meshtastic apps carry (the one of TAKPacket-SDK 0.11.0 is built in); when the apps move
to a newer dictionary, phone members stop appearing until the firmware is updated.

Not read: markers, drawings, routes, aircraft tracks, and messages that were sent in fragments. Sent by the
M9: its position, the 911 alert and its cancellation, chat to the whole team.

A TAK position is two to three times the size of an ordinary one. A few devices reporting once a minute are
no burden on the long-range presets; a large team with frequent reports is, and such teams usually agree on a
faster preset.
