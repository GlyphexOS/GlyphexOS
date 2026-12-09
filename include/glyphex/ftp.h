/*
 * GlyphexOS - FTP server (userspace/net/ftp.c): file access to the whole
 * SD card over Wi-Fi (passive mode, port 21).
 *
 * Whether it runs is decided by ftp_policy_update() from the settings:
 *   ftp.mode   follow  - on and off together with Wi-Fi (default)
 *              always  - on whenever Wi-Fi is connected
 *              never   - never
 *              stay_off- turned off with Wi-Fi, turned on only by hand
 *   ftp.enabled  the switch (current state; follow/stay_off change it)
 *   ftp.password empty = no password (any user name, anonymous)
 */
#ifndef GLYPHEX_FTP_H
#define GLYPHEX_FTP_H

#include <stdbool.h>

void ftp_init(void);
/* Wi-Fi switched on/off by the user (not by sleep): applies ftp.mode. */
void ftp_wifi_switched(bool on);
/* Start or stop the server to match ftp.enabled and the connection. */
void ftp_policy_update(void);
bool ftp_running(void);
int  ftp_clients(void);
unsigned long ftp_files_sent(void), ftp_files_received(void);

#endif
