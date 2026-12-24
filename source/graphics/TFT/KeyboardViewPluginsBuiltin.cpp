// The plugins that come with the firmware: the text of plugins/*.lua. Made by tools/gen-plugins.py; do not edit.
#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#include "graphics/view/TFT/KeyboardView_320x240.h"

namespace
{

const char c_radar[] = R"LUA(-- name: Radar
-- about: Nodes around you by direction and distance
--
-- A plugin for JinxMesh. Left and Right change the range, Up and Down pick a node, OK says more about it.

local ranges = { 250, 500, 1000, 2000, 5000, 10000, 25000, 50000, 100000, 250000 }
-- a whole number, whatever the saved file says
local step = math.floor(tonumber(jinx.store.get("step", 5)) or 5)
local picked = 1
local shown = {} -- the nodes inside the range, the nearest first

function on_open()
  if step < 1 or step > #ranges then step = 5 end
  jinx.sys.tick(2000)
end

function on_tick()
  jinx.ui.redraw()
end

function on_close()
  jinx.store.set("step", step)
end

function on_key(key)
  if key == "left" and step > 1 then
    step = step - 1
  elseif key == "right" and step < #ranges then
    step = step + 1
  elseif key == "up" and picked > 1 then
    picked = picked - 1
  elseif key == "down" and picked < #shown then
    picked = picked + 1
  elseif key == "ok" and shown[picked] then
    local node = shown[picked]
    jinx.sys.toast(node.name .. ", " .. jinx.format.distance(node.distance))
  end
end

local function age_text(seconds)
  if not seconds then return "" end
  if seconds < 90 then return "now" end
  if seconds < 5400 then return math.floor(seconds / 60 + 0.5) .. " min" end
  if seconds < 129600 then return math.floor(seconds / 3600 + 0.5) .. " h" end
  return math.floor(seconds / 86400 + 0.5) .. " d"
end

function on_draw()
  local width, height = jinx.ui.size()
  local range = ranges[step]
  local radius = math.min(math.floor(height / 2) - 14, 84)
  local cx, cy = radius + 10, math.floor(height / 2) - 2

  -- the dial: three rings, a cross, north at the top
  for ring = 1, 3 do
    jinx.ui.circle(cx, cy, math.floor(radius * ring / 3), "border")
  end
  jinx.ui.line(cx - radius, cy, cx + radius, cy, "border")
  jinx.ui.line(cx, cy - radius, cx, cy + radius, "border")
  jinx.ui.text(cx - 5, cy - radius - 14, "N", { size = 12, color = "muted" })
  jinx.ui.circle(cx, cy, 3, "focus", true)

  local me = jinx.mesh.me()
  local left = 2 * radius + 24
  if not (me and me.lat) then
    jinx.ui.text(left, 30, "No position yet", { color = "focus" })
    jinx.ui.text(left, 50, "The radar needs to", { size = 12, color = "muted" })
    jinx.ui.text(left, 66, "know where you are.", { size = 12, color = "muted" })
    jinx.ui.hint("Back: close")
    return
  end

  shown = {}
  local beyond = 0
  for _, node in ipairs(jinx.mesh.nodes()) do
    if node.distance then
      if node.distance <= range then
        shown[#shown + 1] = node
      else
        beyond = beyond + 1
      end
    end
  end
  table.sort(shown, function(a, b) return a.distance < b.distance end)
  if picked > #shown then picked = math.max(#shown, 1) end

  -- the nodes on the dial, the picked one last so that it is on top
  for index = #shown, 1, -1 do
    local node = shown[index]
    local angle = math.rad(node.bearing)
    local reach = node.distance / range * radius
    local x = math.floor(cx + math.sin(angle) * reach + 0.5)
    local y = math.floor(cy - math.cos(angle) * reach + 0.5)
    node.x, node.y = x, y
    if index ~= picked then
      jinx.ui.circle(x, y, 4, node.color, true)
    end
  end
  local focus = shown[picked]
  if focus then
    jinx.ui.circle(focus.x, focus.y, 7, "focus")
    jinx.ui.circle(focus.x, focus.y, 4, focus.color, true)
    jinx.ui.text(focus.x + 9, focus.y - 8, focus.short, { size = 12 })
  end

  -- beside the dial: the range, and the nodes by distance
  jinx.ui.text(left, 2, jinx.format.distance(range), { size = 16 })
  jinx.ui.text(left, 22, #shown .. " here, " .. beyond .. " beyond", { size = 12, color = "muted", width = width - left - 4 })
  local rows = math.floor((height - 60) / 18)
  local first = math.max(1, math.min(picked - math.floor(rows / 2), #shown - rows + 1))
  for row = 0, rows - 1 do
    local node = shown[first + row]
    if not node then break end
    local y = 42 + row * 18
    local color = (first + row == picked) and "focus" or "text"
    jinx.ui.text(left, y, node.short, { size = 12, color = color, width = 38 })
    jinx.ui.text(left + 40, y, jinx.format.distance(node.distance), { size = 12, color = color, width = 48 })
    jinx.ui.text(left + 88, y, age_text(node.age), { size = 12, color = "muted", width = width - left - 92, align = "right" })
  end
  jinx.ui.hint("Left/Right: range   Up/Down: node   OK: more")
end
)LUA";

const BuiltinPlugin c_builtin[] = {
    {"radar", c_radar},
};

} // namespace

size_t builtinPluginCount(void)
{
    return sizeof(c_builtin) / sizeof(c_builtin[0]);
}

const BuiltinPlugin &builtinPlugin(size_t index)
{
    return c_builtin[index];
}

#endif
