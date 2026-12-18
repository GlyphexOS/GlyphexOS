/*
 * GlyphexOS - application runtime and session.
 *
 * Every running package (home manager or app) is a "process": a Lua state in
 * its own task with a memory limit, an event queue and timers. Processes form
 * a stack like Android activities: the home manager at the bottom, apps it
 * launches on top. Only the top process may draw and receives input.
 *
 * The session layer (called from the init task) turns raw touch events into
 * gestures, handles sleep/wake and the power button, detects hung processes
 * and tells the boot menu when the home manager stops.
 * See docs/sdk/architecture.md.
 */
#ifndef GLYPHEX_RUNTIME_H
#define GLYPHEX_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <glyphex/packages.h>
#include <glyphex/power.h>

enum gx_event_type {
    GXE_NONE,
    GXE_TAP,          /* short touch without movement (x, y) */
    GXE_LONG_PRESS,   /* finger held still >= 600 ms (x, y), sent while still down */
    GXE_SWIPE,        /* fast movement (x0, y0) -> (x, y), dir */
    GXE_DOWN,         /* raw touch: finger down / moved / lifted */
    GXE_MOVE,
    GXE_UP,
    GXE_RESUME,       /* became the foreground process again: redraw everything */
    GXE_PAUSE,        /* another process is now in front */
    GXE_TIMER,        /* a timer expired (id) */
    GXE_BATTERY,      /* battery level or charging state changed */
    GXE_SETTING,      /* a setting changed (key) */
    GXE_PACKAGES,     /* installed packages changed */
    GXE_QUIT,         /* the system asks the process to exit */
    GXE_SLEEP,        /* the device is going to sleep */
    GXE_WAKE,         /* the device woke up (followed by RESUME) */
    GXE_WIFI,         /* Wi-Fi state changed or a scan finished (key = "state" / "scan") */
    GXE_USB,          /* USB connection (key = "ask", "shared", "ejected", "plugged", "unplugged") */
    GXE_LIBRARY,      /* files in ~/Books changed (key = "files": not rescanned yet; "scanned": rescanned) */
    GXE_WEB,          /* a web page loading in the background made progress (id = page id) */
    GXE_NOTIFY,       /* notifications changed (key = "new" with id, "read", "cleared") */
    GXE_ASYNC,        /* a native library finished background work (id, key = its tag) */
    GXE_CLIPBOARD,    /* the clipboard changed (id = entry, key = "copied" / "changed") (0.10) */
    GXE_COUNT
};

enum gx_swipe_dir { GXD_NONE, GXD_LEFT, GXD_RIGHT, GXD_UP, GXD_DOWN };

struct gx_event {
    uint8_t  type, dir;
    int16_t  x, y, x0, y0;
    uint32_t time;           /* uptime ms */
    int32_t  id;             /* timer id, touch id */
    char     key[48];        /* setting key, resume result */
};

struct gx_proc;

void runtime_init(void);

/* Start the home manager (bottom of the stack). */
int  runtime_start_home(const struct package *p, char *err, size_t errlen);
/* Move the calling app (on top) behind the home manager, still running.
 * Launching it again brings it back (resume event key "launch:<arg>"). */
int  runtime_background(struct gx_proc *p);
/* Stop an app in the background (1 stopped, 0 not there, -1 still running);
 * restart background apps whose package has a new version. Both wait for the
 * session, so never call them from the init task. */
int  runtime_stop_background(const char *id, const char *why, uint32_t timeout_ms);
void runtime_packages_changed(void);
void runtime_packages_changed_later(void);   /* the same from a task of its own */
void runtime_autostart(void);              /* apps with background = auto (0.9) */

/* What runs (0.14): front first, then the apps behind it, then background apps. */
enum { RP_FRONT, RP_BEHIND, RP_BACKGROUND };
struct runtime_proc {
    char     id[64], name[48];
    int      where;
    bool     home, system, autostart;
    size_t   mem, mem_peak;
    uint32_t started_ms, events;
    uint64_t cpu_us;          /* processor time of its main task */
};
int  runtime_list(struct runtime_proc *out, int max);
int  runtime_stop(const char *id, const char *why);
bool runtime_start_background(const char *id);
/* Start an app on top of the stack. */
int  runtime_launch(const char *id, const char *arg, char *err, size_t errlen);
bool runtime_active(void);                  /* a home manager is running */
/* Called during long system work for the current process (library scans):
 * keeps the hang detector from stopping it. */
void runtime_keepalive(void);
/* After the home manager stopped: why (empty if it exited normally). */
const char *runtime_home_error(void);
bool runtime_home_failed(void);
/* Ask every process to stop and wait up to timeout_ms. */
void runtime_stop_all(uint32_t timeout_ms);

/* Session: feed raw input (from the init task's input loop). */
void session_input(const struct input_event *ev);
/* Periodic work: gestures, timers of hung processes, auto-sleep. Returns the
 * longest the caller may wait before calling again (ms). */
uint32_t session_tick(void);
void session_broadcast(const struct gx_event *ev);
bool session_sleeping(void);
void session_lock_shown(bool on);       /* awake, but the lock screen is up */
void session_sleep(void);
void session_sleep_screen(void);         /* draw what the screen shows while asleep */
void session_wake(void);
/* Called before waking (the lock screen): return false to stay asleep. */
void runtime_set_wake_guard(bool (*fn)(uint32_t slept_s));
/* The boot menu was requested from inside a session. */
bool session_boot_menu_requested(void);
void session_request_boot_menu(void);
void session_clear_boot_menu_request(void);
void session_resume_top(void);            /* tell the top process to redraw */
void session_note_activity(void);
/* The system borrows the screen (touch test): packages may not draw. */
void runtime_set_system_ui(bool on);

#endif
