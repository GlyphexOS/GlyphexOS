/*
 * GlyphexOS - hardware bring-up status registry.
 */
#define LOG_TAG "hw"
#include <glyphex/hwstatus.h>
#include <glyphex/kprintf.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>
#include <glyphex/vfs.h>

#include <stdarg.h>
#include <string.h>

static struct hw_item items[HW_MAX_ITEMS];
static uint32_t start_ms[HW_MAX_ITEMS];
static int n_items;
static void (*listener)(int id);

void hwstatus_set_listener(void (*fn)(int id)) { listener = fn; }
int hwstatus_count(void) { return n_items; }
const struct hw_item *hwstatus_get(int id) { return (id >= 0 && id < n_items) ? &items[id] : NULL; }

const char *hwstatus_state_name(enum hw_state st)
{
    static const char *n[] = { "....", "BUSY", " OK ", "WARN", "FAIL", "SKIP" };
    return (unsigned)st < 6 ? n[st] : "????";
}

int hwstatus_add(const char *name)
{
    if (n_items >= HW_MAX_ITEMS) return HW_MAX_ITEMS - 1;
    int id = n_items++;
    strncpy(items[id].name, name, sizeof(items[id].name) - 1);
    items[id].state = HW_RUNNING;
    items[id].detail[0] = '\0';
    start_ms[id] = uptime_ms();
    LOGI("---- %s ----", name);
    if (listener) listener(id);
    return id;
}

void hwstatus_set(int id, enum hw_state st, const char *fmt, ...)
{
    if (id < 0 || id >= n_items) return;
    struct hw_item *it = &items[id];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(it->detail, sizeof(it->detail), fmt, ap);
    va_end(ap);
    it->state = st;
    it->ms = uptime_ms() - start_ms[id];
    int level = st == HW_FAIL ? KLOG_ERR : st == HW_WARN ? KLOG_WARN : KLOG_INFO;
    klog(level, LOG_TAG, "[%s] %s: %s (%u ms)", hwstatus_state_name(st), it->name, it->detail, it->ms);
    klog_sync();
    if (listener) listener(id);
}

int hwstatus_format(char *buf, size_t n)
{
    int pos = 0;
    for (int i = 0; i < n_items && pos < (int)n - 1; i++)
        pos += ksnprintf(buf + pos, n - pos, "[%s] %-20s %s\n", hwstatus_state_name(items[i].state),
                         items[i].name, items[i].detail);
    return pos;
}
