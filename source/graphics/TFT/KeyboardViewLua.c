/*
 * The Lua interpreter of the keyboard view's plugins, compiled as one unit so that it is only part of builds
 * that have the keyboard view. The sources are in lua/ (see lua/README.md); the libraries that reach files,
 * the system or other code are not among them.
 */
#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#define LUA_CORE
#define LUA_LIB
#define ltable_c
#define lvm_c
/* the C stack is the display task's: keep nested calls of Lua into C well below what it holds */
#define LUAI_MAXCCALLS 100

#include "../../../lua/lprefix.h"

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* every function that is not part of the API stays inside this file */
#undef LUAI_FUNC
#undef LUAI_DDEC
#undef LUAI_DDEF
#define LUAI_FUNC static
#define LUAI_DDEC(def) /* empty */
#define LUAI_DDEF static

/* core */
#include "../../../lua/lzio.c"
#include "../../../lua/lctype.c"
#include "../../../lua/lopcodes.c"
#include "../../../lua/lmem.c"
#include "../../../lua/lundump.c"
#include "../../../lua/ldump.c"
#include "../../../lua/lstate.c"
#include "../../../lua/lgc.c"
#include "../../../lua/llex.c"
#include "../../../lua/lcode.c"
#include "../../../lua/lparser.c"
#include "../../../lua/ldebug.c"
#include "../../../lua/lfunc.c"
#include "../../../lua/lobject.c"
#include "../../../lua/ltm.c"
#include "../../../lua/lstring.c"
#include "../../../lua/ltable.c"
#include "../../../lua/ldo.c"
#include "../../../lua/lvm.c"
#include "../../../lua/lapi.c"

/* auxiliary library */
#include "../../../lua/lauxlib.c"

/* the standard libraries a plugin may use */
#include "../../../lua/lbaselib.c"
#include "../../../lua/lcorolib.c"
#include "../../../lua/lmathlib.c"
#include "../../../lua/lstrlib.c"
#include "../../../lua/ltablib.c"
#include "../../../lua/lutf8lib.c"

/*
 * A hook that ends a call with an error leaves hooks off in the thread it was called in: for the message
 * function of an xpcall(), and, when the error ends a coroutine, for the __close functions that it still owes.
 * The hook that keeps the plugins' budget turns them on again before it fails, so that it sees those too.
 */
void jinx_lua_hooks_on(lua_State *L)
{
    L->allowhook = 1;
}

#endif
