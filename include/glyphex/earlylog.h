/*
 * GlyphexOS - early boot log written directly to /var/log/early.log's sectors
 * (see drivers/mmc/earlylog.c).
 */
#ifndef GLYPHEX_EARLYLOG_H
#define GLYPHEX_EARLYLOG_H

#include <stdbool.h>

int  earlylog_init(void);        /* 0 if the descriptor was found and logging started */
void earlylog_flush(void);       /* write new log lines (called after every log line) */
void earlylog_stop(void);        /* before the SD driver takes the controller */
bool earlylog_active(void);
const char *earlylog_state(void);

#endif
