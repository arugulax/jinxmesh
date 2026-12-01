# Lua 5.4.8

The Lua interpreter that runs the keyboard view's plugins, from https://www.lua.org/ftp/lua-5.4.8.tar.gz
(SHA-256 `4f18ddae154e793e46eeab727c59ef1c0c0c2b744e7b94219710d76f530629ae`). Copyright (C) 1994-2025 Lua.org,
PUC-Rio; MIT license, the text of which is at the end of `lua.h`.

This folder is outside the library's source filter on purpose. `source/graphics/TFT/KeyboardViewLua.c`
includes the files it needs, so Lua is compiled once, and only into builds that have the keyboard view.

Left out: the interpreter and compiler programs (`lua.c`, `luac.c`) and the libraries a plugin must not
reach: `liolib.c`, `loslib.c`, `loadlib.c`, `ldblib.c`, and `linit.c`, which would open them.

Changed, marked `JinxMesh:` in the source:

- `luaconf.h`: `LUA_32BITS` is 1.
