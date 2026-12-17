/*
 * GlyphexOS - init: the first task. Brings up every piece of hardware in
 * order, records each result (boot screen, /proc/hw, log), then runs the
 * bring-up UI (status screen, touch test, power off).
 */
#define LOG_TAG "init"
#include <glyphex/kernel.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/arch.h>
#include <glyphex/ccm.h>
#include <glyphex/gpio.h>
#include <glyphex/pinmux.h>
#include <glyphex/imx6sll.h>
#include <glyphex/bootinfo.h>
#include <glyphex/soc.h>
#include <glyphex/mmc.h>
#include <glyphex/block.h>
#include <glyphex/vfs.h>
#include <glyphex/devfs.h>
#include <glyphex/ext2.h>
#include <glyphex/config.h>
#include <glyphex/hwstatus.h>
#include <glyphex/i2c.h>
#include <glyphex/power.h>
#include <glyphex/epdc.h>
#include <glyphex/fb.h>
#include <glyphex/touch.h>
#include <glyphex/frontlight.h>
#include <glyphex/reading.h>
#include <glyphex/uart.h>
#include <glyphex/ui.h>
#include <glyphex/earlylog.h>
#include <glyphex/powermon.h>
#include <glyphex/settings.h>
#include <glyphex/storage.h>
#include <glyphex/users.h>
#include <glyphex/lockscreen.h>
#include <glyphex/vpn.h>
#include <glyphex/i18n.h>
#include <glyphex/screens.h>
#include "mbedtls/platform_util.h"
#include <glyphex/alarms.h>
#include <glyphex/timezone.h>
#include <glyphex/frontlight.h>
#include <glyphex/packages.h>
#include <glyphex/books.h>
#include <glyphex/native.h>
#include <glyphex/runtime.h>
#include <glyphex/wifi.h>
#include <glyphex/usbms.h>
#include <glyphex/suspend.h>
#include <glyphex/notify.h>
#include <glyphex/clipboard.h>
#include <glyphex/update.h>
#include <glyphex/paths.h>
#include <string.h>
#include <glyphex/gfx.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "FreeRTOS.h"
#include "task.h"

extern size_t heap_used(void);
extern size_t heap_total(void);
void panic_hooks_install(void);
const char *panic_previous_reason(void);
void panic_log_prepare(struct ext2_fs *fs, struct blockdev *bd, unsigned boot_number);
static bool safe_mode;                  /* crashed while starting several times (panic_hooks.c) */
bool system_safe_mode(void) { return safe_mode; }
int  panic_crash_streak(void);
bool panic_safe_mode(void);
void panic_note_stable(void);
void sched_set_idle_hook(void (*fn)(void));

#define WAVEFORM_SECTOR 14336
#define HWCONFIG_SECTOR 1024

static struct usdhc     sd_host;
static struct sd_card   sd;
static struct blockdev *disk, *rootpart;
static struct ext2_fs  *rootfs;
static bool             root_ok, display_ok, display_fallback;
static unsigned         boot_number;
static uint8_t          i2c_found[3][16];
static int              i2c_nfound[3];

/* ------------------------------------------------------------ helpers */

static int sd_bd_read(struct blockdev *bd, uint64_t lba, uint32_t n, void *buf)
{
    return sd_read(bd->priv, lba, n, buf);
}

static int sd_bd_write(struct blockdev *bd, uint64_t lba, uint32_t n, const void *buf)
{
    return sd_write(bd->priv, lba, n, buf);
}

static bool i2c_has(int bus, uint8_t addr)
{
    for (int i = 0; i < i2c_nfound[bus - 1] && i < 16; i++)
        if (i2c_found[bus - 1][i] == addr) return true;
    return false;
}

/* Fallback when text rendering fails: one square per step, drawn with EPDC
 * fixed-value fills in native panel coordinates. Black = OK, dark gray =
 * warning, light gray = failure, small = skipped. */
static void draw_fallback_square(int id)
{
    const struct hw_item *it = hwstatus_get(id);
    if (!it || it->state == HW_RUNNING || it->state == HW_PENDING) return;
    int col = id % 8, row = id / 8;
    int x = 64 + col * 168, y = 120 + row * 190, sz = 128;
    uint8_t gray = it->state == HW_OK ? 0x00 : it->state == HW_WARN ? 0x55 : 0xAA;
    if (it->state == HW_SKIP) { x += 40; y += 40; sz = 48; }
    epdc_fill_fixed(x, y, sz, sz, 0xFF, gray, WF_MODE_GC16);
}

#define BRINGUP_STEPS 21
static bool boot_details;           /* debug.boot_details: the list of steps instead of the logo */

static void on_hw_change(int id)
{
    if (display_ok && boot_details)
        bootscreen_update_item(id);
    else if (display_ok) {
        if (hwstatus_get(id)->state != HW_RUNNING) splash_progress((id + 1) * 100 / BRINGUP_STEPS);
    }
    else if (display_fallback)
        draw_fallback_square(id);
}

static void idle_hook(void)
{
    static uint32_t last;
    uint32_t now = xTaskGetTickCount();
    if (now - last > pdMS_TO_TICKS(1000)) {
        last = now;
        wdog_service();
    }
}

/* ------------------------------------------------------------ steps */

static void step_cpu(void)
{
    int id = hwstatus_add("CPU / SoC");
    soc_info_init();
    ccm_log_summary();
    hwstatus_set(id, HW_OK, "%s, ARM %lu MHz, AHB %lu MHz", soc_name(),
                 (unsigned long)(ccm_arm_hz() / 1000000), (unsigned long)(ccm_ahb_hz() / 1000000));
}

static void step_memory(void)
{
    int id = hwstatus_add("Memory");
    /* Pattern test of 8 MB of heap through the cache. */
    size_t sz = 8u << 20;
    uint32_t *p = malloc(sz);
    if (!p) {
        hwstatus_set(id, HW_FAIL, "cannot allocate test buffer");
        return;
    }
    size_t n = sz / 4, bad = 0;
    for (size_t i = 0; i < n; i++) p[i] = (uint32_t)(i * 2654435761u) ^ 0xA5A5A5A5u;
    dcache_flush_range(p, sz);
    for (size_t i = 0; i < n; i++)
        if (p[i] != ((uint32_t)(i * 2654435761u) ^ 0xA5A5A5A5u)) bad++;
    free(p);
    uint64_t mb = g_bootinfo.mem_size ? g_bootinfo.mem_size >> 20 : DRAM_SIZE >> 20;
    if (bad)
        hwstatus_set(id, HW_FAIL, "%u errors in 8 MB pattern test!", (unsigned)bad);
    else
        hwstatus_set(id, HW_OK, "%llu MB, %lu MB free, test passed",
                     (unsigned long long)mb, (unsigned long)((heap_total() - heap_used()) >> 20));
}

static void step_timers(void)
{
    int id = hwstatus_add("IRQs & timers");
    /* Busy-wait (not vTaskDelay) so a dead scheduler tick is reported
     * instead of hanging the boot here. */
    TickType_t t0 = xTaskGetTickCount();
    uint64_t u0 = uptime_us();
    while (uptime_us() - u0 < 100000)
        ;
    TickType_t dt = xTaskGetTickCount() - t0;
    LOGI("100 ms busy wait: %lu ticks (time source: %s)", (unsigned long)dt, time_source_name());
    if (dt == 0) {
        hwstatus_set(id, HW_FAIL, "scheduler tick NOT running (%s)", time_source_name());
        return;
    }
    bool ok = dt >= 90 && dt <= 110;
    hwstatus_set(id, ok ? HW_OK : HW_WARN, "GIC %u IRQs, %lu Hz tick, %s timer",
                 gic_num_irqs(), (unsigned long)dt * 10,
                 time_source() == TS_GPT ? "GPT" : time_source() == TS_GLOBAL ? "global" : "no");
}

static void step_pinmux(void)
{
    int id = hwstatus_add("Pin mux");
    pinmux_apply_all();
    hwstatus_set(id, HW_OK, "%u groups from stock device tree", clarahd_pin_group_count);
}

static bool mbr_ok(void)
{
    static uint8_t b[512] __attribute__((aligned(4)));
    if (sd_read(&sd, 0, 1, b) < 0)
        return false;                                   /* last_err says why */
    if (b[510] == 0x55 && b[511] == 0xAA)
        return true;
    ksnprintf(sd_host.last_err, sizeof(sd_host.last_err), "read OK but no MBR (%02x%02x)", b[510], b[511]);
    LOGE("sector 0 has no partition table: %s", sd_host.last_err);
    return false;
}

static void step_sd(void)
{
    int id = hwstatus_add("SD card");
    LOGI("early SD log: %s; handing the controller to the SD driver", earlylog_state());
    earlylog_stop();
    klog_set_line_hook(NULL);
#ifdef GLYPHEX_QEMU
    /* QEMU's sabrelite attaches -device sd-card to the 4th controller. */
    const char *name = "usdhc4"; uintptr_t base = 0x0219C000u; int idx = 4;
#else
    const char *name = "usdhc2"; uintptr_t base = USDHC2_BASE; int idx = 2;
#endif
    char tried[72] = "";
    bool ok = false;

    /* 1. The card exactly as U-Boot left it (it just loaded us from it). */
    usdhc_attach(&sd_host, name, base, idx);
    if (sd_attach_inherited(&sd, &sd_host) == 0) {      /* checks the MBR itself */
        ok = true;
    } else {
        ksnprintf(tried, sizeof(tried), "uboot:%s", sd_host.last_err[0] ? sd_host.last_err : "no MBR");
        LOGW("boot loader setup unusable (%s); initialising the card ourselves", tried);
    }

    /* 2. Full initialisation, progressively slower / narrower. */
    static const struct { uint32_t hz; int width; } modes[] = {
        { 25000000, 4 }, { 12500000, 4 }, { 6000000, 1 },
    };
    for (unsigned m = 0; !ok && m < ARRAY_SIZE(modes); m++) {
        LOGI("SD init attempt %u: %lu Hz, %d-bit", m + 1, (unsigned long)modes[m].hz, modes[m].width);
        sd_host.last_err[0] = '\0';
        if (usdhc_init(&sd_host, name, base, idx) == 0 &&
            sd_init(&sd, &sd_host, modes[m].hz, modes[m].width) == 0 && mbr_ok()) {
            ok = true;
            break;
        }
        LOGE("SD init attempt %u failed: %s", m + 1, sd_host.last_err);
        usdhc_log_regs(&sd_host);
        size_t l = strlen(tried);
        ksnprintf(tried + l, sizeof(tried) - l, "%s%s", l ? "; " : "", sd_host.last_err);
    }
    if (!ok) {
        hwstatus_set(id, HW_FAIL, "%s", tried[0] ? tried : "card did not initialise");
        return;
    }
    disk = blockdev_register_disk("mmcblk0", sd.sectors, sd_bd_read, sd_bd_write, &sd);
    int parts = block_scan_mbr(disk);
    rootpart = blockdev_find("mmcblk0p1");
    if (sd.inherited)
        hwstatus_set(id, rootpart ? HW_OK : HW_WARN, "%llu MB, %d-bit %lu MHz, %d partition(s), U-Boot setup",
                     (unsigned long long)(sd.sectors / 2048),
                     sd_host.bus_width, (unsigned long)(sd_host.clock_hz / 1000000), parts < 0 ? 0 : parts);
    else
        hwstatus_set(id, rootpart ? HW_OK : HW_WARN, "%s %llu MB, %d part., %d-bit %lu MHz",
                     sd.product, (unsigned long long)(sd.sectors / 2048), parts < 0 ? 0 : parts,
                     sd_host.bus_width, (unsigned long)(sd_host.clock_hz / 1000000));
}

static char boot_log_path[64];

static void open_boot_log(void)
{
    /* Boot counter */
    char buf[32];
    ssize_t n = vfs_read_file("/var/lib/glyphex/bootcount", buf, sizeof(buf) - 1);
    boot_number = n > 0 ? (unsigned)strtoul((buf[n] = 0, buf), NULL, 10) + 1 : 1;
    vfs_mkdir_p("/var/lib/glyphex", 0755);
    int l = ksnprintf(buf, sizeof(buf), "%u\n", boot_number);
    vfs_write_file("/var/lib/glyphex/bootcount", buf, (size_t)l, false);

    vfs_mkdir_p("/var/log", 0755);
    char path[64];
    ksnprintf(path, sizeof(path), "/var/log/boot-%04u.log", boot_number);
    vfs_unlink(path);
    ksnprintf(boot_log_path, sizeof(boot_log_path), "%s", path);
    if (klog_attach_file(path) == 0) {
        vfs_unlink("/var/log/latest.log");
        vfs_symlink(path + strlen("/var/log/"), "/var/log/latest.log");
        klog_start_flusher();
    }
    /* Old logs: Settings > Storage (logs.max_mb, logs.max_boots), storage.c.
     * Applied once the settings are loaded (storage_retention in main). */
    storage_set_current_log(boot_log_path, boot_number);
    LOGI("this is boot number %u", boot_number);
}

/*
 * First boot after flashing: the image's root partition is small (so it can
 * be written quickly); grow the partition and the ext2 filesystem to fill
 * the card. Runs before the mount, so nothing has the filesystem open.
 * Also finishes a grow that a power cut interrupted.
 */
static void grow_rootfs(void)
{
    if (!disk || !rootpart || disk->sectors == 0xFFFFFFFFu) {
        LOGI("root grow: card size unknown, skipped");
        return;
    }
    uint64_t end = disk->sectors & ~7ull;                     /* 4 KB aligned */
    uint64_t want = end > rootpart->offset ? end - rootpart->offset : 0;
    if (want > 0xFFFFFFF0ull) want = 0xFFFFFFF0ull & ~7ull;
    if (want > rootpart->sectors + 131072) {                  /* > 64 MB unused */
        LOGI("root grow: card has %llu MB, root partition %llu MB: growing the partition",
             (unsigned long long)(disk->sectors / 2048), (unsigned long long)(rootpart->sectors / 2048));
        int r = block_grow_partition(rootpart, want);
        if (r < 0) {
            LOGW("root grow: partition not grown (%d)", r);
            return;
        }
    }
    uint64_t t0 = uptime_us(), oldb = 0, newb = 0;
    int r = ext2_grow(rootpart, &oldb, &newb);
    if (r > 0)
        LOGI("root grow: filesystem grown from %llu to %llu MB in %lu ms",
             (unsigned long long)(oldb >> 8), (unsigned long long)(newb >> 8),
             (unsigned long)((uptime_us() - t0) / 1000));
    else if (r < 0)
        LOGW("root grow: filesystem not grown (%d); it stays usable at its old size", r);
}

static void step_rootfs(void)
{
    int id = hwstatus_add("Root filesystem");
    if (!rootpart) {
        hwstatus_set(id, HW_FAIL, "no partition 1 on the SD card");
        return;
    }
    grow_rootfs();
    int r = ext2_open_fs(rootpart, true, &rootfs);
    if (r < 0) {
        hwstatus_set(id, HW_FAIL, "ext2 mount failed (%d)", r);
        return;
    }
    vfs_mount("/", "/dev/mmcblk0p1", &ext2_ops, rootfs, ext2_is_readonly(rootfs));
    vfs_mount("/proc", "proc", &procfs_ops, NULL, true);
    root_ok = true;
    open_boot_log();

    config_load(CONFIG_PATH);
    config_log();
    klog_console_enable(config_get_bool("console.uart", true));
    panic_log_prepare(rootfs, rootpart, boot_number);
    safe_mode = panic_safe_mode();
    if (safe_mode)
        LOGW("SAFE MODE: %d crashes in a row while starting. Wi-Fi stays off and the boot menu waits "
             "(logs: Connect to computer)", panic_crash_streak());

    struct vfs_statfs sf;
    vfs_statfs("/", &sf);
    hwstatus_set(id, ext2_is_readonly(rootfs) ? HW_WARN : HW_OK, "ext2 %s, %llu/%llu MB free, boot #%u",
                 ext2_is_readonly(rootfs) ? "READ-ONLY" : "rw",
                 (unsigned long long)(sf.blocks_free * sf.block_size >> 20),
                 (unsigned long long)(sf.blocks * sf.block_size >> 20), boot_number);
}

static void step_hwconfig(void)
{
    int id = hwstatus_add("Board config");
    if (!disk) { hwstatus_set(id, HW_SKIP, "no SD card"); return; }
    uint8_t *b = malloc(512);
    if (!b || block_read(disk, HWCONFIG_SECTOR, 1, b) < 0) {
        free(b);
        hwstatus_set(id, HW_FAIL, "cannot read sector %d", HWCONFIG_SECTOR);
        return;
    }
    if (memcmp(b, "HW CONFIG ", 10)) {
        hwstatus_set(id, HW_WARN, "no NTX HW CONFIG block (stock boot area missing?)");
        free(b);
        return;
    }
    char ver[6];
    memcpy(ver, b + 10, 5);
    ver[5] = 0;
    klog_hexdump(KLOG_INFO, LOG_TAG, "NTX HW CONFIG (sector 1024)", b, 112);
    hwstatus_set(id, HW_OK, "NTX HW CONFIG %s present", ver);
    free(b);
}

static void step_i2c(void)
{
    int id = hwstatus_add("I2C buses");
    int total = 0;
    for (int bus = 1; bus <= 3; bus++) {
        i2c_init(bus, 100000);
        i2c_nfound[bus - 1] = i2c_scan(bus, i2c_found[bus - 1], 16);
        if (i2c_nfound[bus - 1] > 0) total += i2c_nfound[bus - 1];
    }
    /* Identify the board variant from what answered. */
    LOGI("board variant: touch %s, EPD PMIC %s, main PMIC %s, front light %s",
         i2c_has(2, 0x24) ? "Cypress TT21000 @0x24" : i2c_has(2, 0x38) ? "FocalTech @0x38" : "not found",
         i2c_has(2, 0x68) ? "TPS65185 @0x68" : i2c_has(2, 0x62) ? "SY7636A @0x62"
                          : "asleep (normal: woken and probed in the E-Ink power step)",
         i2c_has(3, 0x32) ? "RC5T619 @0x32" : "not found",
         i2c_has(1, 0x36) ? "LM3630A @0x36" : "not found");
    hwstatus_set(id, total ? HW_OK : HW_FAIL, "i2c1: %d, i2c2: %d, i2c3: %d device(s)",
                 i2c_nfound[0], i2c_nfound[1], i2c_nfound[2]);
}

static void step_pmic(void)
{
    int id = hwstatus_add("Power PMIC");
    int r = rc5t619_init();
    powermon_init();                     /* battery + power logging from here on */
    if (r < 0) {
        hwstatus_set(id, HW_FAIL, "PMIC not responding");
        return;
    }
    struct battery_info bi;
    if (rc5t619_read_battery(&bi) == 0)
        hwstatus_set(id, HW_OK, "battery %d%% %d mV, %s%s", bi.percent, bi.voltage_mv,
                     rc5t619_charge_state_name(bi.chgstate), bi.usb_power ? ", USB" : "");
    else
        hwstatus_set(id, HW_WARN, "PMIC ok, fuel gauge unreadable");
}

static void step_epd_pmic(void)
{
    int id = hwstatus_add("E-Ink power");
    if (tps65185_init() < 0) {
        hwstatus_set(id, HW_FAIL, "TPS65185 not responding");
        return;
    }
    int t = 0;
    tps65185_read_temp(&t);
    hwstatus_set(id, HW_OK, "TPS65185, VCOM %d mV, panel %d C", tps65185_vcom_mv(), t);
}

static void step_waveform(void)
{
    int id = hwstatus_add("Waveform");
    bool from_sd = disk && waveform_load(disk, WAVEFORM_SECTOR) == 0;
    if (!from_sd) {
        LOGW("waveform not readable from the SD card; trying U-Boot's copy in RAM");
        if (waveform_load_builtin() < 0) {
            hwstatus_set(id, HW_FAIL, "not on SD card and no copy from U-Boot");
            return;
        }
    }
    const struct waveform_info *w = waveform_info();
    hwstatus_set(id, from_sd ? HW_OK : HW_WARN, "%s: %lu KB, %lu modes, %u temps",
                 from_sd ? "SD card" : "U-Boot copy", (unsigned long)(w->file_size / 1024),
                 (unsigned long)w->mode_count, w->trt_entries);
}

static enum fb_rotation rotation_from_config(void)
{
    const char *r = config_get("display.rotation", "cw");
    if (!strcasecmp(r, "ccw")) return FB_ROT_CCW;
    if (!strcasecmp(r, "0")) return FB_ROT_0;
    if (!strcasecmp(r, "180")) return FB_ROT_180;
    return FB_ROT_CW;
}

static void step_display(void)
{
    int id = hwstatus_add("Display");
    if (fb_init(rotation_from_config()) < 0) {
        hwstatus_set(id, HW_FAIL, "no memory for framebuffer");
        return;
    }
    if (epdc_init() < 0) {
        hwstatus_set(id, HW_FAIL, "EPDC init failed");
        return;
    }
    /* The picture of the last session is still on the panel; only when it is not
     * known which one, the panel is cleared (it flashes once). */
    if (!(root_ok && panel_state_restore()) && epdc_clear_init() < 0) {
        hwstatus_set(id, HW_FAIL, "INIT refresh did not complete");
        return;
    }
    fb_set_calm(true);                   /* until the first screen is in use (session_loop) */
    boot_details = config_get_bool("debug.boot_details", false);
    uint32_t v = epdc_version();
    if (boot_details) bootscreen_draw_all(); else splash_draw();
    if (fb_flush(WF_GL16, false) < 0) {
        LOGE("drawing the boot screen failed; falling back to status squares");
        display_fallback = true;
        hwstatus_set(id, HW_WARN, "EPDC v%lu.%lu: text path failed, showing status squares",
                     (unsigned long)(v >> 24), (unsigned long)((v >> 16) & 0xFF));
        for (int i = 0; i < hwstatus_count(); i++)
            draw_fallback_square(i);
        return;
    }
    display_ok = true;
    fb_load_policy_config();
    fb_start_display_task();             /* later refreshes are asynchronous */
    const struct waveform_info *wf = waveform_info();
    hwstatus_set(id, HW_OK, "EPDC v%lu.%lu, %lu waveform modes OK", (unsigned long)(v >> 24),
                 (unsigned long)((v >> 16) & 0xFF), (unsigned long)wf->mode_count);
}

static void step_touch(void)
{
    int id = hwstatus_add("Touchscreen");
    struct touch_calibration cal;
    touch_get_calibration(&cal);
    cal.swap_xy = config_get_bool("touch.swap_xy", cal.swap_xy);
    cal.invert_x = config_get_bool("touch.invert_x", cal.invert_x);
    cal.invert_y = config_get_bool("touch.invert_y", cal.invert_y);
    touch_set_calibration(&cal);
    if (touch_init() < 0) {
        hwstatus_set(id, HW_FAIL, "Cypress controller not responding");
        return;
    }
    const struct touch_info *ti = touch_info();
    hwstatus_set(id, HW_OK, "Cypress %04x:%04x, %ux%u, %u touches", ti->vendor, ti->product,
                 ti->res_x, ti->res_y, ti->max_touches);
}

static void step_frontlight(void)
{
    int id = hwstatus_add("Front light");
    if (frontlight_init() < 0) {
        hwstatus_set(id, HW_FAIL, "LM3630A not responding");
        return;
    }
    /* Factory brightness/colour calibration, as used by the stock kernel. */
    uint8_t *fw = disk ? malloc(NTXFW_SECTORS * 512) : NULL;
    if (fw && block_read(disk, NTXFW_SECTOR, NTXFW_SECTORS, fw) == 0)
        fl_curve_load(fw, NTXFW_SECTORS * 512);
    else
        LOGW("cannot read the NTX firmware blob (sector %d): built-in brightness model", NTXFW_SECTOR);
    free(fw);
    /* No visible self test at every boot any more (the light flashed warm,
     * then cold): it is a button on the hardware status screen now. */
    hwstatus_set(id, HW_OK, "LM3630A warm+cold, %s, off",
                 fl_curve_loaded() ? "stock calibration" : "built-in curve");
}

static void step_buttons(void)
{
    int id = hwstatus_add("Buttons & cover");
    buttons_init();
    hwstatus_set(id, HW_OK, "power key %s, cover %s", power_button_pressed() ? "down" : "up",
                 cover_closed() ? "closed" : "open");
}

static void step_led(void)
{
    int id = hwstatus_add("LED");
    bool screen = display_ok || display_fallback;
    int code = root_ok ? (screen ? 2 : 4) : (screen ? 3 : 5);
    led_set_blinks(code);
    /* Errors always blink; the "all fine" heartbeat can be turned off. */
    if (code != 2 || config_get_bool("led.heartbeat", true)) {
        led_heartbeat_start();
        hwstatus_set(id, HW_OK, "heartbeat: %d blinks every 3 s", code);
    } else {
        led_set(false);
        hwstatus_set(id, HW_OK, "off (led.heartbeat = 0)");
    }
}

static void step_usb(void)
{
    int id = hwstatus_add("USB");
    struct usb_info ui;
    if (usb_probe(&ui) < 0) {
        hwstatus_set(id, HW_FAIL, "controller not responding");
        return;
    }
    hwstatus_set(id, HW_OK, "OTG1 rev %lu, VBUS %s",
                 (unsigned long)((ui.id >> 16) & 0xFF), ui.vbus_valid ? "present" : "absent");
}

static void step_wifi(void)
{
    int id = hwstatus_add("Wi-Fi");
    if (safe_mode) { hwstatus_set(id, HW_WARN, "not started (safe mode)"); return; }
    struct sdio_info si;
    if (wifi_probe(&si) < 0) {
        hwstatus_set(id, HW_FAIL, "no SDIO response");
        return;
    }
    hwstatus_set(id, si.vendor == 0x024C ? HW_OK : HW_WARN, "SDIO %04x:%04x%s, powered off",
                 si.vendor, si.device, si.vendor == 0x024C ? " Realtek" : "");
}

static void step_temps(void)
{
    int id = hwstatus_add("Temperatures");
    int cpu_mc = 0, panel = 0;
    bool cpu_ok = tempmon_read_mc(&cpu_mc) == 0;
    bool panel_ok = tps65185_read_temp(&panel) == 0;
    if (panel_ok) epdc_set_temperature(panel);
    char cpu[24] = "n/a", pan[16] = "n/a";
    if (cpu_ok) ksnprintf(cpu, sizeof(cpu), "%d.%d C", cpu_mc / 1000, abs(cpu_mc % 1000) / 100);
    if (panel_ok) ksnprintf(pan, sizeof(pan), "%d C", panel);
    hwstatus_set(id, (cpu_ok || panel_ok) ? HW_OK : HW_WARN, "CPU %s, panel %s", cpu, pan);
}

static void step_rtc(void)
{
    int id = hwstatus_add("Clock (RTC)");
    struct ktm t;
    if (rc5t619_rtc_read(&t) == 0) {
        hwstatus_set(id, HW_OK, "%04d-%02d-%02d %02d:%02d:%02d UTC", t.year, t.mon, t.mday, t.hour, t.min, t.sec);
    } else {
        hwstatus_set(id, HW_WARN, "RTC not set (time unknown)");
    }
}

static void step_watchdog(void)
{
    int id = hwstatus_add("Watchdog");
    const struct soc_info *si = soc_info();
    sched_set_idle_hook(idle_hook);
    hwstatus_set(id, HW_OK, "%s, last reset: %s", si->wdog_enabled ? "enabled, serviced" : "off",
                 (si->reset_status & 0x10) ? "watchdog" : (si->reset_status & 1) ? "power-on" : "other");
}

/* ------------------------------------------------------------ shutdown */

static void stop_everything(void)
{
    if (runtime_active()) {
        LOGI("stopping the running packages");
        runtime_stop_all(4000);
    }
}

#define BATTERY_EMPTY "battery empty"
void system_shutdown(const char *why) __attribute__((noreturn));
void system_shutdown(const char *why)
{
    LOGI("shutdown requested (%s)", why);
    stop_everything();
    notify_flush(true);
    frontlight_off();
    powermon_shutdown();
    fb_set_calm(false);
    if (display_ok) {
        /* Last image: one full GC16 refresh (leaves every pixel settled and
         * DC-balanced), then wait until the panel is idle before cutting power. */
        if (!strcmp(why, BATTERY_EMPTY))
            ui_message("Battery empty", "The reader switched itself off.", "Connect the charger, then press the power button.");
        else if (screens_draw("off", "Powered off")) fb_refresh_sync(FB_FULL);      /* 0.11: the user's own */
        else ui_message("Powered off", "GlyphexOS has shut down.", "Press the power button to start.");
        if (!fb_wait_idle(10000))
            LOGW("display still busy after 10 s");
        else if (root_ok) panel_state_save();
    }
    epdc_power_off_idle();
    tps65185_sleep();
    rc5t619_prepare_power_off();
    pm_note_poweroff();                 /* the next boot can tell if the power really went off */
    LOGI("unmounting root filesystem");
    klog_detach_file();
    if (root_ok && vfs_umount("/") < 0)
        vfs_sync_all();
    uart_flush();
    rc5t619_power_off();
    /* Still running: the PMIC did not cut the power. Never leave the device
     * dead with "Press the power button to start" on screen: a press now
     * restarts it (the next boot logs that the power-off failed). */
    for (;;) {
        msleep(50);
        if (power_button_pressed()) soc_reboot();
    }
}

void system_restart(void) __attribute__((noreturn));
void system_restart(void)
{
    LOGI("restart requested");
    stop_everything();
    notify_flush(true);
    frontlight_off();
    powermon_shutdown();
    fb_set_calm(false);
    if (display_ok) {
        if (screens_draw("restart", "Restarting")) fb_refresh_sync(FB_FULL);
        else ui_message("Restarting", "GlyphexOS is restarting.", NULL);
        if (fb_wait_idle(10000) && root_ok) panel_state_save();
    }
    epdc_power_off_idle();
    klog_detach_file();
    if (root_ok && vfs_umount("/") < 0)
        vfs_sync_all();
    uart_flush();
    soc_reboot();
}

/* ------------------------------------------------------------ session */

/* Settings actions arrive from package tasks; the init task carries them out. */
#define PENDING_TOUCH   0x1
#define PENDING_OFF     0x2
#define PENDING_RESTART 0x4
#define PENDING_UPDATE  0x8
static volatile unsigned pending;
static volatile bool language_changed;
static bool setup_again;
static void hook_boot_menu(void) { session_request_boot_menu(); }
static void hook_touch(void) { pending |= PENDING_TOUCH; }
static void hook_off(void) { pending |= PENDING_OFF; }
static void hook_restart(void) { pending |= PENDING_RESTART; }
static void hook_update(void) { pending |= PENDING_UPDATE; }

static void periodic_status(void);

/* Power button held 2 s: tell the user what releasing / holding on does.
 * From here on the device powers off or restarts, so the screen belongs to
 * the system: apps may no longer draw (0.6.0: an app redrawing its clock,
 * keyboard or page painted over the banner at once). */
static void power_hold_banner(void)
{
    runtime_set_system_ui(true);
    vTaskDelay(pdMS_TO_TICKS(30));                 /* let a drawing call in progress finish */
    int w = fb_width();
    fb_fill_rect(0, 0, w, 116, GRAY_BLACK);
    fb_fill_rect(0, 116, w, 4, GRAY_WHITE);
    const struct pfont *f = gfx_font("sans", 32, true), *g = gfx_font("sans", 24, false);
    const char *a = "Release to power off", *b = "Keep holding 5 seconds to restart";
    gfx_text((w - gfx_text_width(f, a)) / 2, 18, f, a, GRAY_WHITE);
    gfx_text((w - gfx_text_width(g, b)) / 2, 66, g, b, GRAY_WHITE);
    fb_refresh_sync(FB_TEXT);
    LOGI("power button held: showing the power-off banner (apps may not draw now)");
}

static uint32_t ignore_power_until;     /* the press that woke us must not send us back to sleep */
/* The current power-button press started while the device was asleep. Such a
 * press only wakes it, however long it is held: people hold the button to
 * wake a sleeping reader, and 0.5.0 powered it off instead (released between
 * 2 and 7 s). The 7 s restart and the PMIC's 10 s emergency off still work. */
static bool press_from_sleep;

/* The power button events every input loop must honour. */
static bool power_event(const struct input_event *ev)
{
    bool asleep = runtime_active() && session_sleeping();
    if (ev->type == EV_POWER_HOLD) {
        if (asleep || press_from_sleep || (int32_t)(ignore_power_until - uptime_ms()) > 0) {
            if (!press_from_sleep) LOGI("power button held while asleep: waking up (not powering off)");
            press_from_sleep = true;
            if (asleep) session_wake();
            return true;
        }
        power_hold_banner();
        return true;
    }
    if (ev->type == EV_POWER_LONG) {
        if (press_from_sleep) {
            press_from_sleep = false;
            LOGI("power button released: the press began asleep, so no power-off");
            return true;
        }
        system_shutdown("power button held");
    }
    if (ev->type == EV_POWER_RESTART) {
        press_from_sleep = false;
        LOGI("restart requested (power button held 7 s)");
        system_restart();
    }
    if (ev->type == EV_POWER_SHORT && press_from_sleep) {
        press_from_sleep = false;           /* the press that woke us: consumed */
        return true;
    }
    return false;
}

/* ------------------------------------------------------------ USB: sharing the card with a computer */

bool usbms_share_requested(void);
void usbms_set_medium(bool present);
bool usbms_ejected(void);
static bool restart_home_directly;
static bool skip_menu_once;             /* after the first-start setup */

static void usb_screen(const char *title, const char *line1, const char *line2)
{
    int w = fb_width(), h = fb_height();
    fb_clear(GRAY_WHITE);
    const struct pfont *big = gfx_font("sans", 48, true), *mid = gfx_font("sans", 32, false);
    int y = h / 2 - 160;
    gfx_text((w - gfx_text_width(big, title)) / 2, y, big, title, GRAY_BLACK);
    if (line1) gfx_text((w - gfx_text_width(mid, line1)) / 2, y + 110, mid, line1, GRAY_BLACK);
    if (line2) gfx_text((w - gfx_text_width(mid, line2)) / 2, y + 170, mid, line2, 0x55);
    fb_refresh_sync(FB_FULL);
}

/* "Connect to your computer?" - drawn by the system so it works in any app.
 * Returns true for Connect. */
static bool usb_ask(void)
{
    runtime_set_system_ui(true);
    int w = fb_width(), h = fb_height();
    int bw = 360, bh = 110, by = h / 2 + 120;
    struct button no = { { w / 2 - bw - 30, by, bw, bh }, "Charge only" };
    struct button yes = { { w / 2 + 30, by, bw, bh }, "Connect" };
    fb_fill_rect(60, h / 2 - 260, w - 120, 560, GRAY_BLACK);
    fb_fill_rect(64, h / 2 - 256, w - 128, 552, GRAY_WHITE);
    const struct pfont *big = gfx_font("sans", 40, true), *mid = gfx_font("sans", 28, false);
    const char *t = "Computer detected";
    gfx_text((w - gfx_text_width(big, t)) / 2, h / 2 - 210, big, t, GRAY_BLACK);
    const char *l1 = "Connect to it to copy books and files?";
    const char *l2 = "You can keep reading while charging if you say no.";
    gfx_text((w - gfx_text_width(mid, l1)) / 2, h / 2 - 110, mid, l1, GRAY_BLACK);
    gfx_text((w - gfx_text_width(mid, l2)) / 2, h / 2 - 60, mid, l2, 0x55);
    const char *l3 = "(Settings > Computer connection can connect without asking.)";
    gfx_text((w - gfx_text_width(mid, l3)) / 2, h / 2 + 20, mid, l3, 0x55);
    ui_draw_button(&no, false);
    ui_draw_button(&yes, false);
    fb_refresh_sync(FB_TEXT);
    LOGI("USB: asking whether to connect to the computer");
    uint32_t t0 = uptime_ms();
    bool answer = false, answered = false;
    while (!answered && usbms_state() == USBC_HOST && uptime_ms() - t0 < 120000) {
        struct input_event ev;
        if (!input_wait(&ev, 200)) continue;
        if (ev.type == EV_TOUCH_UP || ev.type == EV_TOUCH_DOWN) {
            if (ui_hit(&yes.r, ev.x, ev.y, 20)) { answer = true; answered = true; ui_draw_button(&yes, true); }
            else if (ui_hit(&no.r, ev.x, ev.y, 20)) { answered = true; ui_draw_button(&no, true); }
            if (answered) fb_refresh_sync(FB_FAST);
        } else if (ev.type == EV_POWER_SHORT) answered = true;
    }
    LOGI("USB: %s", answer ? "user chose Connect" : answered ? "user chose charge only" : "no answer");
    runtime_set_system_ui(false);
    session_resume_top();
    return answer;
}

static int remount_root(void)
{
    int r = ext2_open_fs(rootpart, true, &rootfs);
    if (r < 0) { LOGE("USB: cannot mount the root file system again (%d)", r); return r; }
    vfs_mount("/", "/dev/mmcblk0p1", &ext2_ops, rootfs, ext2_is_readonly(rootfs));
    vfs_mount("/proc", "proc", &procfs_ops, NULL, true);
    if (boot_log_path[0]) klog_attach_file(boot_log_path);
    return 0;
}

/* Give the card to the computer until it is ejected or the cable is pulled.
 * from_menu: the boot menu asked (logs, safe mode): back to it afterwards. */
static void usb_share(bool from_menu)
{
    LOGI("USB: sharing the card%s: stopping packages and releasing the file system", from_menu ? " (boot menu)" : "");
    runtime_stop_all(5000);
    if (from_menu)
        usb_screen("Connected to your computer", "The logs are in var/log on the card.", "Eject the drive on the computer when done.");
    else
        usb_screen("Connected to your computer", "Copy books into home/reader/Books.", "Eject the drive on the computer when done.");
    wifi_suspend();
    klog_sync();
    klog_detach_file();
    vfs_sync_all();
    vfs_umount("/proc");
    vfs_umount("/");
    usbms_set_medium(true);
    uint32_t last = uptime_ms();
    while (!usbms_ejected()) {
        struct input_event ev;
        input_wait(&ev, 500);
        if (ev.type == EV_POWER_LONG || ev.type == EV_POWER_RESTART) break;   /* give the card back first */
        if (uptime_ms() - last > 300000) { last = uptime_ms(); LOGI("USB: still shared"); }
    }
    usbms_set_medium(false);
    usb_screen("Updating your library", "One moment…", NULL);
    if (remount_root() == 0) {
        LOGI("USB: file system back after the computer was done");
        config_load(CONFIG_PATH);
        packages_scan();
        books_scan();
    }
    wifi_resume();
    if (!from_menu) restart_home_directly = true;
}

static void usb_share_session(void) { usb_share(false); }

/* The boot menu's "Connect to computer" (userspace/ui/bootmenu.c). */
int system_usb_state(void) { usbms_poll(); return (int)usbms_state(); }
void system_usb_share(void)
{
    if (usbms_state() != USBC_HOST || usbms_share() < 0) return;
    usb_share(true);
}

static void usb_check(void)
{
    static bool asked;
    usbms_poll();
    enum usb_conn c = usbms_state();
    if (c == USBC_NONE || c == USBC_POWER) asked = false;
    if (c == USBC_HOST && !asked && !usbms_share_requested() && config_get_bool("usb.ask", true)) {
        asked = true;
        if (usb_ask()) usbms_share();
        else usbms_decline();
    }
}


/* ------------------------------------------------------------ alarms (gx.alarm, alarms.c) */

/* An alarm rings: a screen of the system (it works whatever app is open),
 * the front light and the LED flash, Snooze or Dismiss. The power button
 * snoozes, so a half-awake press never loses the alarm. Unanswered for
 * 10 minutes, it snoozes once by itself and leaves a notification. */
static void alarm_ring(const struct alarm *a)
{
    if (session_sleeping()) session_wake();
    runtime_set_system_ui(true);
    vTaskDelay(pdMS_TO_TICKS(30));
    uint8_t warm0 = 0, cold0 = 0;
    frontlight_get(&warm0, &cold0);
    int w = fb_width(), h = fb_height();
    int bw = 420, bh = 140, by = h - 360;
    int snooze = a->snooze_min ? a->snooze_min : 10;
    char sl[32];
    ksnprintf(sl, sizeof(sl), "Snooze %d min", snooze);
    struct button sn = { { w / 2 - bw - 24, by, bw, bh }, sl };
    struct button dis = { { w / 2 + 24, by, bw, bh }, "Dismiss" };
    fb_clear(GRAY_WHITE);
    const struct pfont *huge = gfx_font("sans", 64, true), *big = gfx_font("sans", 48, true),
                       *mid = gfx_font("sans", 32, false);
    struct ktm tm;
    int64_t loc = time_wallclock_valid() ? tz_local((int64_t)time_wallclock()) : 0;
    unix_to_ktm((uint64_t)loc, &tm);
    char clock[16];
    if (settings_get_int("time.24h", 1)) ksnprintf(clock, sizeof(clock), "%02d:%02d", tm.hour, tm.min);
    else ksnprintf(clock, sizeof(clock), "%d:%02d %s", (tm.hour + 11) % 12 + 1, tm.min, tm.hour < 12 ? "AM" : "PM");
    /* a bell drawn with circles: readable from across the room */
    int cx = w / 2, cy = 330;
    fb_fill_circle(cx, cy, 120, GRAY_BLACK);
    fb_fill_rect(cx - 120, cy, 240, 110, GRAY_BLACK);
    fb_fill_rect(cx - 160, cy + 100, 320, 30, GRAY_BLACK);
    fb_fill_circle(cx, cy + 160, 30, GRAY_BLACK);
    fb_fill_circle(cx, cy - 130, 22, GRAY_BLACK);
    int ty = 620;
    gfx_text((w - gfx_text_width(huge, clock)) / 2, ty, huge, clock, GRAY_BLACK);
    gfx_text((w - gfx_text_width(big, a->title)) / 2, ty + 110, big, a->title, GRAY_BLACK);
    if (a->body[0]) gfx_text((w - gfx_text_width(mid, a->body)) / 2, ty + 190, mid, a->body, 0x55);
    ui_draw_button(&sn, false);
    ui_draw_button(&dis, true);
    fb_refresh_sync(FB_FULL);
    char nb[160];
    ksnprintf(nb, sizeof(nb), "%s%s%s", clock, a->body[0] ? " · " : "", a->body);
    LOGI("alarm %lu ringing: %s", (unsigned long)a->id, a->title);
    uint32_t t0 = uptime_ms(), flash = 0;
    bool lit = false, answered = false, snoozed = false;
    while (!answered && uptime_ms() - t0 < 600000) {
        uint32_t el = uptime_ms() - t0;
        uint32_t period = el < 120000 ? 700 : 2500;              /* insistent for 2 min, then calmer */
        if (uptime_ms() - flash >= period) {
            flash = uptime_ms();
            lit = !lit;
            if (a->light) { if (lit) frontlight_set_level(100, 50); else frontlight_set_level(5, 50); }
            led_set(lit);
        }
        struct input_event ev;
        if (!input_wait(&ev, 100)) continue;
        if (ev.type == EV_TOUCH_UP || ev.type == EV_TOUCH_DOWN) {
            if (ui_hit(&sn.r, ev.x, ev.y, 24)) { snoozed = answered = true; ui_draw_button(&sn, true); }
            else if (ui_hit(&dis.r, ev.x, ev.y, 24)) { answered = true; }
            if (answered) fb_refresh_sync(FB_FAST);
        } else if (ev.type == EV_POWER_SHORT) {
            snoozed = answered = true;
        }
    }
    led_set(false);
    frontlight_set(warm0, cold0);
    if (!answered) {
        snoozed = true;
        LOGW("alarm %lu not answered in 10 min: snoozed", (unsigned long)a->id);
        notify_post(a->owner, "Alarm", "Missed alarm", a->title, a->action[0] ? a->action : NULL);
    }
    if (snoozed) {
        alarm_snooze(a, snooze);
        LOGI("alarm %lu snoozed for %d min", (unsigned long)a->id, snooze);
    } else {
        LOGI("alarm %lu dismissed", (unsigned long)a->id);
    }
    runtime_set_system_ui(false);
    session_resume_top();
    (void)nb;
}

static void alarm_check(void)
{
    struct alarm a;
    if (alarms_take_due(&a)) alarm_ring(&a);
}

/* ------------------------------------------------------------ users: locks, switching, encryption */

static struct {
    volatile bool switch_req, lock_req, crypt_req, choose_req;
    char user[33];
    char secret[132];
    bool encrypt;
} upend;

void system_users_switch(const char *name) { ksnprintf(upend.user, sizeof(upend.user), "%s", name); upend.switch_req = true; }
void system_users_lock(void) { upend.lock_req = true; }
/* 0.11: the top bar's user button: "who is reading?" (any app may ask: the
 * lock screen itself guards every account) */
void system_users_choose(void) { upend.choose_req = true; }
void system_users_crypt(const char *name, const char *secret, bool on)
{
    ksnprintf(upend.user, sizeof(upend.user), "%s", name);
    ksnprintf(upend.secret, sizeof(upend.secret), "%s", secret ? secret : "");
    upend.encrypt = on;
    upend.crypt_req = true;
}

static uint32_t conv_last;
static void conv_progress(uint32_t done, uint32_t total, const char *what, void *ctx)
{
    const char *title = ctx;
    if (uptime_ms() - conv_last < 1500 && done + 1 < total) return;
    conv_last = uptime_ms();
    int w = fb_width(), h = fb_height();
    fb_clear(GRAY_WHITE);
    const struct pfont *big = gfx_font("sans", 48, true), *mid = gfx_font("sans", 32, false), *sm = gfx_font("sans", 24, false);
    int y = h / 2 - 260;
    gfx_text((w - gfx_text_width(big, title)) / 2, y, big, title, GRAY_BLACK);
    const char *l1 = "Every file is copied, checked and only then replaced.";
    const char *l2 = "Keep the reader charged. If it stops, it continues at the next unlock.";
    gfx_text((w - gfx_text_width(sm, l1)) / 2, y + 90, sm, l1, 0x55);
    gfx_text((w - gfx_text_width(sm, l2)) / 2, y + 130, sm, l2, 0x55);
    int bx = 80, bw = w - 160, by = y + 220;
    gfx_rrect(bx, by, bw, 60, 30, 4, GRAY_BLACK);
    int fill = total ? (int)((uint64_t)(bw - 16) * done / total) : 0;
    if (fill > 0) gfx_fill_rrect(bx + 8, by + 8, fill < 44 ? 44 : fill, 44, 22, GRAY_BLACK);
    char t[64];
    ksnprintf(t, sizeof(t), "%lu of %lu files", (unsigned long)done, (unsigned long)total);
    gfx_text((w - gfx_text_width(mid, t)) / 2, by + 90, mid, t, GRAY_BLACK);
    if (what) {
        char n[80];
        ksnprintf(n, sizeof(n), "%.70s", what);
        gfx_text((w - gfx_text_width(sm, n)) / 2, by + 150, sm, n, 0x55);
    }
    fb_refresh(FB_TEXT);
    runtime_keepalive();
}

/* Encrypt or decrypt a home with a progress screen; the packages are stopped. */
static int run_conversion(const char *name, const char *secret, bool encrypt)
{
    runtime_set_system_ui(true);
    conv_last = 0;
    char err[160] = "";
    const char *title = encrypt ? "Encrypting your home folder" : "Decrypting your home folder";
    conv_progress(0, 0, NULL, (void *)title);
    int r = encrypt ? users_encrypt_home(name, secret, conv_progress, (void *)title, err, sizeof(err))
                    : users_decrypt_home(name, secret, conv_progress, (void *)title, err, sizeof(err));
    if (r) {
        LOGE("%s %s: %s", encrypt ? "encrypting" : "decrypting", name, err);
        ui_message(encrypt ? "Encryption did not finish" : "Decryption did not finish", err, "Your files are safe. Tap or wait to continue.");
    } else {
        ui_message(encrypt ? "Your home folder is encrypted" : "Your home folder is not encrypted any more",
                   encrypt ? "Without your PIN or password its files cannot be read, on this reader or a computer."
                           : "Its files are stored as normal files again.", NULL);
    }
    vTaskDelay(pdMS_TO_TICKS(2500));
    runtime_set_system_ui(false);
    return r;
}

/* At start: the lock of the current user (or "who is reading?" when several
 * users have no lock). Returns false if the reader should power off. */
static bool lock_power_hook(const struct input_event *ev);
static void lock_tick(void);
static void lock_nap(void);
static bool boot_lock(void)
{
    struct user_info cur;
    bool have = users_get(gx_user(), &cur) == 0;
    bool ask = have && (cur.lock != ULOCK_NONE || cur.encrypted);
    if (!ask && users_count() > 1 && settings_get_int("users.ask_at_start", 1)) ask = true;
    if (!ask) return true;
    char who[33] = "", secret[132] = "";
    lockscreen_set_power_hook(lock_power_hook);
    int r;
    /* 0.12: the first lock screen sleeps like any other (cover, power button,
     * no touch); until 0.11 it ignored both and switched the reader off. */
    while ((r = lockscreen_run(have ? cur.name : NULL, true, true, who, sizeof(who), secret, sizeof(secret))) == LS_SLEEP)
        lock_nap();
    if (r != LS_UNLOCKED) { mbedtls_platform_zeroize(secret, sizeof(secret)); return false; }
    char err[96];
    if (strcmp(who, gx_user()) && users_activate(who, err, sizeof(err)) < 0) LOGE("cannot switch to %s: %s", who, err);
    struct user_info u;
    if (users_get(who, &u) == 0 && u.converting && secret[0]) {
        char st[16] = "";
        char sf[96];
        ksnprintf(sf, sizeof(sf), "/var/lib/glyphex/crypt-%s", who);
        vfs_read_file(sf, st, sizeof(st) - 1);
        LOGW("an unfinished %s of %s's home: continuing", st, who);
        run_conversion(who, secret, !strncmp(st, "encrypt", 7));
    }
    mbedtls_platform_zeroize(secret, sizeof(secret));
    return true;
}

/* The lock screen runs its own input loop (inside session_wake, or at the
 * start), so it must obey the same power-button rules as session_loop: the
 * release of the press that woke the reader from deep sleep only wakes it,
 * holding 7 s restarts. Without this, 0.9.0 went straight back to sleep after
 * every wake from a long sleep (the light flashed, nothing else happened). */
static bool lock_power_hook(const struct input_event *ev)
{
    if (power_event(ev)) return true;
    return ev->type == EV_POWER_SHORT && (int32_t)(ignore_power_until - uptime_ms()) > 0;
}

/* While the lock screen waits for a PIN the reader is awake: the check for
 * updates that belongs to waking up runs now (it used to wait behind the lock
 * and then found Wi-Fi "not connected yet"), and background apps fetch
 * messages, so what is new is there when the reader is unlocked. */
static void lock_tick(void)
{
    update_tick();
    notify_flush(false);
}

/* Waking: the lock screen when the user has a lock and Settings ask for it. */
static bool wake_guard(uint32_t slept_s)
{
    struct user_info cur;
    if (users_get(gx_user(), &cur) < 0 || cur.lock == ULOCK_NONE) return true;
    if (!settings_get_int("lock.on_wake", 1)) return true;
    int after = settings_get_int("lock.after_min", 0);
    if (slept_s < (uint32_t)after * 60u) { LOGI("asleep %lu s: no lock (lock after %d min)", (unsigned long)slept_s, after); return true; }
    runtime_set_system_ui(true);
    char who[33] = "";
    session_lock_shown(true);
    update_on_wake();
    int r = lockscreen_run(cur.name, false, true, who, sizeof(who), NULL, 0);
    session_lock_shown(false);
    runtime_set_system_ui(false);
    if (r != LS_UNLOCKED) { update_before_sleep(); return false; }
    if (strcmp(who, cur.name)) { upend.switch_req = true; ksnprintf(upend.user, sizeof(upend.user), "%s", who); }
    return true;
}

/* The session stops for a user change: true when the home manager must restart. */
static bool handle_user_requests(void)
{
    if (upend.choose_req) {
        upend.choose_req = false;
        runtime_set_system_ui(true);
        char who[33] = "";
        int r = lockscreen_choose(who, sizeof(who));
        runtime_set_system_ui(false);
        LOGI("user chooser: %s%s", r == LS_UNLOCKED ? "chose " : r == LS_CANCEL ? "cancelled" : "closed", r == LS_UNLOCKED ? who : "");
        if (r == LS_UNLOCKED && who[0] && strcmp(who, gx_user())) {
            upend.switch_req = true;
            ksnprintf(upend.user, sizeof(upend.user), "%s", who);
        } else session_resume_top();
    }
    if (upend.lock_req) {
        upend.lock_req = false;
        struct user_info cur;
        if (users_get(gx_user(), &cur) == 0 && cur.lock != ULOCK_NONE) {
            runtime_set_system_ui(true);
            char who[33] = "";
            int r;
            while ((r = lockscreen_run(cur.name, false, true, who, sizeof(who), NULL, 0)) != LS_UNLOCKED)
                if (r == LS_SLEEP) lock_nap();
            runtime_set_system_ui(false);
            if (strcmp(who, cur.name)) { upend.switch_req = true; ksnprintf(upend.user, sizeof(upend.user), "%s", who); }
            else session_resume_top();
        }
    }
    if (upend.switch_req) {
        upend.switch_req = false;
        char target[33];
        ksnprintf(target, sizeof(target), "%s", upend.user);
        struct user_info u;
        if (users_get(target, &u) < 0 || !strcmp(target, gx_user())) return false;
        LOGI("switching to user %s", target);
        runtime_stop_all(5000);
        if (!users_is_unlocked(target) || u.encrypted) {
            char who[33] = "";
            if (!users_is_unlocked(target)) {
                int r;
                while ((r = lockscreen_run(target, false, true, who, sizeof(who), NULL, 0)) == LS_SLEEP) lock_nap();
                if (r != LS_UNLOCKED) return true;
                ksnprintf(target, sizeof(target), "%s", who);
            }
        }
        char err[96];
        if (users_activate(target, err, sizeof(err)) < 0) { LOGE("switch to %s failed: %s", target, err); ui_message("Could not switch", err, NULL); }
        packages_scan();
        reading_init();
        books_scan();
        return true;
    }
    if (upend.crypt_req) {
        upend.crypt_req = false;
        char name[33], secret[132];
        ksnprintf(name, sizeof(name), "%s", upend.user);
        ksnprintf(secret, sizeof(secret), "%s", upend.secret);
        mbedtls_platform_zeroize(upend.secret, sizeof(upend.secret));
        bool cur = !strcmp(name, gx_user());
        if (cur) runtime_stop_all(5000);
        run_conversion(name, secret, upend.encrypt);
        mbedtls_platform_zeroize(secret, sizeof(secret));
        if (cur) { packages_scan(); reading_init(); books_scan(); return true; }
        session_resume_top();
    }
    return false;
}

/* ------------------------------------------------------------ deep sleep */

/* How deep: the deepest sleep that works on this reader with this version.
 * /var/lib/glyphex/sleep-level holds "<version> <depth> <proven>". A new
 * version starts again with the deepest; each one is tried for a few seconds
 * first (sleep_trial), and one that fails is replaced by the next safer one.
 * Until 0.11 one failure - or just an empty battery - switched the reader to
 * the lightest sleep for good (60 mA instead of a few). */
#define SLEEP_LEVEL "/var/lib/glyphex/sleep-level"
#define PM_WAKE_LOW_BATTERY 4
#define PM_WAKE_CABLE 5          /* a charger was connected: go on in light sleep (charging limit, USB) */
static int  sleep_level = PM_DEPTH_OFF;
static bool sleep_proven;

static void sleep_level_save(void)
{
    char b[64];
    ksnprintf(b, sizeof(b), "%s %s %d\n", GLYPHEX_VERSION, pm_depth_name(sleep_level), sleep_proven);
    vfs_write_file(SLEEP_LEVEL, b, strlen(b), false);
}

static void sleep_level_init(void)
{
    int failed = pm_check_last_sleep();
    char b[64] = "";
    ssize_t n = vfs_read_file(SLEEP_LEVEL, b, sizeof(b) - 1);
    b[n > 0 ? n : 0] = 0;
    size_t vl = strlen(GLYPHEX_VERSION);
    bool same = !strncmp(b, GLYPHEX_VERSION, vl) && b[vl] == ' ';
    if (same) {
        sleep_level = pm_depth_from_name(b + vl + 1);
        char *p = strchr(b + vl + 1, ' ');
        sleep_proven = p && p[1] == '1';
    } else {
        LOGI("deep sleep: new system version (was \"%s\"): starting with the deepest depth again", b);
        sleep_level_save();
    }
    char mode[8] = "auto";
    settings_get("power.sleep_mode", mode, sizeof(mode));
    if (failed >= 0 && same && !strcmp(mode, "auto") && failed != PM_DEPTH_WAIT) {
        sleep_level = pm_depth_safer(failed);
        sleep_proven = false;
        sleep_level_save();
        LOGE("deep sleep: %s failed on this reader, using %s from now on (until the next update)",
             pm_depth_name(failed), pm_depth_name(sleep_level));
    }
    LOGI("deep sleep: depth %s (%s)", pm_depth_name(sleep_level), sleep_proven ? "works here" : "not tried yet");
}

static int sleep_depth(void)
{
    char m[8] = "auto";
    settings_get("power.sleep_mode", m, sizeof(m));
    return !strcmp(m, "wait") ? PM_DEPTH_WAIT : !strcmp(m, "stop") ? PM_DEPTH_STOP : sleep_level;
}

/* Too empty to stay asleep or awake: switch off properly instead of losing
 * the power in the middle of something. */
static bool battery_empty(const struct battery_info *b, bool asleep)
{
    if (!b->valid || b->usb_power || b->adapter_power || b->voltage_mv < 2500) return false;
    return asleep ? b->percent <= 2 || b->voltage_mv < 3500 : b->percent <= 1 && b->voltage_mv < 3400;
}

/* Everything off, the SoC asleep, everything on again. The screen and the
 * front light are the caller's. Sleeps until the power button, the opened
 * cover, max_s seconds (0 = no limit) or a nearly empty battery; once an hour
 * the battery is read and logged on the way, without waking anything else. */
static int hw_sleep(uint32_t max_s)
{
    update_before_sleep();
    notify_flush(true);
    powermon_sleep_begin();
    if (!wifi_suspend()) LOGE("Wi-Fi did not switch off: the reader will use much more battery while asleep");
    touch_power(false);
    led_heartbeat_stop();
    led_set(false);
    epdc_power_off_idle();
    tps65185_sleep();
    int depth = sleep_depth(), r;
    uint32_t total = 0;
    struct battery_info b0 = { 0 }, b;
    rc5t619_read_battery(&b0);
    for (;;) {
        uint32_t slept = 0, left = max_s ? max_s - MIN(total, max_s - 1) : 3600;
        bool checkpoint = !max_s || left > 3600;
        char why[24];
        pm_set_trial(!sleep_proven && depth == sleep_level);
        r = pm_deep_sleep(depth, checkpoint ? 3600 : left, &slept, why, sizeof(why));
        total += slept / 1000;
        if (depth == sleep_level && !sleep_proven && slept >= 2000) {
            sleep_proven = true;
            sleep_level_save();
            LOGI("deep sleep: %s works on this reader", pm_depth_name(depth));
        }
        /* the cover closing (or any cover when it is not used) is no reason to wake */
        if (r == PM_WAKE_COVER && (cover_closed() || !settings_get_int("power.sleep_cover", 1))) continue;
        if (r != PM_WAKE_ALARM) break;
        if (rc5t619_read_battery(&b) == 0) {
            LOGI("asleep for %lu min: battery %d%% (%d mAh, %d mV), %d mAh used so far, %s", (unsigned long)(total / 60),
                 b.percent, b.remain_mah, b.voltage_mv, b0.remain_mah - b.remain_mah, pm_depth_name(depth));
            if (battery_empty(&b, true)) { r = PM_WAKE_LOW_BATTERY; break; }
        }
        if (checkpoint && usb_vbus_present()) { r = PM_WAKE_CABLE; break; }
        if (!checkpoint) break;
        /* a press during these few milliseconds arrived as an ordinary event */
        struct input_event ev;
        bool pressed = false;
        while (input_wait(&ev, 0)) if (ev.type == EV_POWER_SHORT || ev.type == EV_POWER_HOLD) pressed = true;
        if (pressed) { r = PM_WAKE_POWER; break; }
    }
    pm_set_trial(false);
    touch_power(true);
    /* The E-Ink PMIC first: it was put to SLEEP above and the next screen
     * update needs it (0.9.3 and before never woke it: dead screen). */
    if (tps65185_wake() < 0) LOGE("E-Ink power chip did not wake: the screen cannot be updated");
    if (settings_get_int("led.heartbeat", 0)) led_heartbeat_start();
    powermon_sleep_end(total * 1000u);
    if (r == PM_WAKE_POWER || r == PM_WAKE_OTHER) {
        /* This press only wakes: holding on must not power off, and its
         * release must not send the reader back to sleep. If the button is
         * already up, no release will come (0.11 then ate the next press). */
        press_from_sleep = power_button_pressed();
    }
    ignore_power_until = uptime_ms() + 1500;
    return r;
}

/* Once after an update: a few seconds in the new depth before anybody relies
 * on it. If the reader cannot wake from it, the watchdog restarts it and the
 * next start tries the next safer one, so the user never meets the failure. */
static void sleep_trial(void)
{
    if (sleep_proven || usb_vbus_present() || !settings_get_int("power.deep_sleep", 1) || sleep_depth() != sleep_level) return;
    LOGI("deep sleep: trying %s for a few seconds", pm_depth_name(sleep_level));
    ui_message("One moment", "Checking deep sleep after the update.", "The reader may restart by itself.");
    fb_wait_idle(5000);
    hw_sleep(4);
}

/* Asleep outside of a session: the lock screen at the start, or after "Lock
 * now", was left alone, covered or sent to sleep. Returns when the user wakes
 * the reader; the caller shows the lock screen again. */
static void lock_nap(void)
{
    LOGI("lock screen: going to sleep");
    int bright, warmth;
    light_get_percent(&bright, &warmth);
    light_set_percent(0, warmth);
    session_sleep_screen();
    epdc_power_off_idle();
    press_from_sleep = false;
    uint32_t t0 = uptime_ms();
    bool awake = false;
    while (!awake) {
        struct input_event ev;
        if (input_wait(&ev, 500)) {
            if (ev.type == EV_POWER_RESTART) system_restart();
            else if (ev.type == EV_POWER_HOLD) press_from_sleep = awake = true;
            else if (ev.type == EV_POWER_SHORT) awake = true;
            else if (ev.type == EV_COVER_OPENED) awake = !cover_closed() && settings_get_int("power.sleep_cover", 1);
            continue;
        }
        if (usb_vbus_present()) { t0 = uptime_ms(); continue; }       /* charging: stay lightly asleep */
        if (uptime_ms() - t0 < 1500 || !settings_get_int("power.deep_sleep", 1)) continue;
        int hours = settings_get_int("power.off_after", 0);
        int r = hw_sleep(hours > 0 ? (uint32_t)hours * 3600u : 0);
        wifi_resume();
        if (r == PM_WAKE_LOW_BATTERY) system_shutdown(BATTERY_EMPTY);
        if (r == PM_WAKE_ALARM && hours > 0) system_shutdown("asleep too long");
        awake = r != PM_WAKE_ALARM && r != PM_WAKE_CABLE;
        t0 = uptime_ms();
    }
    light_restore();
    LOGI("lock screen: awake again");
}

/* The session is asleep (screen drawn, light off): stop the SoC until the
 * power button, the cover or the power-off alarm. */
static void deep_sleep(void)
{
    static uint32_t asleep_since, asleep_wall;
    if (!asleep_since) {
        asleep_since = uptime_ms();
        asleep_wall = time_wallclock_valid() ? (uint32_t)time_wallclock() : 0;
    }
    if (uptime_ms() - asleep_since < 3000) return;                 /* let packages finish saving */
    if (!settings_get_int("power.deep_sleep", 1)) return;
    if (usbms_state() != USBC_NONE || usb_vbus_present()) return;  /* cable in: stay light asleep */
    int hours = settings_get_int("power.off_after", 0);
    uint32_t max_s = hours > 0 ? (uint32_t)hours * 3600u : 0;
    /* the uptime clock stops in deep sleep: count the time asleep on the wall clock */
    uint32_t wall = time_wallclock_valid() ? (uint32_t)time_wallclock() : 0;
    uint32_t done = asleep_wall && wall > asleep_wall ? wall - asleep_wall : (uptime_ms() - asleep_since) / 1000;
    if (max_s) max_s = max_s > done ? max_s - done : 1;
    /* wake for the next alarm (a few seconds early: the panel and the light need a moment) */
    uint32_t next_alarm = alarms_next();
    bool for_alarm = false;
    if (next_alarm && wall) {
        uint32_t in = next_alarm > wall + 3 ? next_alarm - wall - 2 : 1;
        if (!max_s || in < max_s) { max_s = in; for_alarm = true; }
    }
    int r = hw_sleep(max_s);
    if (r == PM_WAKE_LOW_BATTERY) system_shutdown(BATTERY_EMPTY);
    if (r == PM_WAKE_CABLE) return;                                /* still asleep, but charging */
    if (r == PM_WAKE_ALARM) {
        uint32_t nw = time_wallclock_valid() ? (uint32_t)time_wallclock() : 0;
        uint32_t na = alarms_next();
        if (for_alarm || (na && nw + 5 >= na)) {
            LOGI("woke up for an alarm");
            if (na > nw) vTaskDelay(pdMS_TO_TICKS(MIN(na - nw, 10u) * 1000u));
            asleep_since = 0;
            wifi_resume();
            session_wake();
            alarm_check();
            return;
        }
        if (hours > 0) {
            LOGI("asleep for %d h: powering off", hours);
            system_shutdown("asleep too long");
        }
    }
    /* 0.8.1: a wake nobody can explain ("other") counts as the power button.
     * Going straight back to sleep made a press after a long sleep look like
     * the reader was dead; a spurious wake only costs one screen update (the
     * reader falls asleep again after the usual idle time). */
    if (r == PM_WAKE_OTHER) LOGW("woke up for an unknown reason: treated as the power button");
    asleep_since = 0;
    wifi_resume();
    session_wake();
    if (session_sleeping()) {
        /* The lock screen sent it back to sleep (power button, cover or no
         * touch). The wake press is over: the next press must wake the
         * reader, not be taken for the release of this one (0.9.0 ignored it). */
        press_from_sleep = false;
        ignore_power_until = uptime_ms();
        LOGI("lock screen: back to sleep; the next press wakes the reader");
    }
}

/* Runs while a home manager is active; returns when it stopped or the boot
 * menu was requested. */
static void session_loop(void)
{
    uint32_t last_status = uptime_ms(), started = uptime_ms();
    while (runtime_active()) {
        uint32_t wait = session_tick();
        struct input_event ev;
        bool got = input_wait(&ev, wait);
        /* the first screen is there and in use: flashing refreshes (they remove ghosting) again */
        if (fb_calm() && ((got && ev.type == EV_TOUCH_DOWN) || uptime_ms() - started > 15000)) fb_set_calm(false);
        if (got) {
            if (power_event(&ev)) continue;
            if (!(ev.type == EV_POWER_SHORT && (int32_t)(ignore_power_until - uptime_ms()) > 0))
                session_input(&ev);
        }
        if (pending & PENDING_OFF) system_shutdown("requested from the settings");
        if (pending & PENDING_RESTART) system_restart();
        {   /* updates: a background check stops before sleep; waking up may start one */
            static bool was_asleep;
            bool asleep = session_sleeping();
            if (asleep && !was_asleep) update_before_sleep();
            if (!asleep && was_asleep) update_on_wake();
            was_asleep = asleep;
        }
        update_tick();
        if (update_install_requested()) {
            /* the session stops, the system installs the update and restarts */
            stop_everything();
            notify_flush(true);
            runtime_set_system_ui(true);
            update_install_now();
            system_restart();
        }
        if (pending & PENDING_UPDATE) {
            pending &= ~PENDING_UPDATE;
            runtime_set_system_ui(true);
            update_screen_run();
            runtime_set_system_ui(false);
            if (!update_install_requested()) session_resume_top();
        }
        if (pending & PENDING_TOUCH) {
            pending &= ~PENDING_TOUCH;
            runtime_set_system_ui(true);
            touchtest_run();
            runtime_set_system_ui(false);
            session_resume_top();
        }
        usb_check();
        if (handle_user_requests()) { restart_home_directly = true; break; }
        if (language_changed) {
            language_changed = false;
            if (settings_get_int("system.setup_done", 0) == 0) {       /* the setup: again, in the new language */
                setup_again = true;
                runtime_stop_all(5000);
                break;
            } else {
                LOGI("language changed: restarting the home manager");
                runtime_stop_all(5000);
                packages_scan();
                restart_home_directly = skip_menu_once = true;
                break;
            }
        }
        alarm_check();
        if (session_sleeping()) deep_sleep();
        if (usbms_share_requested()) {
            usb_share_session();
            break;                                   /* the home manager restarts on the fresh file system */
        }
        if (session_boot_menu_requested()) {
            LOGI("boot menu requested from the home manager");
            session_clear_boot_menu_request();
            runtime_stop_all(5000);
            break;
        }
        {   /* 0.12: switch off properly before the battery cuts out */
            static uint32_t last_low;
            static int low;
            if (uptime_ms() - last_low > 30000) {
                last_low = uptime_ms();
                struct battery_info b;
                low = rc5t619_read_battery(&b) == 0 && battery_empty(&b, session_sleeping()) ? low + 1 : 0;
                if (low >= 2) {
                    LOGW("battery empty (%d%%, %d mV): switching off", b.percent, b.voltage_mv);
                    system_shutdown(BATTERY_EMPTY);
                }
            }
        }
        notify_flush(false);
        panic_note_stable();
        {   /* logs and statistics are trimmed steadily, never all at once */
            static uint32_t last_retention;
            if (uptime_ms() - last_retention > 300000) {
                last_retention = uptime_ms();
                storage_retention(false);
                storage_check_space();
            }
        }
        if (uptime_ms() - last_status > 600000) {
            last_status = uptime_ms();
            periodic_status();
        }
    }
}

/* ------------------------------------------------------------ main */

#ifdef GLYPHEX_QEMU
/* QEMU has no EPDC, but the framebuffer exists: run the real home manager
 * headless with synthetic taps to test the runtime on ARM (Lua, tasks,
 * package archives on ext2). Result: "runtime self-test: PASSED/FAILED". */
static void tap_at(int x, int y)
{
    struct input_event d = { .type = EV_TOUCH_DOWN, .x = (uint16_t)x, .y = (uint16_t)y };
    struct input_event u = d;
    u.type = EV_TOUCH_UP;
    session_input(&d);
    session_input(&u);
}

static void run_for(uint32_t ms)
{
    uint32_t t0 = uptime_ms();
    while (runtime_active() && uptime_ms() - t0 < ms) {
        uint32_t w = session_tick();
        struct input_event ev;
        if (input_wait(&ev, w < 100 ? w : 100)) session_input(&ev);
    }
}

static void qemu_runtime_selftest(void)
{
    bool low = pm_low_selftest();
    LOGI("deep sleep self-test: %s", low ? "PASSED" : "FAILED");
    LOGI("runtime self-test: starting");
    settings_init();
    packages_scan();
    reading_init();
    books_scan();
    runtime_init();
    const struct package *home = packages_find("org.glyphex.atrium");
    char err[160];
    bool ok = home && runtime_start_home(home, err, sizeof(err)) == 0;
    if (!ok) LOGE("runtime self-test: cannot start Atrium");
    static const int taps[][2] = { { 536, 1370 }, { 900, 1370 }, { 400, 180 }, { 100, 150 },
                                   { 160, 1370 }, { 1000, 52 }, { 500, 900 } };
    for (unsigned i = 0; ok && i < ARRAY_SIZE(taps); i++) {
        run_for(500);
        tap_at(taps[i][0], taps[i][1]);
    }
    run_for(500);
    /* a built-in app (the App Store; no network in QEMU) */
    if (ok && runtime_active() && runtime_launch("org.glyphex.store", "", err, sizeof(err)) < 0) {
        LOGE("runtime self-test: launch failed: %s", err);
        ok = false;
    }
    run_for(1000);
    /* A package with a native library: the loader (userspace/runtime/native.c)
     * links lib/nativetest.so against the kernel's exports. The fixture is put
     * on the card by tools/tests/qemu_regress.sh (apps are not in the image). */
    if (ok && runtime_active() && packages_find("org.glyphex.test.native")) {
        if (runtime_launch("org.glyphex.test.native", "", err, sizeof(err)) < 0) {
            LOGE("runtime self-test: native test launch failed: %s", err);
            ok = false;
        }
        run_for(2000);
        char libs[256];
        native_list(libs, sizeof(libs));
        LOGI("runtime self-test: native libraries loaded: %s", libs[0] ? libs : "none");
        if (!strstr(libs, "nativetest.so")) { LOGE("runtime self-test: nativetest.so was not loaded"); ok = false; }
    }
    ok = ok && runtime_active() && !runtime_home_failed();
    runtime_stop_all(5000);
    if (runtime_home_failed()) ok = false;
    LOGI("runtime self-test: %s", ok ? "PASSED" : "FAILED");
    klog_sync();
}
#endif

/* Tell every package about setting changes (they may redraw). */
static void on_setting_changed(const char *key, const char *value)
{
    (void)value;
    /* Every package made its texts in the old language: the home manager and
     * the background apps start again (session_loop). */
    if (!strcmp(key, "system.language")) language_changed = true;
    struct gx_event ev = { .type = GXE_SETTING, .time = uptime_ms() };
    ksnprintf(ev.key, sizeof(ev.key), "%s", key);
    session_broadcast(&ev);
}

/* Was the screen touched since the logo appeared (or the PIN was entered)? */
static bool touched_while_starting(void)
{
    struct input_event ev;
    bool hit = false;
    while (input_wait(&ev, 0)) {
        if (power_event(&ev)) continue;
        if (ev.type == EV_TOUCH_DOWN) hit = true;
    }
    if (hit) LOGI("the screen was touched while starting: boot menu");
    return hit;
}

static void periodic_status(void)
{
    int cpu = 0;
    char cpu_s[16] = "n/a";
    if (tempmon_read_mc(&cpu) == 0) ksnprintf(cpu_s, sizeof(cpu_s), "%d C", cpu / 1000);
    uint32_t rep = 0, err = 0, rec = 0;
    touch_get_stats(&rep, &err, &rec);
    LOGI("status: CPU %s, heap %lu KB used, touch events %lu (read errors %lu, recoveries %lu), "
         "display updates %lu", cpu_s, (unsigned long)(heap_used() / 1024),
         (unsigned long)touch_event_count(), (unsigned long)err, (unsigned long)rec,
         (unsigned long)epdc_update_count());
}

void init_main(void *arg)
{
    (void)arg;
    LOGI("stage: scheduler running, init task started (tick count %lu)", (unsigned long)xTaskGetTickCount());
    LOGI("init: hardware bring-up starting");
    panic_hooks_install();
    hwstatus_set_listener(on_hw_change);

    step_cpu();
    step_memory();
    step_timers();
    step_pinmux();
    step_sd();
    step_rootfs();
    step_hwconfig();
    step_i2c();
    step_pmic();
    step_epd_pmic();
    step_waveform();
    step_display();
    step_touch();
    step_frontlight();
    step_buttons();
    step_led();
    step_usb();
    step_wifi();
    step_temps();
    step_rtc();
    step_watchdog();

    int ok = 0, warn = 0, fail = 0;
    for (int i = 0; i < hwstatus_count(); i++) {
        enum hw_state s = hwstatus_get(i)->state;
        if (s == HW_OK) ok++;
        else if (s == HW_WARN) warn++;
        else if (s == HW_FAIL) fail++;
    }
    LOGI("bring-up finished in %lu ms: %d OK, %d warnings, %d failures",
         (unsigned long)uptime_ms(), ok, warn, fail);
    char summary[4096];
    hwstatus_format(summary, sizeof(summary));
    LOGI("hardware summary:");
    for (char *line = summary, *nl; line && *line; line = nl ? nl + 1 : NULL) {
        nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        LOGI("  %s", line);
        if (nl) *nl = '\n';
    }
    if (root_ok)
        vfs_write_file("/var/log/hardware.txt", summary, strlen(summary), false);
    klog_sync();

    if (config_get_bool("debug.crash_test", false)) {
        LOGW("debug.crash_test is set: deliberately dereferencing NULL to test the crash path");
        klog_sync();
        volatile uint32_t *bad = (volatile uint32_t *)(uintptr_t)config_get_int("debug.crash_addr", 0x10);
        *bad = 0xDEAD;
    }

    bootscreen_finish(ok, warn, fail);
    if (display_ok)
        splash_progress(100);
    else if (display_fallback)
        epdc_fill_fixed(64, 900, 1320, 60, 0xFF, 0x00, WF_MODE_GC16);   /* "finished" bar */
    if (root_ok)
        powermon_boot_done(boot_number);
    klog_set_flush_interval(2000);      /* boot done: fewer SD card writes */

    if (display_ok && root_ok) {
        /* The system proper: settings, packages, boot menu, home manager. */
        update_init();                  /* finish an interrupted system update first */
        settings_init();
        users_init();                   /* users, locks, encrypted homes (users.conf) */
        user_init();                    /* the home folder: /home/<user> */
        sleep_level_init();             /* did the last sleep end well? how deep may the next one be? */
        if (!safe_mode) sleep_trial();
        if (!safe_mode && !boot_lock()) system_shutdown("lock screen: power off");
        packages_scan();
        reading_init();
        storage_retention(true);        /* old logs and statistics (Settings > Storage) */
        alarms_init();
        clipboard_init();               /* /dev/clipboard (the history loads when first used) */
        storage_check_space();
        runtime_init();
        static const struct settings_hooks hooks = {
            .boot_menu = hook_boot_menu, .touch_test = hook_touch, .power_off = hook_off,
            .restart = hook_restart, .update_screen = hook_update,
        };
        settings_set_hooks(&hooks);
        settings_listen(on_setting_changed);
        runtime_set_wake_guard(wake_guard);
        lockscreen_set_power_hook(lock_power_hook);
        lockscreen_set_tick_hook(lock_tick);
        usbms_init();
        if (!safe_mode) { wifi_init(); vpn_init(); }
        else LOGW("safe mode: Wi-Fi is not started");
        update_boot_notice();
        const char *prev = panic_previous_reason();
        if (prev) {
            char body[300];
            ksnprintf(body, sizeof(body), "The system stopped because of an internal error (%s). "
                      "Nothing was lost; the report is in /var/log.", prev);
            notify_post("org.glyphex.system", "GlyphexOS", "GlyphexOS restarted after an error", body, "");
        }
        if (update_chain_running()) {
            LOGI("update: going on to the next version");
            pending |= PENDING_UPDATE;
        }
        bool autostart = !safe_mode;
        static char last_error[640];
        if (safe_mode)
            ksnprintf(last_error, sizeof(last_error),
                      "SAFE MODE: %d crashes in a row (last: %s). Wi-Fi is off and "
                      "nothing starts by itself. Get the logs with Connect to computer (USB cable), then tap a "
                      "home manager to try again.", panic_crash_streak(), prev ? prev : "?");
        /* First start of a freshly flashed card (no home manager chosen yet,
         * so cards that were already set up never see this): the setup app
         * (front light, user name, Wi-Fi), then Atrium without the boot menu. */
        if (!safe_mode && !settings_get_int("system.setup_done", 0) && !config_get("system.home", NULL)) {
            const struct package *setup = packages_find("org.glyphex.setup");
            char err[160];
            if (setup && setup->valid && runtime_start_home(setup, err, sizeof(err)) == 0) {
                LOGI("first start: running the setup");
                session_loop();
                while (setup_again) {
                    setup_again = false;
                    if (runtime_start_home(setup, err, sizeof(err)) < 0) break;
                    session_loop();
                }
                if (runtime_home_failed()) LOGE("setup stopped with an error: %s", runtime_home_error());
                packages_scan();               /* the home folder may have a new name */
                books_scan();
            } else {
                LOGW("first start: no setup app (%s)", setup ? setup->error : "not installed");
            }
            char e2[96];
            settings_set("system.setup_done", "1", e2, sizeof(e2));
            if (!config_get("system.home", NULL)) settings_set("system.home", "org.glyphex.atrium", e2, sizeof(e2));
            skip_menu_once = true;
        }
        for (;;) {
            if (restart_home_directly) { restart_home_directly = false; autostart = true; }
            const struct package *home = NULL;
            if (skip_menu_once) {               /* right after the setup: straight to the home manager */
                skip_menu_once = false;
                const char *id = config_get("system.home", "org.glyphex.atrium");
                home = packages_find(id);
                if (home && !home->valid) home = NULL;
            }
            /* a finger on the screen while starting asks for the boot menu */
            if (!home && autostart && touched_while_starting()) autostart = false;
            splash_end();
            if (!home) home = bootmenu_run(autostart, last_error);
            autostart = false;
            last_error[0] = '\0';
            char err[160];
            if (runtime_start_home(home, err, sizeof(err)) < 0) {
                LOGE("cannot start %s: %s", home->id, err);
                ksnprintf(last_error, sizeof(last_error), "%s", err);
                continue;
            }
            runtime_autostart();                     /* background apps (manifest background = auto) */
            session_loop();
            if (runtime_home_failed())
                ksnprintf(last_error, sizeof(last_error), "%s: %s", home->name, runtime_home_error());
            packages_scan();                         /* the user may have changed files */
        }
    }

#ifdef GLYPHEX_QEMU
    if (root_ok) qemu_runtime_selftest();
#endif

    /* Without display or root file system: the bring-up screen only. */
    uint32_t last_status = uptime_ms();
    for (;;) {
        struct input_event ev;
        if (input_wait(&ev, 500)) {
            switch (ev.type) {
            case EV_TOUCH_DOWN: {
                const struct button *b = bootscreen_test_button();
                bool hit = ui_hit(&b->r, ev.x, ev.y, 30) ||
                           ui_hit_any_orientation(&b->r, ev.raw_x, ev.raw_y, 30);
                LOGI("tap at (%u,%u) raw (%u,%u)%s", ev.x, ev.y, ev.raw_x, ev.raw_y,
                     hit ? " -> TOUCH TEST button" : "");
                if (hit && display_ok) {
                    ui_draw_button(b, true);
                    fb_refresh_sync(FB_FAST);       /* instant black/white feedback */
                    touchtest_run();
                    bootscreen_show();
                }
                break;
            }
            case EV_BATTERY:
                bootscreen_update_battery();
                break;
            case EV_POWER_LONG:
            case EV_POWER_HOLD:
            case EV_POWER_RESTART:
                power_event(&ev);
                break;
            case EV_POWER_SHORT:
                LOGI("power button short press (hold for 2 s to power off)");
                break;
            case EV_COVER_CLOSED:
            case EV_COVER_OPENED:
                break;
            default:
                break;
            }
        }
        if (uptime_ms() - last_status > 600000) {
            last_status = uptime_ms();
            periodic_status();
        }
    }
}
