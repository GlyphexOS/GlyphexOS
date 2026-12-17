/*
 * GlyphexOS - E-Ink display: EPDC controller, waveform, TPS65185 power.
 */
#ifndef GLYPHEX_EPDC_H
#define GLYPHEX_EPDC_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Native panel geometry (EPDC scan order). */
#define EPD_WIDTH   1448
#define EPD_HEIGHT  1072

/*
 * Waveform roles. Which table inside this panel's waveform file implements
 * each role is worked out at load time by analysing the tables themselves
 * (waveform.c), so callers never hard-code mode numbers. On this unit:
 * 0 INIT, 1 DU, 2 GC16, 3/4 REAGL (fast GL), 5 GL16, 6 A2, 7 DU4.
 *
 *  INIT   ~1 s, flashes, drives every pixel to white. Boot / deep clean only.
 *  DU     fast, black/white targets only (gray targets are NOT driven).
 *  GC16   16 grays, flashes; the clean "full refresh".
 *  GL16   16 grays, no flash, white stays white; text and UI on white.
 *  REAGL  faster GL-type waveform (fewer frames).
 *  A2     fastest, only black<->white; old and new pixels must be B/W.
 *  DU4    4 gray levels (0, 5, 10, 15) direct update.
 */
enum wf_role { WF_INIT, WF_DU, WF_GC16, WF_GL16, WF_REAGL, WF_A2, WF_DU4, WF_ROLE_COUNT };
#define WF_MODE_INIT  WF_INIT
#define WF_MODE_DU    WF_DU
#define WF_MODE_GC16  WF_GC16
#define WF_MODE_GL16  WF_GL16
#define WF_MODE_REAGL WF_REAGL
#define WF_MODE_A2    WF_A2
#define WF_MODE_DU4   WF_DU4

struct blockdev;

/* TPS65185 */
int  tps65185_init(void);
bool tps65185_present(void);
bool tps65185_powered(void);
int  tps65185_read_temp(int *celsius);
int  tps65185_vcom_mv(void);
int  tps65185_power_up(void);
void tps65185_power_down(void);
void tps65185_sleep(void);          /* WAKEUP low: SLEEP (I2C off, registers lost) */
int  tps65185_wake(void);           /* SLEEP -> STANDBY, registers restored; also done by power_up/read_temp */
uint64_t tps65185_rails_on_ms(void);   /* total time the high-voltage rails were on */
uint32_t tps65185_power_cycles(void);

/* Waveform from the raw area of the SD card (sector 14336). */
struct waveform_info {
    bool     loaded;
    uint32_t file_size;         /* bytes stored on the card */
    uint32_t data_size;         /* bytes handed to the EPDC */
    uint8_t  trt_entries;
    uint8_t  temps[32];
    uint32_t mode_count;        /* modes with valid tables (the EPDC may use 0..mode_count-1) */
    uint32_t header_modes;      /* entries in the mode table (may include junk) */
    int8_t   role_mode[WF_ROLE_COUNT];   /* waveform mode index per role */
    bool     role_native[WF_ROLE_COUNT]; /* false = role missing, substituted */
    uint16_t frames[16][32];    /* frame count per mode and temperature range */
    uint32_t checksum, serial;
    uint8_t  run_type, fpl_platform, mode_version, wf_version, wf_subversion, wf_type;
    uint8_t  fpl_size, mfg_code, wf_revision, frame_rate;
    uint16_t fpl_lot;
    uint8_t  luts_flags;        /* header byte 0x24 */
    bool     advanced;          /* advanced-algorithm waveform (luts & 0x0C) */
};

int  waveform_load(struct blockdev *disk, uint32_t sector);
int  waveform_load_builtin(void);
int  waveform_parse(const uint8_t *raw, uint32_t size, const char *source);
const struct waveform_info *waveform_info(void);
const void *waveform_data(void);
int  waveform_temp_index(int celsius);
int  waveform_mode(enum wf_role role);          /* mode index for a role */
const char *waveform_role_name(enum wf_role role);
/* Duration of one update in ms for a role at a temperature range. */
uint32_t waveform_duration_ms(enum wf_role role, int temp_index);

/* EPDC */
int  epdc_init(void);
bool epdc_ready(void);
uint32_t epdc_version(void);
/* Update a native-orientation rectangle from 'src' (8 bpp, stride EPD_WIDTH,
 * 0 = black .. 255 = white) with the waveform for 'role'. Blocks until the
 * panel finished refreshing. 'full' updates every pixel in the rectangle
 * (cleans ghosting); otherwise only pixels that changed are driven.
 * A partial update where nothing changed is skipped (returns 0, no refresh). */
int  epdc_update(const uint8_t *src, int x, int y, int w, int h, enum wf_role role, bool full);
/* Content checks against what is on the panel now (shadow of the last image). */
uint32_t epdc_count_changed(const uint8_t *src, int x, int y, int w, int h);
bool epdc_region_is_bw(const uint8_t *src, int x, int y, int w, int h, bool *panel_bw);
/* Drive the whole panel to white with the INIT waveform (slow, clears ghosting). */
int  epdc_clear_init(void);
/* What the panel shows (native orientation, 8 bpp), or NULL. */
const uint8_t *epdc_panel_image(void);
/* The panel already shows this picture (saved by the last session): go on from
 * it instead of clearing the panel. */
int  epdc_adopt_image(const uint8_t *img);
int  epdc_fill_fixed(int x, int y, int w, int h, uint8_t from, uint8_t to, enum wf_role role);
void epdc_set_temperature(int celsius);
void epdc_log_regs(const char *why);
void epdc_power_off_idle(void);     /* turn the rails off now */
void epdc_poll_idle(void);          /* call periodically: rails off after idle */
void epdc_set_power_off_delay(uint32_t ms);
bool epdc_busy(void);
uint32_t epdc_update_count(void);
int  epdc_temperature(void);        /* last panel temperature used, C */

struct epdc_stats {
    uint32_t updates[WF_ROLE_COUNT];    /* per role */
    uint32_t skipped;                   /* nothing changed: no refresh */
    uint32_t failures;
    uint64_t busy_ms;                   /* time the panel was being driven */
    uint64_t pixels_driven;             /* changed pixels sent to the panel */
    uint32_t temp_reads, temp_range_changes;
    int      temp_c, temp_index;
    uint32_t out_of_range_updates;      /* updates outside 0..50 C */
};
void epdc_get_stats(struct epdc_stats *s);
int  epdc_format_stats(char *b, size_t n);

#endif
