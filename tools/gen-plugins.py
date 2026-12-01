#!/usr/bin/env python3
"""Puts the plugins that come with the firmware into it.

  gen-plugins.py <device-ui folder>

Reads plugins/*.lua of the device-ui folder and writes source/graphics/TFT/KeyboardViewPluginsBuiltin.cpp,
which holds their text. Run it after changing one of the files.
"""
import pathlib
import sys

ui = pathlib.Path(sys.argv[1])
files = sorted((ui / "plugins").glob("*.lua"))
out = ["// The plugins that come with the firmware: the text of plugins/*.lua. Made by tools/gen-plugins.py; do not edit.",
       "#if HAS_TFT && defined(USE_KEYBOARD_VIEW)", "",
       '#include "graphics/view/TFT/KeyboardView_320x240.h"', "", "namespace", "{", ""]
for file in files:
    text = file.read_text()
    assert ')LUA"' not in text, f"{file.name} holds the mark that ends its text"
    out += [f"const char c_{file.stem}[] = R\"LUA({text})LUA\";", ""]
out += ["const BuiltinPlugin c_builtin[] = {"]
out += [f'    {{"{file.stem}", c_{file.stem}}},' for file in files]
out += ["};", "", "} // namespace", "",
        "size_t builtinPluginCount(void)", "{", "    return sizeof(c_builtin) / sizeof(c_builtin[0]);", "}", "",
        "const BuiltinPlugin &builtinPlugin(size_t index)", "{", "    return c_builtin[index];", "}", "", "#endif", ""]
(ui / "source/graphics/TFT/KeyboardViewPluginsBuiltin.cpp").write_text("\n".join(out))
print(len(files), "plugins:", ", ".join(file.stem for file in files))
