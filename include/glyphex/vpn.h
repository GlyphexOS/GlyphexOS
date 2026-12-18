/*
 * GlyphexOS - VPN (WireGuard), for everything or for chosen apps
 * (userspace/net/vpn.c, docs/vpn.md).
 *
 * Tunnels are ordinary wg-quick files (.conf), as every WireGuard provider
 * offers them, kept in the user's home: ~/.config/glyphex/vpn/<name>.conf
 * (so they are encrypted with it).
 *
 *   vpn.mode    off | apps | all
 *   vpn.config  the tunnel used
 *   vpn.apps    package ids, comma separated (mode "apps")
 *   vpn.auto    connect by itself: when such an app goes online (apps), or as
 *               soon as Wi-Fi is there (all)
 *   vpn.block   without the tunnel these apps get no connection at all
 */
#ifndef GLYPHEX_VPN_H
#define GLYPHEX_VPN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum vpn_state { VPN_OFF, VPN_CONNECTING, VPN_UP, VPN_FAILED };

struct vpn_status {
    enum vpn_state state;
    char     config[48];
    char     error[128];
    char     endpoint[64];      /* host:port */
    uint32_t ip;                /* our address in the tunnel, host byte order */
    uint32_t since_ms;          /* uptime it came up */
};

#define VPN_MAX_CONFIGS 24

void vpn_init(void);
void vpn_get(struct vpn_status *st);
const char *vpn_state_name(enum vpn_state s);
/* Names of the tunnels (without .conf), sorted. */
int  vpn_list(char names[][48], int max);
/* Check a wg-quick file and keep it as a tunnel. Returns 0, or -1 with a reason. */
int  vpn_import(const char *name, const char *text, size_t len, char *err, size_t errlen);
int  vpn_remove(const char *name);
/* Ask for it to be connected / disconnected (returns at once). */
int  vpn_connect(char *err, size_t errlen);
void vpn_disconnect(void);
/* Does this package go through the VPN (mode and list)? */
bool vpn_wanted_for(const char *pkg_id);
/* The package a task works for, inherited by every task it starts. */
void vpn_set_task_owner(const char *pkg_id);
const char *vpn_task_owner(void);
/* A package was opened: with vpn.auto the tunnel is brought up for it. */
void vpn_app_started(const char *pkg_id);
/* A package ended: in mode "apps" the tunnel closes a few seconds after the
 * last chosen app did. */
void vpn_app_stopped(const char *pkg_id);

/* Who made connections while the tunnel was up: through it, or around it
 * (mode "apps": every app that is not chosen, and the system). */
struct vpn_user {
    char     id[48];            /* package id, or "system" */
    uint32_t tunnel, direct;    /* connections */
    uint32_t last_ms;
};
int  vpn_users(struct vpn_user *out, int max);

#endif
