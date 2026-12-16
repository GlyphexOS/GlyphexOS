/*
 * GlyphexOS - USB mass storage: the SD card for a computer over the USB cable
 * (include/glyphex/usbms.h).
 *
 * Hardware: ChipIdea device controller (USB OTG1) + USBPHY1, clocked from
 * PLL3. Bulk-Only Transport with a small SCSI command set (INQUIRY, READ
 * CAPACITY, READ/WRITE(10), MODE SENSE, REQUEST SENSE, TEST UNIT READY,
 * START STOP UNIT, PREVENT/ALLOW, READ FORMAT CAPACITIES, SYNC CACHE).
 *
 * Like the stock firmware's "Connect" dialog: the computer sees a removable
 * drive with no medium until the user agrees (or usb.ask is off); then
 * GlyphexOS lets go of its file system (userspace/init.c) and the medium
 * appears. Ejecting on the computer (or pulling the cable) gives it back.
 * The whole card is exported so the partition table is visible, but the
 * area before partition 1 (boot loader, kernel, waveform) is write-protected.
 *
 * The controller runs only while the cable is in; a charger (no USB reset
 * within 2 s) turns it off again.
 */
#define LOG_TAG "usb"
#include <glyphex/usbms.h>
#include <glyphex/powermon.h>
#include <glyphex/power.h>
#include <glyphex/soc.h>
#include <glyphex/imx6sll.h>
#include <glyphex/ccm.h>
#include <glyphex/io.h>
#include <glyphex/arch.h>
#include <glyphex/block.h>
#include <glyphex/config.h>
#include <glyphex/runtime.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>
#include "FreeRTOS.h"
#include "task.h"

#include <string.h>

#define U(off) (USB_OTG1_BASE + (off))
#define USBCMD        0x140
#define USBSTS        0x144
#define DEVICEADDR    0x154
#define ENDPTLISTADDR 0x158
#define PORTSC1       0x184
#define USBMODE       0x1A8
#define ENDPTSETUPSTAT 0x1AC
#define ENDPTPRIME    0x1B0
#define ENDPTFLUSH    0x1B4
#define ENDPTSTAT     0x1B8
#define ENDPTCOMPLETE 0x1BC
#define ENDPTCTRL(n)  (0x1C0 + 4 * (n))
#define PHY_PWD 0x00
#define PHY_CTRL_CLR 0x38
#define PHY_CTRL_SET 0x34

void *dma_alloc(size_t size, size_t align);

struct dtd { uint32_t next, token, buf[5], pad; };
struct dqh { uint32_t cap, cur; struct dtd ov; uint8_t setup[8]; uint32_t pad[4]; };

static struct dqh *qh;            /* [ep*2 + dir]: 0 OUT, 1 IN */
static struct dtd *td;            /* one per queue head */
static uint8_t *ep0buf, *iobuf;   /* non-cacheable DMA memory */
#define IOBUF 65536

static volatile enum usb_conn state = USBC_NONE;
static bool cbw_primed;
static volatile bool medium, ejected, want_share, configured, running;
static void (*listeners[4])(const char *);
static TaskHandle_t utask;
static int maxpkt = 512;
static struct blockdev *disk;
static uint64_t protect_below;    /* first LBA of partition 1 */
static uint8_t sense_key, asc, ascq;
static bool unit_attention;
static uint64_t bytes_r, bytes_w;

static void announce(const char *what)
{
    for (int i = 0; i < 4; i++) if (listeners[i]) listeners[i](what);
    struct gx_event ev = { .type = GXE_USB, .time = uptime_ms() };
    ksnprintf(ev.key, sizeof(ev.key), "%s", what);
    session_broadcast(&ev);
}
void usbms_listen(void (*fn)(const char *)) { for (int i = 0; i < 4; i++) if (!listeners[i]) { listeners[i] = fn; return; } }
enum usb_conn usbms_state(void) { return state; }
const char *usbms_state_name(enum usb_conn s)
{
    static const char *const n[] = { "none", "power", "computer", "shared" };
    return (unsigned)s < 4 ? n[s] : "?";
}

/* ------------------------------------------------------------ descriptors */

static const uint8_t dev_desc[18] = { 18, 1, 0x00, 0x02, 0, 0, 0, 64, 0x09, 0x12, 0x01, 0x00, 0x00, 0x04, 1, 2, 3, 1 };
static uint8_t cfg_desc[32] = {
    9, 2, 32, 0, 1, 1, 0, 0xC0, 50,                 /* config: self powered, 100 mA */
    9, 4, 0, 0, 2, 0x08, 0x06, 0x50, 4,             /* interface: mass storage, SCSI, bulk-only */
    7, 5, 0x81, 2, 0x00, 0x02, 0,                   /* bulk IN 512 */
    7, 5, 0x01, 2, 0x00, 0x02, 0,                   /* bulk OUT 512 */
};
static const uint8_t qual_desc[10] = { 10, 6, 0x00, 0x02, 0, 0, 0, 64, 1, 0 };

static int string_desc(int i, uint8_t *out)
{
    char tmp[40];
    const char *s = NULL;
    if (i == 0) { out[0] = 4; out[1] = 3; out[2] = 0x09; out[3] = 0x04; return 4; }
    if (i == 1) s = "GlyphexOS";
    else if (i == 2) s = "Kobo Clara HD (GlyphexOS)";
    else if (i == 3) { const struct soc_info *si = soc_info(); ksnprintf(tmp, sizeof(tmp), "%08lX%08lX", (unsigned long)si->uid[1], (unsigned long)si->uid[0]); s = tmp; }
    else if (i == 4) s = "SD card";
    if (!s) return -1;
    int n = 0;
    out[n++] = 0; out[n++] = 3;
    for (; *s && n < 62; s++) { out[n++] = (uint8_t)*s; out[n++] = 0; }
    out[0] = (uint8_t)n;
    return n;
}

/* ------------------------------------------------------------ transfers */

static void qh_init(int ep, int dir, int mps, bool ios)
{
    struct dqh *q = &qh[ep * 2 + dir];
    memset(q, 0, sizeof(*q));
    q->cap = ((uint32_t)mps << 16) | (ios ? (1u << 15) : 0) | (1u << 29);   /* ZLT off */
    q->ov.next = 1;
}

/* One dTD carries at most 5 pages (16 KB with a page-aligned buffer); its
 * byte count is 15 bits. (0.4.0 queued 64 KB at once: large reads were
 * corrupt and the computer kept resetting the device.) */
#define MAX_XFER 16384

static void prime(int ep, int dir, void *buf, uint32_t len)
{
    struct dtd *t = &td[ep * 2 + dir];
    memset(t, 0, sizeof(*t));
    t->next = 1;
    t->token = (len << 16) | (1u << 15) | 0x80;
    uintptr_t p = (uintptr_t)buf;
    t->buf[0] = (uint32_t)p;
    for (int i = 1; i < 5; i++) t->buf[i] = (uint32_t)((p & ~0xFFFu) + 0x1000u * (uint32_t)i);
    struct dqh *q = &qh[ep * 2 + dir];
    q->ov.next = (uint32_t)(uintptr_t)t;
    q->ov.token = 0;
    dsb();
    writel(dir ? (1u << (16 + ep)) : (1u << ep), U(ENDPTPRIME));
}

/* -1 still pending, -2 error, else bytes transferred */
static int primed_done(int ep, int dir, uint32_t len)
{
    struct dtd *t = &td[ep * 2 + dir];
    if (t->token & 0x80) return -1;
    writel(dir ? (1u << (16 + ep)) : (1u << ep), U(ENDPTCOMPLETE));
    if (t->token & 0x68) return -2;
    return (int)(len - ((t->token >> 16) & 0x7FFF));
}

/* queue one transfer and wait for it (buffer in DMA memory) */
static int xfer(int ep, int dir, void *buf, uint32_t len, uint32_t timeout_ms)
{
    if (len > MAX_XFER) return -1;
    struct dtd *t = &td[ep * 2 + dir];
    memset(t, 0, sizeof(*t));
    t->next = 1;
    t->token = (len << 16) | (1u << 15) | 0x80;
    uintptr_t p = (uintptr_t)buf;
    t->buf[0] = (uint32_t)p;
    for (int i = 1; i < 5; i++) t->buf[i] = (uint32_t)((p & ~0xFFFu) + 0x1000u * (uint32_t)i);
    struct dqh *q = &qh[ep * 2 + dir];
    q->ov.next = (uint32_t)(uintptr_t)t;
    q->ov.token = 0;
    dsb();
    uint32_t bit = dir ? (1u << (16 + ep)) : (1u << ep);
    writel(bit, U(ENDPTPRIME));
    uint64_t t0 = uptime_us();
    while (t->token & 0x80) {
        if (!(readl(U(PORTSC1)) & 1) || !running) return -2;          /* cable gone */
        if (uptime_us() - t0 > (uint64_t)timeout_ms * 1000) {
            writel(bit, U(ENDPTFLUSH));
            return -1;
        }
        if (len > 4096) vTaskDelay(1); else udelay(20);
    }
    writel(bit, U(ENDPTCOMPLETE));
    if (t->token & 0x68) { LOGD("ep%d%s transfer error token 0x%08lx", ep, dir ? "in" : "out", (unsigned long)t->token); return -1; }
    return (int)(len - ((t->token >> 16) & 0x7FFF));
}

static void stall(int ep, bool in) { writel(readl(U(ENDPTCTRL(ep))) | (in ? (1u << 16) : 1u), U(ENDPTCTRL(ep))); }

/* ------------------------------------------------------------ EP0 */

static void ep0_send(const void *d, int len, int max)
{
    if (len > max) len = max;
    memcpy(ep0buf, d, (size_t)len);
    xfer(0, 1, ep0buf, (uint32_t)len, 500);
    xfer(0, 0, ep0buf, 0, 500);                    /* status stage */
}
static void ep0_ack(void) { xfer(0, 1, ep0buf, 0, 500); }

static void handle_setup(void)
{
    uint8_t s[8];
    do {
        writel(readl(U(USBCMD)) | (1u << 13), U(USBCMD));     /* setup tripwire */
        memcpy(s, qh[0].setup, 8);
    } while (!(readl(U(USBCMD)) & (1u << 13)));
    writel(readl(U(USBCMD)) & ~(1u << 13), U(USBCMD));
    writel(1, U(ENDPTSETUPSTAT));
    uint8_t rt = s[0], req = s[1];
    uint16_t val = (uint16_t)(s[2] | s[3] << 8), wlen = (uint16_t)(s[6] | s[7] << 8);
    if (rt == 0x80 && req == 6) {                   /* GET_DESCRIPTOR */
        int type = val >> 8, idx = val & 0xFF;
        uint8_t tmp[64];
        if (type == 1) ep0_send(dev_desc, 18, wlen);
        else if (type == 2) {
            cfg_desc[22] = cfg_desc[29] = (uint8_t)(maxpkt & 0xFF);
            cfg_desc[23] = cfg_desc[30] = (uint8_t)(maxpkt >> 8);
            ep0_send(cfg_desc, 32, wlen);
        } else if (type == 6) ep0_send(qual_desc, 10, wlen);
        else if (type == 3 && string_desc(idx, tmp) > 0) ep0_send(tmp, tmp[0], wlen);
        else stall(0, true);
    } else if (rt == 0x00 && req == 5) {            /* SET_ADDRESS (takes effect after the status stage) */
        writel(((uint32_t)val << 25) | (1u << 24), U(DEVICEADDR));
        ep0_ack();
    } else if (rt == 0x00 && req == 9) {            /* SET_CONFIGURATION */
        qh_init(1, 0, maxpkt, false);
        qh_init(1, 1, maxpkt, false);
        writel((1u << 7) | (2u << 2) | (1u << 6) | (1u << 23) | (2u << 18) | (1u << 22), U(ENDPTCTRL(1)));
        configured = val != 0;
        cbw_primed = false;
        ep0_ack();
        LOGI("configured by the computer (%s speed)", maxpkt == 512 ? "high" : "full");
    } else if (rt == 0x80 && req == 0) {            /* GET_STATUS */
        uint8_t st2[2] = { 1, 0 };
        ep0_send(st2, 2, wlen);
    } else if (rt == 0x80 && req == 8) { uint8_t c = configured; ep0_send(&c, 1, wlen); }
    else if (rt == 0xA1 && req == 0xFE) { uint8_t lun = 0; ep0_send(&lun, 1, wlen); }   /* GET_MAX_LUN */
    else if (rt == 0x21 && req == 0xFF) ep0_ack();                                       /* BOT reset */
    else if ((rt & 0x60) == 0 && (req == 1 || req == 3)) {                               /* CLEAR/SET_FEATURE */
        if ((rt & 0x1F) == 2 && req == 1) {         /* clear endpoint halt */
            int ep = s[4] & 0x0F;
            bool in = s[4] & 0x80;
            uint32_t c = readl(U(ENDPTCTRL(ep)));
            c &= in ? ~(1u << 16) : ~1u;
            c |= in ? (1u << 22) : (1u << 6);       /* reset data toggle */
            writel(c, U(ENDPTCTRL(ep)));
        }
        ep0_ack();
    } else if (rt == 0x01 && req == 11) ep0_ack();  /* SET_INTERFACE */
    else stall(0, true);
}

/* ------------------------------------------------------------ SCSI */

static void sense(uint8_t k, uint8_t a, uint8_t q) { sense_key = k; asc = a; ascq = q; }

static int scsi(const uint8_t *cb, uint32_t xlen, bool in, uint32_t *residue)
{
    uint8_t op = cb[0];
    uint8_t *b = iobuf;
    int n = 0;
    *residue = xlen;
    bool have = medium && disk;
    if (unit_attention && have && op != 0x12 && op != 0x03) {
        unit_attention = false;
        sense(6, 0x28, 0);                         /* medium may have changed */
        return 1;
    }
    switch (op) {
    case 0x00:                                      /* TEST UNIT READY */
        if (!have) { sense(2, 0x3A, 0); return 1; }
        return 0;
    case 0x03: {                                    /* REQUEST SENSE */
        memset(b, 0, 18);
        b[0] = 0x70; b[2] = sense_key; b[7] = 10; b[12] = asc; b[13] = ascq;
        n = 18;
        sense(0, 0, 0);
        break;
    }
    case 0x12:                                      /* INQUIRY */
        memset(b, 0, 36);
        b[1] = 0x80; b[2] = 0x02; b[3] = 0x02; b[4] = 31;
        memcpy(b + 8, "GlyphexO", 8);
        memcpy(b + 16, "Kobo Clara HD   ", 16);
        memcpy(b + 32, "0400", 4);
        n = 36;
        break;
    case 0x1A: case 0x5A:                           /* MODE SENSE (6)/(10): no write protect */
        memset(b, 0, 8);
        if (op == 0x1A) { b[0] = 3; n = 4; } else { b[1] = 6; n = 8; }
        break;
    case 0x1B:                                      /* START STOP UNIT */
        if ((cb[4] & 3) == 2) { ejected = true; medium = false; LOGI("ejected by the computer"); }
        return 0;
    case 0x1E: return 0;                            /* PREVENT/ALLOW MEDIUM REMOVAL */
    case 0x35: return 0;                            /* SYNCHRONIZE CACHE (writes are synchronous) */
    case 0x23:                                      /* READ FORMAT CAPACITIES */
        memset(b, 0, 12);
        b[3] = 8;
        if (have) {
            uint32_t sec = (uint32_t)disk->sectors;
            b[4] = (uint8_t)(sec >> 24); b[5] = (uint8_t)(sec >> 16); b[6] = (uint8_t)(sec >> 8); b[7] = (uint8_t)sec;
            b[8] = 2; b[10] = 2;
        } else { b[4] = b[5] = b[6] = b[7] = 0xFF; b[8] = 3; b[10] = 2; }
        n = 12;
        break;
    case 0x25: {                                    /* READ CAPACITY (10) */
        if (!have) { sense(2, 0x3A, 0); return 1; }
        uint32_t last = (uint32_t)disk->sectors - 1;
        b[0] = (uint8_t)(last >> 24); b[1] = (uint8_t)(last >> 16); b[2] = (uint8_t)(last >> 8); b[3] = (uint8_t)last;
        b[4] = 0; b[5] = 0; b[6] = 2; b[7] = 0;
        n = 8;
        break;
    }
    case 0x28: case 0x2A: {                         /* READ (10) / WRITE (10) */
        if (!have) { sense(2, 0x3A, 0); return 1; }
        uint32_t lba = (uint32_t)cb[2] << 24 | cb[3] << 16 | cb[4] << 8 | cb[5];
        uint32_t cnt = (uint32_t)cb[7] << 8 | cb[8];
        if ((uint64_t)lba + cnt > disk->sectors) { sense(5, 0x21, 0); return 1; }
        bool wr = op == 0x2A;
        if (wr && lba < protect_below) { sense(7, 0x27, 0); LOGW("computer tried to write the boot area (LBA %lu): refused",
                                                                 (unsigned long)lba); return 1; }
        while (cnt) {
            uint32_t chunk = MIN(cnt, MAX_XFER / 512);
            if (wr) {
                if (xfer(1, 0, b, chunk * 512, 5000) != (int)(chunk * 512)) return 2;
                if (block_write(disk, lba, chunk, b) < 0) { sense(3, 0x0C, 0); return 1; }
                bytes_w += chunk * 512;
            } else {
                if (block_read(disk, lba, chunk, b) < 0) { sense(3, 0x11, 0); return 1; }
                if (xfer(1, 1, b, chunk * 512, 5000) != (int)(chunk * 512)) return 2;
                bytes_r += chunk * 512;
            }
            lba += chunk; cnt -= chunk;
            *residue -= chunk * 512;
        }
        return 0;
    }
    default:
        LOGD("SCSI command 0x%02x not supported", op);
        sense(5, 0x20, 0);
        return 1;
    }
    if (in && n) {
        uint32_t send = MIN((uint32_t)n, xlen);
        xfer(1, 1, b, send, 2000);
        *residue = xlen - send;
    }
    return 0;
}

/* Wait for the next command block without ever flushing the endpoint (0.4.0
 * flushed and re-primed every 200 ms and could drop a command). */
static void bot_step(void)
{
    static uint8_t *cbw;
    if (!cbw) cbw = dma_alloc(512, 64);
    if (!cbw_primed) { prime(1, 0, cbw, (uint32_t)maxpkt); cbw_primed = true; }
    int n = primed_done(1, 0, (uint32_t)maxpkt);
    if (n == -1) { vTaskDelay(1); return; }        /* nothing yet */
    cbw_primed = false;
    if (n != 31 || cbw[0] != 'U' || cbw[1] != 'S' || cbw[2] != 'B' || cbw[3] != 'C') {
        if (n > 0) { stall(1, true); stall(1, false); }
        return;
    }
    uint32_t tag, xlen;
    memcpy(&tag, cbw + 4, 4);
    memcpy(&xlen, cbw + 8, 4);
    bool in = cbw[12] & 0x80;
    uint32_t residue = 0;
    int status = scsi(cbw + 15, xlen, in, &residue);
    if (status == 2) return;                       /* transfer broke: host resets */
    if (status && residue && xlen) { if (in) stall(1, true); else stall(1, false); }
    uint8_t *csw = cbw + 64;
    memcpy(csw, "USBS", 4);
    memcpy(csw + 4, &tag, 4);
    memcpy(csw + 8, &residue, 4);
    csw[12] = (uint8_t)(status ? 1 : 0);
    xfer(1, 1, csw, 13, 2000);
}

/* ------------------------------------------------------------ controller */

static bool vbus(void) { return (readl(ANATOP_BASE + ANA_USB1_VBUS_DETECT_STAT) & (1u << 3)) != 0; }
bool usb_vbus_present(void) { return vbus(); }

static void controller_start(void)
{
    ccm_gate(GATE_USBOH3, true);
    ccm_enable_pll3();
    writel(PLL_USB_EN_CLKS, ANATOP_BASE + ANA_PLL_USB1 + 4);
    writel(1u << 31, USBPHY1_BASE + PHY_CTRL_CLR);         /* SFTRST */
    udelay(10);
    writel(1u << 30, USBPHY1_BASE + PHY_CTRL_CLR);         /* CLKGATE */
    writel(0, USBPHY1_BASE + PHY_PWD);
    writel((1u << 14) | (1u << 15), USBPHY1_BASE + PHY_CTRL_SET);
    writel(readl(U(USBCMD)) & ~1u, U(USBCMD));
    writel(2, U(USBCMD));
    WAIT_UNTIL(!(readl(U(USBCMD)) & 2), 100000);
    writel(2 | (1u << 3), U(USBMODE));                     /* device, setup lockout off */
    if (!qh) {
        qh = dma_alloc(sizeof(struct dqh) * 4, 2048);
        td = dma_alloc(sizeof(struct dtd) * 4, 64);
        ep0buf = dma_alloc(512, 64);
        iobuf = dma_alloc(IOBUF, 4096);
    }
    memset(qh, 0, sizeof(struct dqh) * 4);
    qh_init(0, 0, 64, true);
    qh_init(0, 1, 64, false);
    writel((uint32_t)(uintptr_t)qh, U(ENDPTLISTADDR));
    writel(0, U(DEVICEADDR));
    writel(readl(U(USBCMD)) | 1, U(USBCMD));               /* run: pull-up on, the host sees us */
    running = true;
}

static void controller_stop(void)
{
    running = false;
    writel(readl(U(USBCMD)) & ~1u, U(USBCMD));
    /* Power down first, then gate the clock (until 0.11 it was the other way
     * round: the write could get lost and the PHY kept drawing current). */
    writel(0xFFFFFFFF, USBPHY1_BASE + PHY_PWD);
    writel((1u << 30), USBPHY1_BASE + PHY_CTRL_SET);
    configured = false;
}

static void usb_task(void *arg)
{
    (void)arg;
    rc5t619_set_usb_current(500);                         /* safe until we know what it is */
    controller_start();
    LOGI("cable connected: controller started, waiting for a computer");
    uint32_t t0 = uptime_ms();
    bool host = false;
    while (vbus()) {
        uint32_t st = readl(U(USBSTS));
        if (st & (1u << 6)) {                               /* bus reset */
            writel(1u << 6, U(USBSTS));
            writel(readl(U(ENDPTSETUPSTAT)), U(ENDPTSETUPSTAT));
            writel(readl(U(ENDPTCOMPLETE)), U(ENDPTCOMPLETE));
            writel(0xFFFFFFFF, U(ENDPTFLUSH));
            writel(0, U(DEVICEADDR));
            configured = false;
            cbw_primed = false;
            if (!host) { LOGI("USB reset: a computer is connected"); rc5t619_set_usb_current(500); }
            host = true;
        }
        if (st & (1u << 2)) {                               /* port change: speed */
            writel(1u << 2, U(USBSTS));
            maxpkt = ((readl(U(PORTSC1)) >> 26) & 3) == 2 ? 512 : 64;
        }
        if (readl(U(ENDPTSETUPSTAT)) & 1) handle_setup();
        if (host && state == USBC_POWER) {
            state = USBC_HOST;
            if (!config_get_bool("usb.ask", true)) want_share = true;
            announce("ask");
        }
        if (configured) bot_step();
        else vTaskDelay(pdMS_TO_TICKS(host ? 2 : 20));
        if (!host && uptime_ms() - t0 > 2500) {
            LOGI("no computer answered within 2.5 s: charger only, controller off");
            rc5t619_set_usb_current(1000);
            controller_stop();
            while (vbus()) vTaskDelay(pdMS_TO_TICKS(500));
            break;
        }
    }
    controller_stop();
    if (state == USBC_SHARED) LOGI("cable pulled while the card was shared (%llu MB read, %llu MB written)",
                                   (unsigned long long)(bytes_r >> 20), (unsigned long long)(bytes_w >> 20));
    medium = false;
    ejected = true;
    state = USBC_NONE;
    powermon_poke();
    announce("unplugged");
    LOGI("cable disconnected");
    utask = NULL;
    vTaskDelete(NULL);
}

void usbms_init(void)
{
    disk = blockdev_find("mmcblk0");
    struct blockdev *p1 = blockdev_find("mmcblk0p1");
    protect_below = p1 ? p1->offset : 49152;
    LOGI("USB storage: %s, %llu MB, boot area below LBA %llu write-protected", disk ? "mmcblk0" : "no disk",
         disk ? (unsigned long long)(disk->sectors >> 11) : 0ULL, (unsigned long long)protect_below);
}

void usbms_poll(void)
{
    if (state == USBC_NONE && vbus() && !utask) {
        state = USBC_POWER;
        powermon_poke();
        ejected = false;
        medium = false;
        want_share = false;
        announce("plugged");
        if (xTaskCreate(usb_task, "usb", 2048, NULL, tskIDLE_PRIORITY + 3, &utask) != pdPASS) {
            LOGE("cannot start the USB task");
            state = USBC_NONE;
        }
    }
}

int usbms_share(void)
{
    if (state != USBC_HOST && state != USBC_SHARED) return -1;
    want_share = true;
    return 0;
}

int usbms_decline(void)
{
    want_share = false;
    LOGI("not sharing the card (charging only)");
    return 0;
}

/* for userspace/init.c: the share procedure */
bool usbms_share_requested(void) { return want_share && state == USBC_HOST; }
void usbms_set_medium(bool present)
{
    want_share = false;
    medium = present;
    if (present) { ejected = false; unit_attention = true; state = USBC_SHARED; bytes_r = bytes_w = 0;
        LOGI("card shared with the computer"); announce("shared"); }
    else if (state == USBC_SHARED) state = utask ? USBC_HOST : USBC_NONE;
}
bool usbms_ejected(void) { return ejected || state == USBC_NONE; }
