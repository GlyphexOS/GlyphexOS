# Display Refresh Policy

How GlyphexOS decides how to refresh the E Ink panel. It aims for stock-or-better
image quality while keeping the panel healthy. Code: `drivers/epdc/waveform.c`
(mode detection), `drivers/epdc/epdc.c` (controller and health rules) and
`userspace/ui/fb.c` (the policy and the display task).

## How the controller is driven (since 0.1.2)

GlyphexOS drives the EPDC the way the stock Kobo kernel does on this SoC.
The stock kernel is Linux 4.1.15 with NXP's `mxc_epdc_v2_fb` and `pxp_dma_v3`;
its binary contains `pxp_wfe_a_process_v3p`, "clear wb process" and
"reagl/-d process". That is NXP's **standard mode**:

1. The new pixels go into an 8 bpp update buffer (0 = black, 255 = white;
   the upper nibble is the 4-bit gray level).
2. The **PXP waveform engine** (on i.MX6SLL the "V3P" variant, DT compatible
   `fsl,imx6ull-pxp-dma`, using its WFE-B unit) reads the update buffer and
   the 16-bit working buffer, and writes new working-buffer entries:
   current state (bits 3:0), next state (7:4), flags (9:8), LUT number (15:10).
3. The EPDC (`FORMAT` = external 16-bit working buffer, update-data byte
   swap, `UPD_CTRL` bit 31 set) only scans the working buffer and drives
   every pixel whose LUT is running.
4. Each update gets a new LUT number. A number is only reused after a PXP
   clean-up pass has removed it from the working buffer. NXP's driver works
   the same way.

The engine's ~200 fixed configuration registers are generated from NXP's
public driver by `tools/gen_pxp_regs.py` into `drivers/epdc/pxp_wfe_tables.h`.

### What went wrong in 0.1.1

0.1.0 and 0.1.1 let the EPDC build its working buffer itself. The EPDC
always ran the drive sequences, but the result was wrong. The image came out
inverted (light text on a dark background), and pixels going back to the
background were not driven, so old text stayed on screen and new text was
drawn over it. Every update also used LUT 63 again while the working buffer
still referred to it. The `FORMAT` register even read back as 0 instead of
the value written. Moving to standard mode fixes all of these at the root.

REAGL (`display.text_waveform = reagl`) needs an additional PXP pass, the
"reagl/-d process", which is not implemented yet. The setting falls back to
GL16.

## What went wrong in 0.1.0

Every update after the first full screen used **DU** (mode 1). DU only drives
pixels towards pure black or pure white. Our text is anti-aliased (16 grays), so:

- gray edge pixels were not driven at all, while the controller's working
  buffer recorded them as drawn. From then on the controller believed those
  pixels had a gray they never got, so later updates started from the wrong
  state. That garbled the text and left ghosting;
- DU is not DC-balanced for gray content (see below).

The first touch-test calibration was saved from taps on an unreadable screen.
The touch mapping was wrong afterwards.

## The panel's waveforms (measured, not guessed)

The waveform header lists 12 modes, but only 8 have valid tables. Entries 8–11
point into unrelated data. GlyphexOS now validates every table and never uses
an invalid mode: driving the panel from garbage tables could stress it.

Each mode was identified from its own drive tables (frames per update, which
target grays it drives, and whether white→white flashes). Values below are for
the 24–26 °C range (85 Hz frames):

| Mode | Frames | Time | Targets | White→white | Role |
|---|---|---|---|---|---|
| 0 | 87 | 1024 ms | all 16 | flashes | **INIT** (clear to white) |
| 1 | 19 | 224 ms | black, white | – | **DU** |
| 2 | 38 | 447 ms | all 16 | flashes | **GC16** (full refresh) |
| 3 = 4 | 29 | 341 ms | all 16 | no flash | **REAGL** (fast GL; 3 and 4 share one table) |
| 5 | 38 | 447 ms | all 16 | no flash | **GL16** |
| 6 | 10 | 118 ms | black↔white only | – | **A2** |
| 7 | 24 | 282 ms | 0, 5, 10, 15 | – | **DU4** |

This is done at every boot, so another panel batch with a different
waveform is handled the same way. Missing roles are replaced by a
higher-fidelity mode (logged as a warning).

## The policy

Programs ask for one of three kinds of refresh (`fb_refresh()`):

| Request | Waveform used | Flash |
|---|---|---|
| `FB_FULL` (new screen) | GC16, whole screen, every pixel | yes, once |
| `FB_TEXT` (normal update) | GL16 (or REAGL via `display.text_waveform`), changed pixels only | no |
| `FB_FAST` (pen, button press) | A2 if the old *and* new pixels are pure black/white; DU if only the new ones are; otherwise it becomes `FB_TEXT` | no |

**Ghosting control.** Partial updates leave faint ghosts. Every partial update
adds "ghost debt": an update that changes 10 % of the screen counts as one page
turn. A2/DU count double and REAGL 1.5×. When the debt reaches
`display.full_refresh_every` page turns (default **6**, the same as Kobo's
own `numPartialUpdatePageTurns` default), the next text update becomes one
flashing GC16 refresh of the area touched since the last full refresh. After
60 small updates the same happens even if they were tiny (e.g. a clock).
Fast updates never trigger a flash in the middle of an interaction.

**Asynchronous display task.** Drawing never waits for the panel. A display
task performs refreshes one at a time and merges everything requested while
the previous refresh was running. Boot is no longer slowed down by ~20
separate refreshes of the status rows.

**Typing (DU4) shows exactly what it can.** DU4 drives only the grays 0, 5,
10 and 15. Anti-aliased text has its edges on the other levels, so the
update buffer gets every pixel snapped to the nearest of the four (0.10)
before a DU4 update: typed letters are sharp at once, and the panel copy
(the shadow) records what the panel really shows, so the 16-gray redraw
after a typing pause finds the difference and restores the anti-aliasing.
Before 0.10 the shadow claimed the exact pixels and that redraw was skipped
as "no pixel changed", which left typed text blurry.

**Unchanged areas are skipped.** The driver keeps a copy of what the panel
shows. A partial update where no pixel changed is not sent at all. That saves
panel wear and battery.

## Panel-health rules (enforced in the driver)

1. **Waveform data must match the pixel content.** DU and A2 are only used for
   black/white content. A2 is only used when the pixels on the panel are
   black/white too. Gray content is never sent with a black/white waveform.
   That avoids the working-buffer desync described above, which breaks the DC
   balance of later updates.
2. **Never interrupt an update.** Updates run one at a time to completion.
   The high-voltage rails are only switched off when the controller reports
   no LUT active. Shutdown waits for the last refresh to finish before power-off.
3. **Only use valid waveform modes** (see above).
4. **Temperature compensation.** E Ink response depends strongly on
   temperature. The panel thermistor (TPS65185) is re-read before an update
   whenever the last reading is older than 60 s, and the matching waveform
   range is selected. Range changes are logged. Updates outside the panel's
   0–50 °C range are logged and counted (`/proc/display`).
5. **Minimal time at high voltage.** VCOM and the ±15/±22 V rails are only on
   while refreshing, plus 1 s (`display.power_off_delay_ms`).
6. **Leave the panel settled.** The last image before power-off is a full GC16
   refresh, so every pixel ends in a stable, DC-balanced state. E Ink is
   bistable: a static image does not wear the panel.
7. **Flash sparingly but regularly.** GC16 full refreshes happen only on
   screen changes and when the ghost debt says so. INIT (the slowest and most
   aggressive) is used only when nobody knows what the panel shows: after flashing, a
   crash or an empty battery. Otherwise the picture saved at power-off is taken over
   and the start does not flash (docs/sdk/architecture.md).

## Why these rules

- E Ink waveforms are designed to be **DC-balanced** over complete
  transitions. Sustained DC imbalance degrades the ink (image retention, and
  electrode damage in the worst case). That is why updates are never cut short
  and why black/white waveforms are never fed gray pixels
  ([US 11404013](https://image-ppubs.uspto.gov/dirsearch-public/print/downloadPdf/11404013),
  [US 11935495](https://image-ppubs.uspto.gov/dirsearch-public/print/downloadPdf/11935495),
  [US 9058778](https://image-ppubs.uspto.gov/dirsearch-public/print/downloadPdf/9058778)).
- Driven pixels keep a **remnant voltage** that decays over minutes and
  affects the next update
  ([US 9564088](https://image-ppubs.uspto.gov/dirsearch-public/print/downloadPdf/9564088)).
  Correct "from" states and temperature-matched waveforms keep its effect small.
- Panel makers warn against leaving a panel under high voltage for long periods
  ([Waveshare e-Paper manual](https://www.waveshare.com/wiki/10.85inch_e-Paper_HAT+_Manual)).
- Kobo's own firmware does one full refresh per N page turns, N = 1…6, default
  6 (`numPartialUpdatePageTurns`, found in the stock `libnickel.so`;
  [Kobo user guide](https://www.manualslib.com/manual/689163/Kobo-Ereader.html?page=17),
  [MobileRead](https://www.mobileread.com/forums/showthread.php?p=3434626)).
  KOReader adds its own periodic full refresh the same way
  ([koreader-base#1221](https://github.com/koreader/koreader-base/pull/1221)).

## Settings (`/etc/glyphex.conf`)

| Key | Default | Meaning |
|---|---|---|
| `display.full_refresh_every` | 6 | page turns between flashing refreshes (0 = never) |
| `display.text_waveform` | gl16 | `gl16`; `reagl` is accepted but falls back to GL16 until the PXP REAGL pass exists |
| `display.fast_updates` | 1 | allow A2/DU for black/white content |
| `display.power_off_delay_ms` | 1000 | rails off after this much idle time |

## Diagnostics

- Kernel log: the waveform analysis at boot (`waveform: mode N: ...`), every
  update with its waveform and changed-pixel count, temperature range changes.
- `/proc/display`: waveform per role and its duration at the current
  temperature, update counts per waveform, skipped updates, rail time,
  PXP jobs, LUT clean-ups, promotions to full refresh, refresh latency,
  current ghost debt.
- `WB check` lines in the boot log, for the first 4 updates. Each shows 8
  new pixels and the working-buffer entries before and after the PXP pass.
  After the pass, changed pixels must carry the update's LUT number in
  bits 15:10.
