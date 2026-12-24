/*
 * The Lua interpreter of the keyboard view's plugins, compiled as one unit so that it is only part of builds
 * that have the keyboard view. The sources are in lua/ (see lua/README.md); the libraries that reach files,
 * the system or other code are not among them.
 */
#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* pthread_getattr_np */
#endif

#define LUA_CORE
#define LUA_LIB
#define ltable_c
#define lvm_c
/* the C stack is the display task's: keep nested calls of Lua into C well below what it holds */
#define LUAI_MAXCCALLS 100

#include "../../../lua/lprefix.h"

#include <stddef.h>
#include <stdint.h>
/* ARCH_ESP32 comes from a firmware header this file does not include: the framework's own macro is the one
 * that is always set, and without either the stack check would quietly do nothing on the device */
#if defined(ESP_PLATFORM) && !defined(ARDUINO_ARCH_ESP32) && !defined(ARCH_ESP32)
#error "an ESP32 build without ARDUINO_ARCH_ESP32: the C stack check needs it"
#endif
#if defined(ARCH_ESP32) || defined(ARDUINO_ARCH_ESP32)
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#elif defined(__linux__)
#include <pthread.h>
#endif

/*
 * The count of nested calls does not say how much of the C stack they take: a level of pcall() takes about
 * 500 bytes, one of a gsub() callback about 900, one of the parser up to 250. So the free stack is measured
 * wherever C can go deeper (a call from C into Lua, a coroutine resumed, a level of the parser, a step of a
 * pattern), and below JINX_CSTACK_MARGIN that is an error. The margin is for the deepest thing that runs
 * without a check of its own: a jinx.ui function that builds LVGL objects (an object, its styles and the
 * text of a label measured with its font, about 2 KB), the Lua and C++ frames above it, an allocation, and
 * an interrupt that lands on the task's stack. A number turned into text, which printf() does, takes about
 * 1.5 KB of it. The error says where it happened while there is room to write that with printf(); below
 * that it is the bare message. Below JINX_CSTACK_FLOOR, which only the calls of a message function for the
 * error itself reach, the error goes up without calling the message function again.
 */
#define JINX_CSTACK_MARGIN 4096
#define JINX_CSTACK_PLAIN 3584
#define JINX_CSTACK_FLOOR 2048

/* bytes of the C stack left below the caller */
static size_t jinx_cstack_free(void)
{
    const char *here = (const char *)__builtin_frame_address(0);
#if defined(ARCH_ESP32) || defined(ARDUINO_ARCH_ESP32)
    const char *low = (const char *)pxTaskGetStackStart(NULL);
#elif defined(__linux__)
    /* the thread's own stack, as the simulator and the test harness have it */
    static __thread const char *low;
    if (!low) {
        pthread_attr_t attr;
        void *start = NULL;
        size_t size = 0;
        if (pthread_getattr_np(pthread_self(), &attr) != 0)
            return SIZE_MAX;
        pthread_attr_getstack(&attr, &start, &size);
        pthread_attr_destroy(&attr);
        low = (const char *)start;
    }
#else
    const char *low = NULL;
#endif
    if (!low)
        return SIZE_MAX; /* not known: the count alone holds */
    return here > low ? (size_t)(here - low) : 0;
}

/* for the log: what a plugin has to run in, from where the view calls it */
size_t jinx_lua_cstack_free(void)
{
    return jinx_cstack_free();
}

struct lua_State;
static void jinx_cstack(struct lua_State *L);
#define luai_jinxcstack(L) jinx_cstack(L)
#define luai_jinxcstackok(L) (jinx_cstack_free() >= JINX_CSTACK_MARGIN)

/*
 * Loops in C that the hook does not see (a pattern, a search) charge their steps to the plugin's budget, a
 * thousand of them as one look, as many instructions do. jinx_lua_spend() is in KeyboardViewPlugins.cpp.
 */
void jinx_lua_spend(struct lua_State *L, int looks);
#define JINX_STEPS_PER_LOOK 1000
static size_t jinx_stepcount;
static inline void jinx_steps(struct lua_State *L, size_t steps)
{
    jinx_stepcount += steps;
    if (jinx_stepcount >= JINX_STEPS_PER_LOOK) {
        const size_t looks = jinx_stepcount / JINX_STEPS_PER_LOOK;
        jinx_stepcount %= JINX_STEPS_PER_LOOK;
        jinx_lua_spend(L, looks > 1000000 ? 1000000 : (int)looks);
    }
}
#define luai_jinxsteps(L, n) jinx_steps(L, (size_t)(n))

/* a loop of the libraries that would run more than max times; a length made up by __len is refused too */
#define JINX_LENGTH_MAX 100000
/* and charges the loop to the budget */
#define luai_jinxcount(L, n, max, what)                                                                     \
    ((n) > (max) ? (void)luaL_error(L, "%s over %d", what, (int)(max)) : (n) > 0 ? jinx_steps(L, (size_t)(n)) : (void)0)
#define luai_jinxlength(L, n) jinx_length(L, n)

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

static void jinx_cstack(lua_State *L)
{
    const size_t left = jinx_cstack_free();
    if (l_likely(left >= JINX_CSTACK_MARGIN))
        return;
    if (left < JINX_CSTACK_FLOOR)
        luaD_errerr(L); /* raising an error calls the message function, which would come back here */
    if (left >= JINX_CSTACK_PLAIN)
        luaG_runerror(L, "nested too deep");
    setsvalue2s(L, L->top.p, luaS_newliteral(L, "nested too deep"));
    L->top.p++; /* as luaD_errerr does: EXTRA_STACK has room for it */
    luaG_errormsg(L);
}

static lua_Integer jinx_length(lua_State *L, lua_Integer n)
{
    if (n < 0 || n > JINX_LENGTH_MAX)
        luaL_error(L, "table length %d out of range (0 to %d)", (int)n, JINX_LENGTH_MAX);
    return n;
}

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

/*
 * An error that nothing catches makes Lua call its panic function and then abort(). These calls are where
 * the view enters Lua: the panic function jumps back out of them, and they give JINX_LUA_LOST. Nothing of
 * C++ lies between the two, so nothing is skipped that would have to be undone. The state is then in no
 * order to be used or closed again: the view leaves it as it is.
 */
#define JINX_LUA_LOST (-1)
static jmp_buf *jinx_way_back;

static int jinx_panic(lua_State *L)
{
    (void)L;
    if (jinx_way_back)
        longjmp(*jinx_way_back, 1);
    return 0; /* outside these calls: Lua aborts, as it would have */
}

int jinx_lua_pcall(lua_State *L, int arguments, int results)
{
    jmp_buf here;
    jmp_buf *volatile outer = jinx_way_back;
    int status;
    if (setjmp(here)) {
        jinx_way_back = outer;
        return JINX_LUA_LOST;
    }
    jinx_way_back = &here;
    lua_atpanic(L, jinx_panic);
    status = lua_pcall(L, arguments, results, 0);
    jinx_way_back = outer;
    return status;
}

int jinx_lua_load(lua_State *L, const char *text, size_t size, const char *name)
{
    jmp_buf here;
    jmp_buf *volatile outer = jinx_way_back;
    int status;
    if (setjmp(here)) {
        jinx_way_back = outer;
        return JINX_LUA_LOST;
    }
    jinx_way_back = &here;
    lua_atpanic(L, jinx_panic);
    status = luaL_loadbufferx(L, text, size, name, "t"); /* text only: compiled code is not checked by Lua */
    jinx_way_back = outer;
    return status;
}

int jinx_lua_close(lua_State *L)
{
    jmp_buf here;
    jmp_buf *volatile outer = jinx_way_back;
    if (setjmp(here)) {
        jinx_way_back = outer;
        return JINX_LUA_LOST;
    }
    jinx_way_back = &here;
    lua_atpanic(L, jinx_panic);
    lua_close(L);
    jinx_way_back = outer;
    return LUA_OK;
}

#endif
