/*
 * GlyphexOS - alarms that wake the reader (include/glyphex/alarms.h).
 *
 * /var/lib/glyphex/alarms.tsv, one alarm per line:
 *   id owner when days local_min snooze enabled light title body action
 * Written to alarms.tsv.new and renamed, so a power cut never loses them.
 */
#define LOG_TAG "alarm"
#include <glyphex/alarms.h>
#include <glyphex/timezone.h>
#include <glyphex/time.h>
#include <glyphex/vfs.h>
#include <glyphex/paths.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ALARMS_FILE GX_STATE_DIR "/alarms.tsv"

static struct alarm list[ALARM_MAX];
static int n;
static uint32_t next_id = 1;
static kmutex_t lock;

static uint32_t now(void) { return time_wallclock_valid() ? (uint32_t)time_wallclock() : 0; }

static void clean_field(char *s)
{
    for (; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' ';
}

static void save(void)
{
    static char buf[ALARM_MAX * 420];
    size_t o = 0;
    for (int i = 0; i < n && o < sizeof(buf) - 420; i++) {
        const struct alarm *a = &list[i];
        o += (size_t)ksnprintf(buf + o, sizeof(buf) - o, "%lu\t%s\t%lu\t%u\t%u\t%u\t%d\t%d\t%s\t%s\t%s\n",
                               (unsigned long)a->id, a->owner, (unsigned long)a->when, a->days, a->local_min,
                               a->snooze_min, a->enabled, a->light, a->title, a->body, a->action);
    }
    vfs_mkdir_p(GX_STATE_DIR, 0755);
    if (vfs_write_file(ALARMS_FILE ".new", buf, o, false) < 0 || vfs_rename(ALARMS_FILE ".new", ALARMS_FILE) < 0)
        LOGW("cannot save %s", ALARMS_FILE);
}

void alarms_init(void)
{
    kmutex_lock(&lock);
    n = 0;
    static char data[ALARM_MAX * 420];
    ssize_t len = vfs_read_file(ALARMS_FILE, data, sizeof(data) - 1);
    data[len > 0 ? len : 0] = 0;
    for (char *line = data, *next; *line && n < ALARM_MAX; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0; else next = line + strlen(line);
        char *f[11];
        int k = 0;
        f[k++] = line;
        for (char *p = line; *p && k < 11; p++) if (*p == '\t') { *p = 0; f[k++] = p + 1; }
        if (k < 11) continue;
        struct alarm *a = &list[n];
        memset(a, 0, sizeof(*a));
        a->id = (uint32_t)strtoul(f[0], NULL, 10);
        snprintf(a->owner, sizeof(a->owner), "%s", f[1]);
        a->when = (uint32_t)strtoul(f[2], NULL, 10);
        a->days = (uint8_t)atoi(f[3]);
        a->local_min = (uint16_t)atoi(f[4]);
        a->snooze_min = (uint8_t)atoi(f[5]);
        a->enabled = atoi(f[6]) != 0;
        a->light = atoi(f[7]) != 0;
        snprintf(a->title, sizeof(a->title), "%s", f[8]);
        snprintf(a->body, sizeof(a->body), "%s", f[9]);
        snprintf(a->action, sizeof(a->action), "%s", f[10]);
        if (a->id >= next_id) next_id = a->id + 1;
        n++;
    }
    /* repeating alarms that were due while the reader was off: on to their next day */
    uint32_t t = now();
    for (int i = 0; i < n && t; i++)
        if (list[i].enabled && list[i].days && list[i].when + 3600 < t)
            list[i].when = alarm_next_time(t, list[i].local_min, list[i].days);
    if (n) LOGI("%d alarm(s), next at %lu", n, (unsigned long)alarms_next());
    kmutex_unlock(&lock);
}

uint32_t alarm_next_time(uint32_t after, uint16_t local_min, uint8_t days)
{
    if (!days) days = 0x7F;
    int64_t loc = tz_local((int64_t)after);
    int64_t day0 = loc - ((loc % 86400) + 86400) % 86400;               /* local midnight today */
    for (int d = 0; d <= 8; d++) {
        int64_t lt = day0 + (int64_t)d * 86400 + (int64_t)local_min * 60;
        int wday = (int)(((lt / 86400) + 4) % 7);                        /* 1970-01-01 was a Thursday */
        if (wday < 0) wday += 7;
        if (!(days & (1u << wday))) continue;
        /* local -> UTC (offset taken at the guess, then corrected once) */
        int64_t utc = lt - (int64_t)tz_offset_min(lt) * 60;
        utc = lt - (int64_t)tz_offset_min(utc) * 60;
        if (utc > (int64_t)after) return (uint32_t)utc;
    }
    return after + 86400;
}

uint32_t alarm_set(const struct alarm *in)
{
    if (!in || !in->owner[0]) return 0;
    struct alarm a = *in;
    clean_field(a.title); clean_field(a.body); clean_field(a.action); clean_field(a.owner);
    if (a.local_min >= 1440) a.local_min = 0;
    if (a.days) a.when = alarm_next_time(now(), a.local_min, a.days);
    if (!a.when) return 0;
    kmutex_lock(&lock);
    int slot = -1;
    if (a.id) for (int i = 0; i < n; i++) if (list[i].id == a.id && !strcmp(list[i].owner, a.owner)) slot = i;
    if (slot < 0) {
        if (n >= ALARM_MAX) { kmutex_unlock(&lock); return 0; }
        slot = n++;
        a.id = next_id++;
    }
    list[slot] = a;
    save();
    kmutex_unlock(&lock);
    LOGI("alarm %lu from %s: %s at %lu (days 0x%02x, %s)", (unsigned long)a.id, a.owner, a.title,
         (unsigned long)a.when, a.days, a.enabled ? "on" : "off");
    return a.id;
}

int alarm_cancel(const char *owner, uint32_t id)
{
    kmutex_lock(&lock);
    for (int i = 0; i < n; i++) {
        if (list[i].id != id || (owner && strcmp(list[i].owner, owner))) continue;
        memmove(&list[i], &list[i + 1], sizeof(list[0]) * (size_t)(n - i - 1));
        n--;
        save();
        kmutex_unlock(&lock);
        LOGI("alarm %lu cancelled", (unsigned long)id);
        return 0;
    }
    kmutex_unlock(&lock);
    return -1;
}

int alarm_list(const char *owner, struct alarm *out, int max)
{
    int k = 0;
    kmutex_lock(&lock);
    for (int i = 0; i < n && k < max; i++) if (!owner || !strcmp(list[i].owner, owner)) out[k++] = list[i];
    kmutex_unlock(&lock);
    return k;
}

uint32_t alarms_next(void)
{
    uint32_t best = 0;
    for (int i = 0; i < n; i++) if (list[i].enabled && list[i].when && (!best || list[i].when < best)) best = list[i].when;
    return best;
}

bool alarms_take_due(struct alarm *out)
{
    uint32_t t = now();
    if (!t) return false;
    kmutex_lock(&lock);
    for (int i = 0; i < n; i++) {
        struct alarm *a = &list[i];
        if (!a->enabled || !a->when || a->when > t) continue;
        bool stale = t - a->when > 30 * 60;          /* missed by more than half an hour: do not ring late */
        if (!stale) *out = *a;
        if (a->days) a->when = alarm_next_time(t, a->local_min, a->days);
        else a->enabled = false;
        save();
        kmutex_unlock(&lock);
        if (stale) { LOGW("alarm %lu (%s) was missed: not ringing late", (unsigned long)a->id, a->title); return false; }
        LOGI("alarm %lu rings: %s", (unsigned long)out->id, out->title);
        return true;
    }
    kmutex_unlock(&lock);
    return false;
}

void alarm_snooze(const struct alarm *a, int minutes)
{
    struct alarm s = *a;
    s.id = 0;                          /* a one-off copy: the repeating alarm keeps its own schedule */
    s.days = 0;
    s.enabled = true;
    s.when = now() + (uint32_t)(minutes > 0 ? minutes : 10) * 60u;
    char t[64];
    ksnprintf(t, sizeof(t), "%.50s (snoozed)", a->title);
    snprintf(s.title, sizeof(s.title), "%s", strstr(a->title, "(snoozed)") ? a->title : t);
    alarm_set(&s);
}
