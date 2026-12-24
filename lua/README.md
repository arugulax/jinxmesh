# Lua 5.4.8

The Lua interpreter that runs the keyboard view's plugins, from https://www.lua.org/ftp/lua-5.4.8.tar.gz
(SHA-256 `4f18ddae154e793e46eeab727c59ef1c0c0c2b744e7b94219710d76f530629ae`). Copyright (C) 1994-2025 Lua.org,
PUC-Rio; MIT license, the text of which is at the end of `lua.h`.

This folder is outside the library's source filter on purpose. `source/graphics/TFT/KeyboardViewLua.c`
includes the files it needs, so Lua is compiled once, and only into builds that have the keyboard view.

Left out: the interpreter and compiler programs (`lua.c`, `luac.c`) and the libraries a plugin must not
reach: `liolib.c`, `loslib.c`, `loadlib.c`, `ldblib.c`, and `linit.c`, which would open them.

Changed, marked `JinxMesh:` in the source:

- `luaconf.h`: `LUA_32BITS` is 1. At its end, the empty defaults of the `luai_jinx*` checks below;
  `source/graphics/TFT/KeyboardViewLua.c` defines them for the plugins.
- `ldo.c`: `ccall` (every call from C into Lua) and `lua_resume` measure the free C stack before the count
  of nested calls, with the error "nested too deep" when little is left.
- `lstate.c`: `luaE_incCstack` (each level of the parser) measures it too.
- `lstrlib.c`: `match` measures it and counts each of its steps against the plugin's budget, as do the
  loops of `max_expand` and `matchbalance`; `lmemfind` takes the state to count the tries of a plain
  search; `string.rep` refuses more than 65,536 copies and counts the rest.
- `ltablib.c`: `aux_getn` refuses a length below 0 or above 100,000, `__len` or not, and `table.move`,
  `table.concat` and `table.unpack` refuse a range of more than 100,000 elements and count the rest
  against the plugin's budget, as do the shifts of `table.insert` and `table.remove` and each pass of
  `table.sort` (its length).
- `lvm.c`: each step of the `__index` and `__newindex` chains in `luaV_finishget` and `luaV_finishset`
  counts against the budget.
