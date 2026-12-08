# E-Ink Waveform

The waveform is the single most important binary for display quality. It is
panel-specific: never ship an image without the waveform of the target device.

## Location (verified on this device's card)

- Sector 14335, bytes 0x1F0–0x1FF: Netronix header — magic `ff f5 af ff 78 56 34 12`,
  then the payload size (little-endian u32). On this unit: 2,688,328 bytes.
- Sector 14336 onwards: the waveform payload.

`tools/extract-waveform.sh` copies it to `waveforms/epdc.fw` (git-ignored, proprietary).

## Format

The payload is already in the **i.MX EPDC format** (no WBF conversion needed):

| Offset | Content |
|---|---|
| 0x00–0x2F | 48-byte header (same layout as an E Ink `.wbf` header: checksum, size, serial, run type, FPL platform/lot, mode version, waveform version, type, FPL size, manufacturer code, revision, frame rate, …). `trc` = byte 0x26 |
| 0x30 | `trc + 1` temperature range lower bounds in °C (this unit: 0, 3, 6, … 43) |
| 0x30 + trc + 1 | one checksum byte |
| 0x30 + trc + 2 | waveform tables handed to the EPDC (`EPDC_WVADDR`): a table of 64-bit offsets, one per mode, each pointing to a table of 64-bit offsets per temperature range |

Each (mode, temperature) entry is a 64-bit frame count followed by one
512-byte table per frame. A table holds a 4-bit drive code per (from, to) gray
pair at index `to << 4 | from`, low nibble first (0 = none, 1 = towards black,
2 = towards white). The 256 pairs are repeated 4 times.

**Mode count.** The mode table has room for 12 entries, but only modes 0–7 have
valid tables on this unit (the header's mode-count byte 0x25 says 7, i.e. 0–7). Entries 8–11 point into unrelated data. The loader
validates every table and never lets the EPDC use an invalid mode.

**Mode roles** are detected from the tables at every boot (frames, target grays,
white→white flash): 0 INIT, 1 DU, 2 GC16, 3 (= 4) REAGL, 5 GL16, 6 A2, 7 DU4.
See [display-refresh.md](display-refresh.md) for the measured table and how
each role is used.

Header byte 0x24 ("luts") is 0x04 on this unit: an advanced-algorithm
waveform. As NXP's driver does, the EPDC is then told that working-buffer
bit 8 is the "PTS" flag (`EPDC_WB_FIELD3`).

## How GlyphexOS uses it

`drivers/epdc/waveform.c` reads it from the raw card area at boot (it is not in
the filesystem), validates the header and mode table, copies the tables into
uncached DMA memory and programs `EPDC_WVADDR`. The panel temperature from the
TPS65185 thermistor selects the temperature range (`EPDC_TEMP`).

## Why it matters

A wrong or missing waveform produces heavy ghosting, wrong gray levels, slow or
failed updates and potential long-term panel stress.
