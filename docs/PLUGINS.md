# Plugins

A plugin is an app for JinxMesh written in [Lua](https://www.lua.org) 5.4: one text file that the device
runs. Plugins are listed on the Apps tab, below the apps of the firmware. This is interface version 1
(`jinx.api`); it is new and may still change.

## Where plugins come from

- **The card:** every file `/plugins/<id>.lua` on the SD card is a plugin. `<id>` is up to 24 letters, digits,
  `-` or `_`. Copy files there with the upload page (Settings, Wi-Fi and files) or over the USB cable. The list is read again each time the Apps tab is opened.
- **The firmware:** some plugins come with it (the folder `plugins/` of the interface's source), so they are
  there without a card. A file of the same name on the card stands in for the built-in one.

A file is at most 64 KB of Lua text. Compiled Lua is refused.

## What a plugin looks like

```lua
-- name: Hello
-- about: Counts how often OK was pressed

local count = jinx.store.get("count", 0)

function on_key(key)
  if key == "ok" then
    count = count + 1
    jinx.store.set("count", count)
  end
end

function on_draw()
  local width, height = jinx.ui.size()
  jinx.ui.text(0, 40, "OK pressed " .. count .. " times", { size = 16, width = width, align = "center" })
  jinx.ui.hint("OK: count   Back: close")
end
```

The first lines name it: `-- name:` is what the Apps list and the top of the screen show, `-- about:` the
line next to it. Both are optional.

## How it runs

One plugin runs at a time, and only when the device calls one of these functions. Define the ones you need:

| Function | Called |
|---|---|
| `on_open()` | once, after the file itself has run |
| `on_draw()` | whenever the screen is drawn. Draw everything; nothing stays from the last time |
| `on_key(key)` | for a key: `"up"`, `"down"`, `"left"`, `"right"`, `"ok"`, `"hold"` (OK held), `"backspace"`, or the character typed. The screen is drawn again afterwards |
| `on_tick()` | every so often, once `jinx.sys.tick(ms)` was called. Not while the screen is off |
| `on_back()` | for Back. Return `true` to stay open; otherwise the plugin closes |
| `on_close()` | before the plugin is closed |

Between calls the plugin's variables stay; when it is closed they are gone. Keep what must last with
`jinx.store`.

The screen is 320 by 218 pixels below the status bar (`jinx.ui.size()`); x runs right and y down from the
top left corner.

## Limits

They are what keeps a plugin from harming the device, so they are not adjustable.

- **Time:** a call may run 400,000 Lua instructions and 1.5 seconds, whichever comes first. Beyond that it
  is stopped with "took too long", and `pcall` cannot catch that: the call ends. What runs inside the
  libraries counts too: a step of a pattern (`find`, `match`, `gmatch`, `gsub`) or of a plain search counts
  as an instruction, and so does each element that `string.rep`, `table.move`, `table.concat`,
  `table.unpack`, `table.insert` or `table.remove` copies, each element of each pass of `table.sort`, and
  each table of an `__index` or `__newindex` chain that is walked; making a coroutine (`coroutine.create`,
  `coroutine.wrap`) counts as a thousand, and so does `collectgarbage()` (but not
  `collectgarbage("count")`).
- **Memory:** 256 KB.
- **Drawing:** 500 items in one `on_draw()`.
- **Lengths:** `string.rep` makes at most 65,536 copies. `table.insert`, `table.remove`, `table.sort` and
  `table.concat` refuse a table whose length (`#t`, or what its `__len` says) is below 0 or above 100,000,
  and `table.move`, `table.concat` and `table.unpack` refuse a range of more than 100,000 elements.
- **Nesting:** calls that go through C (`pcall`, metamethods such as `__index`, a `gsub` callback, a
  coroutine resumed from another, a deep pattern) and nested code in the file itself (parentheses, tables,
  blocks, functions inside functions) are limited by the device's stack. Too deep is the error "nested too
  deep". Ten levels of functions inside functions, or two dozen of the rest, are fine; recursion that goes
  through `pcall` or a metamethod ends after some ten to twenty levels.
- **Errors:** an error closes the plugin and shows its message; the device carries on.
- **Not for plugins:** `setmetatable` refuses a metatable with `__gc` ("`__gc` is not for plugins"). The
  message function of an `xpcall` runs at most once per call: an error inside it is passed on as it is, and
  once the call has run out of time it is not run at all.
- **Reach:** no files, no system, no other code: `io`, `os`, `debug`, `require`, `load`, `dofile`,
  `loadfile` and `string.dump` do not exist, and only Lua text is run, never compiled code. A plugin can read
  the mesh but cannot send, and it cannot see keys or settings.
- **Numbers:** integers have 32 bits and other numbers are single precision (about seven digits). A position
  in degrees is good to about a meter.

Available from Lua itself: the basic functions, `string`, `table`, `math`, `utf8` and `coroutine`.
`print(...)` writes to the device's log on the serial console.

## `jinx.ui`: drawing

Only inside `on_draw()`, except `size` and `redraw`.

A **color** is a number `0xRRGGBB` or a name. The names `"text"`, `"muted"`, `"focus"`, `"blue"`,
`"ground"`, `"surface"`, `"raised"` and `"border"` follow the look (dark or light); `"red"`, `"orange"`,
`"yellow"`, `"green"`, `"teal"`, `"sky"`, `"purple"` and `"pink"` are the colors of tiles and nodes.

| Function | |
|---|---|
| `jinx.ui.size()` | width and height of the plugin's area |
| `jinx.ui.text(x, y, text [, options])` | one line of text. Options: `size` (12, 14, 16 or 20; default 14), `color`, `width` (longer text ends in dots), `align` (`"left"`, `"center"`, `"right"`, within `width`) |
| `jinx.ui.rect(x, y, w, h, color [, radius])` | a filled box |
| `jinx.ui.frame(x, y, w, h, color [, radius])` | the outline of a box |
| `jinx.ui.circle(x, y, radius, color [, filled])` | a circle around x, y |
| `jinx.ui.line(x1, y1, x2, y2, color [, width])` | a line |
| `jinx.ui.row(y, title [, value [, focused]])` | a row like those of the settings; returns its height |
| `jinx.ui.hint(text)` | the line at the bottom that says what the keys do |
| `jinx.ui.redraw()` | asks for the screen to be drawn again, from `on_tick()` for example |

## `jinx.sys`: the device

| Function | |
|---|---|
| `jinx.sys.tick(ms)` | call `on_tick()` every `ms` milliseconds (50 at least); 0 stops it |
| `jinx.sys.millis()` | milliseconds since the device started |
| `jinx.sys.time()` | seconds since 1970, or `nil` while the device does not know the time |
| `jinx.sys.clock()` | the time of day as the device shows it, `""` while it is not known |
| `jinx.sys.battery()` | the charge in percent and whether it charges; nothing when not known |
| `jinx.sys.units()` | `"metric"` or `"imperial"`, as the device is set |
| `jinx.sys.toast(text)` | a short notice over the screen |
| `jinx.sys.title(text)` | changes what the top of the screen says |
| `jinx.sys.close()` | closes the plugin |

## `jinx.mesh`: what the device knows of the mesh

Reading only.

| Function | |
|---|---|
| `jinx.mesh.nodes()` | a list of all nodes but the own one, the last heard first |
| `jinx.mesh.me()` | the own node, or `nil` before it is known |
| `jinx.mesh.unread()` | how many messages wait to be read |

A node is a table. Fields that are not known are missing (`nil`).

| Field | |
|---|---|
| `id` | `"!4b7fd1ae"` |
| `short`, `name` | its short and its long name |
| `heard` | when it was last heard, seconds since 1970; `age`: how many seconds ago |
| `hops` | hops away; 0 is direct |
| `snr`, `rssi` | of the last packet heard directly |
| `battery` | percent |
| `favorite`, `mqtt` | `true` or `false` |
| `color` | the color the device shows it in, a number |
| `lat`, `lon`, `alt` | degrees and meters |
| `distance`, `bearing` | meters from the own position, and degrees clockwise from true north; only when both positions are known |

## `jinx.format`

| Function | |
|---|---|
| `jinx.format.distance(meters)` | a distance as the device writes it, in its units: `"364 m"`, `"2.4 km"` |

## `jinx.store`: what a plugin keeps

Up to 2 KB per plugin, kept in `/plugins/<id>.sav` on the card and written when the plugin closes. Without a
card nothing is kept.

| Function | |
|---|---|
| `jinx.store.get(key [, default])` | the value, or the default |
| `jinx.store.set(key, value)` | a string, a number, `true` or `false`; `nil` forgets the key |

## An example

`plugins/radar.lua` in the interface's source is the Radar that comes with the firmware: a dial with the
nodes around the own position, a list beside it, the range kept between uses.
