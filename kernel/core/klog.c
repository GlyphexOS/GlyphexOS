/*
 * GlyphexOS - kernel log ring buffer with console and file sinks.
 */
#define LOG_TAG "klog"
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>
#include <glyphex/time.h>
#include <glyphex/vfs.h>

#include <string.h>
#include <stdarg.h>
#include <fcntl.h>

#include "FreeRTOS.h"
#include "task.h"

#define KLOG_RING_SIZE  (1024 * 1024)

static char              ring[KLOG_RING_SIZE];
static volatile uint64_t total;               /* bytes ever logged */
static void            (*console_putc)(char);
static volatile bool     console_on = true;
static volatile unsigned n_err, n_warn;

#define RECENT_ERRS 6
#define RECENT_LEN  96
static char     recent_err[RECENT_ERRS][RECENT_LEN];
static unsigned recent_next;

static int               log_fd = -1;
static uint64_t          flushed;             /* bytes already in the file */
static kmutex_t          flush_lock;
static char              flush_buf[4096];

void klog_init(void)
{
    kmutex_init(&flush_lock);
}

void klog_set_console(void (*putc_fn)(char c))
{
    console_putc = putc_fn;
}

void klog_console_enable(bool on)
{
    console_on = on;
}

static void ring_append(const char *s, size_t n)
{
    uint32_t f = irq_save();
    for (size_t i = 0; i < n; i++)
        ring[(total + i) % KLOG_RING_SIZE] = s[i];
    total += n;
    irq_restore(f);
}

static void (*line_hook)(void);

void klog_set_line_hook(void (*fn)(void)) { line_hook = fn; }

static void klog_emit(const char *line, size_t n)
{
    ring_append(line, n);
    if (line_hook && !in_irq())
        line_hook();
    if (console_on && console_putc) {
        for (size_t i = 0; i < n; i++) {
            if (line[i] == '\n')
                console_putc('\r');
            console_putc(line[i]);
        }
    }
}

static char level_char(int level)
{
    switch (level) {
    case KLOG_ERR:  return 'E';
    case KLOG_WARN: return 'W';
    case KLOG_INFO: return 'I';
    default:        return 'D';
    }
}

void klog(int level, const char *tag, const char *fmt, ...)
{
    char line[640];
    uint64_t us = uptime_us();
    int n = ksnprintf(line, sizeof(line), "[%5lu.%06lu] %c %s: ",
                      (unsigned long)(us / 1000000u), (unsigned long)(us % 1000000u),
                      level_char(level), tag ? tag : "?");
    if (n >= (int)sizeof(line) - 2)
        n = sizeof(line) - 2;
    int n_prefix = n;

    va_list ap;
    va_start(ap, fmt);
    int m = kvsnprintf(line + n, sizeof(line) - n - 1, fmt, ap);
    va_end(ap);
    if (m < 0)
        m = 0;
    n += m;
    if (n > (int)sizeof(line) - 2)
        n = sizeof(line) - 2;
    if (n == 0 || line[n - 1] != '\n')
        line[n++] = '\n';
    line[n] = '\0';

    if (level <= KLOG_ERR) {
        /* Keep the last few error messages (without the prefix) for the screen. */
        uint32_t f = irq_save();
        char *dst = recent_err[recent_next % RECENT_ERRS];
        ksnprintf(dst, RECENT_LEN, "%s: %s", tag ? tag : "?", line + n_prefix);
        char *nl = strchr(dst, '\n');
        if (nl) *nl = '\0';
        recent_next++;
        irq_restore(f);
        n_err++;
    }
    else if (level == KLOG_WARN)
        n_warn++;

    klog_emit(line, (size_t)n);

    /* Warnings and errors reach the card at once, whatever the flush interval. */
    extern void klog_kick_flusher(void);
    if (level <= KLOG_WARN)
        klog_kick_flusher();
}

void klog_hexdump(int level, const char *tag, const char *title, const void *data, size_t len)
{
    const uint8_t *p = data;
    klog(level, tag, "%s (%u bytes):", title, (unsigned)len);
    for (size_t off = 0; off < len; off += 16) {
        char hex[16 * 3 + 1], asc[17];
        size_t k;
        for (k = 0; k < 16 && off + k < len; k++) {
            uint8_t b = p[off + k];
            ksnprintf(hex + k * 3, 4, "%02x ", b);
            asc[k] = (b >= 32 && b < 127) ? (char)b : '.';
        }
        hex[k * 3] = '\0';
        asc[k] = '\0';
        klog(level, tag, "  %04x: %-48s %s", (unsigned)off, hex, asc);
    }
}

uint64_t klog_total_bytes(void)
{
    return total;
}

size_t klog_read(uint64_t *pos, char *buf, size_t len)
{
    uint32_t f = irq_save();
    uint64_t t = total;
    if (*pos + KLOG_RING_SIZE < t)
        *pos = t - KLOG_RING_SIZE;          /* overwritten data is lost */
    size_t avail = (size_t)(t - *pos);
    if (len > avail)
        len = avail;
    for (size_t i = 0; i < len; i++)
        buf[i] = ring[(*pos + i) % KLOG_RING_SIZE];
    *pos += len;
    irq_restore(f);
    return len;
}

void klog_ring(const char **buf, size_t *size, uint64_t *t)
{
    *buf = ring;
    *size = KLOG_RING_SIZE;
    *t = total;
}

unsigned klog_error_count(void) { return n_err; }

int klog_recent_errors(char out[][96], int max)
{
    uint32_t f = irq_save();
    int have = recent_next < RECENT_ERRS ? (int)recent_next : RECENT_ERRS;
    if (max > have) max = have;
    for (int i = 0; i < max; i++) {
        unsigned idx = (recent_next - (unsigned)max + (unsigned)i) % RECENT_ERRS;
        memcpy(out[i], recent_err[idx], RECENT_LEN);
    }
    irq_restore(f);
    return max;
}
unsigned klog_warn_count(void)  { return n_warn; }

/* ---------------------------------------------------------------- file sink */

int klog_attach_file(const char *path)
{
    int fd = vfs_open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        LOGE("cannot open %s (%d)", path, fd);
        return fd;
    }
    kmutex_lock(&flush_lock);
    log_fd = fd;
    flushed = (total > KLOG_RING_SIZE) ? total - KLOG_RING_SIZE : 0;
    kmutex_unlock(&flush_lock);
    LOGI("persisting kernel log to %s", path);
    klog_sync();
    return 0;
}

/* Continue the log in a new file (log rotation, kernel/../storage.c): the
 * lines already written stay in the old file, nothing is written twice. */
int klog_switch_file(const char *path)
{
    klog_sync();
    int fd = vfs_open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return fd;
    kmutex_lock(&flush_lock);
    int old = log_fd;
    if (old >= 0) { vfs_fsync(old); vfs_close(old); }
    log_fd = fd;
    flushed = total;
    kmutex_unlock(&flush_lock);
    return 0;
}

void klog_detach_file(void)
{
    klog_sync();                            /* the last lines (e.g. shutdown) too */
    kmutex_lock(&flush_lock);
    if (log_fd >= 0) {
        vfs_fsync(log_fd);
        vfs_close(log_fd);
    }
    log_fd = -1;
    kmutex_unlock(&flush_lock);
}

void klog_sync(void)
{
    if (log_fd < 0 || in_irq() || g_kernel_panicking)
        return;
    /* Never wait: if another task is already flushing it will get our lines. */
    if (!kmutex_trylock(&flush_lock))
        return;
    while (log_fd >= 0 && flushed < total) {
        uint64_t before = flushed;
        size_t n = klog_read(&flushed, flush_buf, sizeof(flush_buf));
        if (n == 0)
            break;
        if (flushed - n != before) {
            /* Ring wrapped before we could flush. */
            static const char lost[] = "[... log lines lost: ring buffer overflow ...]\n";
            vfs_write(log_fd, lost, sizeof(lost) - 1);
        }
        ssize_t w = vfs_write(log_fd, flush_buf, n);
        if (w != (ssize_t)n) {
            int fd = log_fd;
            log_fd = -1;                    /* stop trying; avoid a log storm */
            kmutex_unlock(&flush_lock);
            LOGE("log file write failed (%d); file logging disabled", (int)w);
            vfs_close(fd);
            return;
        }
    }
    kmutex_unlock(&flush_lock);
}

static volatile uint32_t flush_ms = 250;
static TaskHandle_t flusher;

void klog_kick_flusher(void)
{
    if (!flusher || g_kernel_panicking) return;
    if (in_irq()) {
        BaseType_t woken = pdFALSE;
        vTaskNotifyGiveFromISR(flusher, &woken);
        portYIELD_FROM_ISR(woken);
    } else if (sched_running()) {
        xTaskNotifyGive(flusher);
    }
}

void klog_set_flush_interval(uint32_t ms)
{
    flush_ms = ms < 50 ? 50 : ms;
    LOGI("log flush interval now %lu ms (errors and warnings are still flushed at once)",
         (unsigned long)flush_ms);
}

static void flusher_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(flush_ms));
        klog_sync();
    }
}

void klog_start_flusher(void)
{
    xTaskCreate(flusher_task, "klogd", 2048, NULL, configMAX_PRIORITIES - 2, &flusher);
}
