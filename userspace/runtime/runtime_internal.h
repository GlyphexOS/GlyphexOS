/*
 * GlyphexOS - runtime internals shared by runtime.c and the Lua API files.
 */
#ifndef GLYPHEX_RUNTIME_INTERNAL_H
#define GLYPHEX_RUNTIME_INTERNAL_H

#include <glyphex/runtime.h>
#include <glyphex/packages.h>
#include <glyphex/zip.h>

#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

#include "lua.h"
#include "lauxlib.h"

enum proc_state { PS_STARTING, PS_RUNNING, PS_EXITED, PS_FAILED };

#define PROC_TIMERS 16

struct gx_proc {
    struct package   pkg;              /* copy of the manifest */
    lua_State       *L;
    TaskHandle_t     task;
    QueueHandle_t    q;                /* struct gx_event */
    volatile int     state;
    char             error[640];
    size_t           mem, mem_limit, mem_peak;
    volatile bool    kill;
    bool             kill_hard;       /* it hangs: no time to save, counts as a failure */
    char             kill_reason[96];
    volatile bool    waiting;          /* blocked in gx.event.wait */
    volatile uint32_t busy_since;      /* uptime ms when it last left wait */
    struct zip      *zip;
    char             arg[320];
    char             result[48];
    char             chain[320];       /* gx.reader.open: book to open when this process ends */
    struct { int id; uint32_t due, period; } timers[PROC_TIMERS];
    int              next_timer;
    uint32_t         started_ms;
    uint32_t         events, draws;
    bool             invert_colors;   /* gx.screen.set_invert: dark-mode drawing */
    int              mirror;          /* 0 as written, 1 mirrored (right-to-left language), 2 moved by mirror_dx */
    int              mirror_dx;
    struct i18n_catalog *catalog;     /* the package's own translations */
    int              touch_dy;        /* gx.screen.set_viewport: touches are moved up by this */
    uint32_t         kill_ms;         /* when it was asked to stop */
    bool             stuck_logged;    /* "did not stop" was logged (stuck in native code) */
};

/* The process a Lua state belongs to. */
static inline struct gx_proc *proc_of(lua_State *L)
{
    return *(struct gx_proc **)lua_getextraspace(L);
}

bool proc_is_foreground(const struct gx_proc *p);
bool proc_is_running(const char *pkg_id);
/* Wait for the next event (timers included); timeout_ms < 0 = forever.
 * Returns false on timeout. */
bool proc_wait_event(struct gx_proc *p, struct gx_event *ev, int timeout_ms);
int  proc_timer_start(struct gx_proc *p, uint32_t ms, bool repeat);
void proc_timer_stop(struct gx_proc *p, int id);
extern int gx_exit_sentinel;

/* Lua API registration (lapi_*.c). */
void lapi_open(lua_State *L, struct gx_proc *p);
void lapi_gfx_open(lua_State *L);
void lapi_files_open(lua_State *L);
void lapi_gray_open(lua_State *L);
void lapi_i18n_open(lua_State *L);
void lapi_sys_open(lua_State *L);
void lapi_doc_open(lua_State *L);
void lapi_net_open(lua_State *L);      /* gx.wifi, gx.usb, gx.dict, battery stats, tasks */

/* System UI (touch test) borrows the screen: processes may not draw. */
void runtime_set_system_ui(bool on);
bool runtime_system_ui(void);

const char *gx_event_name(int type);

#endif
