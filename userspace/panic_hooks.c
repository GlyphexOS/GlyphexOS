/*
 * GlyphexOS - panic persistence and panic screen.
 *
 * /var/log/panic.log is preallocated (1 MB of newlines) by the image
 * builder. At boot its sectors are looked up once; on a panic the log ring is
 * written straight to those sectors with polled SD writes, bypassing the
 * filesystem, so the crash report survives even if the filesystem code is
 * what crashed. The file is a normal file when the card is read on a PC.
 */
#define LOG_TAG "panic"
#include <glyphex/panic.h>
#include <glyphex/ext2.h>
#include <glyphex/block.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/epdc.h>
#include <glyphex/fb.h>
#include <glyphex/power.h>
#include <glyphex/frontlight.h>
#include <glyphex/vfs.h>
#include <glyphex/kernel.h>
#include <glyphex/soc.h>

#include <stdlib.h>
#include <string.h>
#include <fcntl.h>

#define PANIC_LOG "/var/log/panic.log"
#define MAX_RUNS 16

static struct ext2_extent runs[MAX_RUNS];
static int n_runs;
static uint64_t file_size;
static struct blockdev *disk;
static unsigned boot_no;
static char sector_buf[512];
static char prev_reason[160];         /* the previous boot's panic, for a notification */

const char *panic_previous_reason(void) { return prev_reason[0] ? prev_reason : NULL; }

void panic_log_prepare(struct ext2_fs *fs, struct blockdev *bd, unsigned boot_number)
{
    disk = block_disk(bd);
    boot_no = boot_number;

    /* Report a panic left by the previous boot. */
    char head[2048];
    ssize_t n = vfs_read_file(PANIC_LOG, head, sizeof(head) - 1);
    if (n > 0) {
        head[n] = '\0';
        if (!strncmp(head, "GLYPHEXOS PANIC", 15)) {
            const char *why = head + 15;
            if (*why == ':') why++;
            while (*why == ' ') why++;
            size_t rl = strcspn(why, "\n");
            ksnprintf(prev_reason, sizeof(prev_reason), "%.*s", (int)(rl < sizeof(prev_reason) - 1 ? rl : sizeof(prev_reason) - 1), why);
            char copy[64];
            ksnprintf(copy, sizeof(copy), "/var/log/crash-%04u.log", boot_number - 1);
            LOGW("the previous boot crashed; report saved as %s. First lines:", copy);
            char *save = NULL;
            int lines = 0;
            for (char *l = strtok_r(head, "\n", &save); l && lines < 12; l = strtok_r(NULL, "\n", &save), lines++)
                LOGW("  | %s", l);
            /* Keep the report as its own file, then mark panic.log empty
             * (overwriting in place keeps its preallocated blocks). */
            int in = vfs_open(PANIC_LOG, O_RDONLY, 0);
            int out = vfs_open(copy, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            char *chunk = malloc(65536);
            if (in >= 0 && out >= 0 && chunk) {
                ssize_t r;
                while ((r = vfs_read(in, chunk, 65536)) > 0)
                    if (vfs_write(out, chunk, (size_t)r) != r) break;
            }
            free(chunk);
            if (in >= 0) vfs_close(in);
            if (out >= 0) vfs_close(out);
            char blank[64];
            int bl = ksnprintf(blank, sizeof(blank), "(no crash recorded since boot %u)\n", boot_number);
            memset(blank + bl, '\n', sizeof(blank) - (size_t)bl);
            int fd = vfs_open(PANIC_LOG, O_WRONLY, 0);
            if (fd >= 0) {
                vfs_pwrite(fd, blank, sizeof(blank), 0);
                vfs_close(fd);
            }
        }
    }

    n_runs = ext2_map_file(fs, PANIC_LOG, runs, MAX_RUNS, &file_size);
    if (n_runs <= 0) {
        LOGW("%s not usable (%d): crash reports will only reach the main log", PANIC_LOG, n_runs);
        n_runs = 0;
        return;
    }
    LOGI("crash reports go to %s (%llu bytes in %d extent%s)", PANIC_LOG,
         (unsigned long long)file_size, n_runs, n_runs == 1 ? "" : "s");
}

/* Write 'len' bytes of the report stream at file offset 'off'. */
static void put_bytes(uint64_t *off, const char *src, size_t len)
{
    while (len && *off < file_size) {
        uint64_t sector_index = *off / 512;
        size_t in = (size_t)(*off % 512);
        size_t take = 512 - in;
        if (take > len) take = len;
        memcpy(sector_buf + in, src, take);
        *off += take;
        src += take;
        len -= take;
        if (in + take == 512) {
            uint64_t s = sector_index;
            for (int i = 0; i < n_runs; i++) {
                if (s < runs[i].sectors) {
                    block_write(disk, runs[i].lba + s, 1, sector_buf);
                    break;
                }
                s -= runs[i].sectors;
            }
            memset(sector_buf, '\n', sizeof(sector_buf));
        }
    }
}

static void persist_log(const char *reason)
{
    if (!n_runs || !disk) {
        LOGE("no crash log file available");
        return;
    }
    memset(sector_buf, '\n', sizeof(sector_buf));
    uint64_t off = 0;
    char hdr[384];
    int hl = ksnprintf(hdr, sizeof(hdr),
                       "GLYPHEXOS PANIC: %s\nboot %u, uptime %lu ms, %s %s\n"
                       "---- kernel log (most recent part) ----\n",
                       reason, boot_no, (unsigned long)uptime_ms(), GLYPHEX_NAME, GLYPHEX_VERSION);
    put_bytes(&off, hdr, (size_t)hl);

    const char *ring;
    size_t ring_size;
    uint64_t total;
    klog_ring(&ring, &ring_size, &total);
    uint64_t avail = total < ring_size ? total : ring_size;
    uint64_t room = file_size - off - 64;
    uint64_t take = avail < room ? avail : room;
    uint64_t pos = total - take;
    while (take) {
        size_t idx = (size_t)(pos % ring_size);
        size_t chunk = ring_size - idx;
        if (chunk > take) chunk = (size_t)take;
        put_bytes(&off, ring + idx, chunk);
        pos += chunk;
        take -= chunk;
    }
    static const char end[] = "\n---- end of crash report ----\n";
    put_bytes(&off, end, sizeof(end) - 1);
    /* Flush the partial sector, then blank the rest of the file (newlines). */
    size_t fill = (size_t)((512 - off % 512) % 512);
    char pad[512];
    memset(pad, '\n', sizeof(pad));
    put_bytes(&off, pad, fill);
    while (off < file_size)
        put_bytes(&off, pad, 512);
    LOGE("crash report written to %s", PANIC_LOG);
}

static void show_message(const char *reason)
{
    if (!epdc_ready()) return;
    int w = fb_width(), h = fb_height();
    fb_fill_rect(0, h / 2 - 260, w, 520, GRAY_BLACK);
    fb_text_centered(w / 2, h / 2 - 220, &font_title, "KERNEL PANIC", GRAY_WHITE, GRAY_BLACK);
    char line[48];
    size_t len = strlen(reason);
    int y = h / 2 - 100;
    for (size_t i = 0; i < len && y < h / 2 + 120; i += 40, y += 40) {
        size_t n = len - i < 40 ? len - i : 40;
        memcpy(line, reason + i, n);
        line[n] = '\0';
        fb_text_centered(w / 2, y, &font_body, line, GRAY_WHITE, GRAY_BLACK);
    }
    fb_text_centered(w / 2, h / 2 + 170, &font_small, "Report saved to /var/log/panic.log",
                     GRAY_LIGHT, GRAY_BLACK);
    fb_text_centered(w / 2, h / 2 + 205, &font_small, uptime_ms() > 60000 ?
                     "Restarting in 15 s. Press the power button to power off." :
                     "Press the power button to power off.", GRAY_LIGHT, GRAY_BLACK);
    fb_flush(WF_MODE_GC16, false);
    epdc_power_off_idle();
}

static void restart(void)
{
    frontlight_off();
    epdc_power_off_idle();
    soc_reboot();
}

static void power_off(void)
{
    frontlight_off();
    rc5t619_power_off();
}

void panic_hooks_install(void)
{
    static const struct panic_hooks h = {
        .persist_log = persist_log,
        .show_message = show_message,
        .power_button_pressed = power_button_pressed,
        .power_off = power_off,
        .restart = restart,
    };
    panic_set_hooks(&h);
}
