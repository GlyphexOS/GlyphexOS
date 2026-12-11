/*
 * GlyphexOS - kernel log (dmesg-style).
 *
 * Lines look like "[    1.234567] I subsys: message". The log lives in a RAM
 * ring buffer, is echoed to UART1 (optional) and persisted to a file on the
 * SD card by the log flusher (see klog_attach_file()).
 *
 * Each source file defines LOG_TAG before including this header and uses
 * LOGE/LOGW/LOGI/LOGD.
 */
#ifndef GLYPHEX_KLOG_H
#define GLYPHEX_KLOG_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

enum klog_level {
    KLOG_ERR   = 3,
    KLOG_WARN  = 4,
    KLOG_INFO  = 6,
    KLOG_DEBUG = 7,
};

void klog_init(void);
void klog(int level, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void klog_hexdump(int level, const char *tag, const char *title, const void *data, size_t len);

/* Console sink (UART). */
void klog_set_console(void (*putc_fn)(char c));
void klog_console_enable(bool on);
/* Called after every log line (task/boot context only), e.g. the early SD log. */
void klog_set_line_hook(void (*fn)(void));

/* Persisting: open (append) the given file and copy everything logged so far
 * into it; afterwards klog_sync() and the flusher task keep it up to date. */
int  klog_attach_file(const char *path);
void klog_detach_file(void);
int  klog_switch_file(const char *path);  /* rotation: continue in a new file */
void klog_sync(void);                   /* flush to the file now (task context) */
void klog_start_flusher(void);          /* background flush every 250 ms */
void klog_set_flush_interval(uint32_t ms);

/* Raw access for /dev/kmsg and the panic writer. */
uint64_t klog_total_bytes(void);
size_t   klog_read(uint64_t *pos, char *buf, size_t len);
void     klog_ring(const char **buf, size_t *size, uint64_t *total);

/* Counters for the status screen. */
unsigned klog_error_count(void);
/* The most recent error messages, oldest first; returns how many were copied. */
int      klog_recent_errors(char out[][96], int max);
unsigned klog_warn_count(void);

#ifndef LOG_TAG
#define LOG_TAG "kernel"
#endif

#define LOGE(...) klog(KLOG_ERR,   LOG_TAG, __VA_ARGS__)
#define LOGW(...) klog(KLOG_WARN,  LOG_TAG, __VA_ARGS__)
#define LOGI(...) klog(KLOG_INFO,  LOG_TAG, __VA_ARGS__)
#define LOGD(...) klog(KLOG_DEBUG, LOG_TAG, __VA_ARGS__)

#endif
