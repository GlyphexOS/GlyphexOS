# Known Issues & Hard Problems

## 0.4.2 — fixes after the 0.4.1 hardware run

- **Wi-Fi**: 0.4.1 got the chip running (firmware started, real MAC from the
  eFuse) but heard no networks and pegged the CPU. The receivers were never
  switched on (the vendor's `BBTurnOnBlock_8188F` sets register 0x800 bits
  24/25 after the baseband table); the 20 MHz setup, LC calibration of the RF
  synthesizer, interrupt mask and other post-table steps were missing. Block
  reads of baseband registers time out on this chip, so every channel change
  waited 2 s in a busy loop: baseband reads now use byte transfers, and the SD
  host driver sleeps instead of spinning while it waits. Scans log how many
  frames arrived and dump the receive registers if none did.
- **Charging display**: "charging" now comes from the PMIC charge phase or
  current actually flowing in (not from the cable alone, which kept showing
  charging after a computer stopped supplying power); the battery is read
  every 2 s while plugged in and right away on plug/unplug; the first 8 s
  after plugging in show charging while the PMIC starts.
- **Charge safety and limit**: the PMIC stops at 100 % by itself; charging is
  also paused above 45 C / below 0 C, and optionally at 80 % (Settings >
  Power & battery > Charging limit). The battery panel says why it is paused,
  shows "Time to full" while charging and "Calculating…" instead of a dash.
- **Power button**: hold 2 s and release = power off; keep holding to 7 s =
  restart (a banner explains it after 2 s).

## 0.4.1 — fixes after the first 0.4.0 hardware run

- **Wi-Fi never started**: the driver sent a multi-byte SDIO transfer (CMD53)
  before the chip's MAC was powered; the chip never delivered the data and
  every later CMD53 timed out, so the firmware download failed dword by dword
  (~150 s per try, 100 % CPU, 51 000 log lines). Now, like the Realtek driver:
  byte transfers (CMD52) before power-on and below register 0x100, an SDIO
  abort after a failed CMD53, the vendor's CMD52/CMD53 power-on check before
  the firmware download, fail-fast downloads, rate-limited logging.
- **Wi-Fi switch showed on while nothing worked**: the switch now turns itself
  back off with the reason when the radio cannot start, extra taps no longer
  queue up, and the icon distinguishes off / starting / on without a network /
  connected. Switching on with no saved network opens the network list.
- **No charging**: GlyphexOS never enabled the PMIC charger (the stock driver
  enables it and sets the USB input current after detecting the charger
  type). Charging is now enabled at boot, USB input is 500 mA for a computer
  and 1 A for a wall charger, and the cable / charge-status line (GPIO5_15)
  update the battery icon at once.
- **USB drive not usable on the PC**: transfers were queued up to 64 KB in one
  descriptor (the controller allows 16 KB, 15-bit count), so large reads were
  corrupt and the PC reset the device every 0.4 s. Also the command endpoint
  was flushed and re-primed every 200 ms. Both fixed.
- Settings > Computer connection had no icon.

## 0.4.0 (atelier) — what is new and what is unverified

- **Verified in the simulator / on the PC**: one Reading settings page owned by
  the chosen reading manager; reader menu with a Back button (top right),
  clock, Wi-Fi, front light and battery; the always-visible status bar and its
  six configurable slots; highlights, notes (text, page, chapter, book),
  bookmarks and favourites; dictionary look-up (WordNet, real files); the
  on-screen keyboard; the Notes app; the Sketchpad gallery; System Monitor
  live view; Wi-Fi settings with simulated networks; the FTP server (curl);
  WPA2 crypto (test vectors).
- **Written but not yet run on the device**: RTL8189FS driver and 802.11
  station (docs/wifi.md has the log lines to look for), lwIP, USB mass
  storage, deep sleep (STOP mode), touch controller sleep, battery learning
  on real discharges. Expect the first hardware run to need fixes from the logs.
- **Wi-Fi limits**: WPA2-Personal (CCMP) and open networks; no WEP, WPA1/TKIP,
  WPA3 or enterprise; 2.4 GHz channels 1–13; fixed 24 Mb/s data rate with
  hardware fallback; no 802.11 power save while connected (switch Wi-Fi off
  when not needed).
- **USB**: exports the ext2 root partition: Linux reads it directly,
  Windows/macOS need an ext2 driver (or use FTP). After the computer ejects
  the card the home manager restarts.
- **Deep sleep** is STOP mode, not the stock firmware's power-gated DSM yet.
- **Highlights** work in reflowable books (EPUB, MOBI, FB2, TXT, …); in PDFs
  and comics pages can be bookmarked and noted, not highlighted.

## 0.3.0 (reading) — limits to know

- **Reading**: Lectern has no dictionary, highlights, notes or full-text
  search yet. Bookmarks, table of contents, links and series work.
- **PDF**: Type 1 font programs (FontFile) are drawn with metric-compatible
  stand-ins (Liberation Serif / Sans / Mono) at the PDF's own widths, so the
  text is right but the typeface may differ. JPEG 2000 (JPX) and JBIG2 images
  show as light boxes. Shadings are not drawn; even-odd fills are drawn like
  non-zero fills; clipping is rectangular (the bounding box of the clip
  path). Encrypted PDFs open when they have an empty user password (RC4 and
  AES-128); AES-256 (PDF 2.0, R6) is not supported. Files are read into memory:
  PDFs larger than 160 MB are refused.
- **CBR**: only pages stored without compression can be read (most comics);
  pages packed with RAR compression need converting to CBZ.
- **AZW3 (KF8-only)**: read in a simplified mode (text and images in reading
  order, internal links dropped). MOBI and files with a MOBI 6 part are fine.
- **DRM**: protected books (Kindle, Adobe) cannot be opened.
- **Embedded fonts of EPUBs** are not used (the user's reading font is); the
  book's other styles are (unless *Publisher styles* is off).
- **Kernel size**: 4.55 MB. The image now writes an NTX header with the
  kernel size at sector 2047, which the Netronix U-Boot uses to load the
  whole kernel (without it, it loads exactly 9216 sectors = 4.5 MiB). Up to
  6.29 MB fit before the waveform.

## 0.2.0 (platform) — limits to know

- ~~Reading books is not implemented yet~~: done in 0.3.0 (Lectern).
- **Kernel size**: the kernel is about 4.4 MB (Lua, fonts, image decoder).
  The stock U-Boot loads it using the size in the zImage header. The stock
  kernel (4.57 MB) proves loading works up to that size. Before the kernel
  grows past that, move the fonts to the file system or test a larger kernel
  first.
- **Sleep is not deep sleep**: the screen and front light switch off, but
  the SoC keeps running (≈290 mW). See docs/power.md.
- **Packages are not sandboxed** from each other (API level 1, open
  system). Permissions in the manifest are informational.
- **REAGL** text waveform needs the PXP "reagl" pass (not implemented). The
  setting falls back to GL16.
- ~~Root partition is 256 MB~~: fixed in 0.3.0. The kernel now reads the
  card's size (CSD) without resetting the card, and grows the root partition
  and the ext2 file system to the whole card on first boot (`ext2_grow`,
  checked with e2fsck by `make -C tools/tests ext2`); `tools/flash-sd.sh`
  grows it on the PC already.
- `power.log`'s first row could contain garbage (buffer overflow) and the
  time-left estimate jumped between readings; both fixed in 0.2.0 (larger
  buffer, smoothed current).

## Fixed in 0.1.2 (after the second hardware run)

- Inverted image (light text on dark), old text never erased, overlapping
  garbled text after a few updates, power-off screen unreadable. Cause: the
  EPDC was run in its internal working-buffer mode. The stock kernel instead
  uses NXP's standard mode, with the PXP waveform engine building the working
  buffer, and fresh LUT numbers with clean-up. GlyphexOS now does the same
  (docs/display-refresh.md). This path runs on real hardware for the first
  time in 0.1.2. If it fails, the log has PXP register values and `WB check`
  lines.

## Fixed in 0.1.1 (after the first hardware run)

- Text drawn after the first screen was garbled: every update used DU (black/
  white only) on anti-aliased gray text. Now a refresh policy picks the
  waveform from the content (docs/display-refresh.md).
- The waveform header claims 12 modes, but only 8 are valid; modes 8–11 are
  now never used.
- Touch stopped working after an I2C read error (the controller held the bus);
  the driver now resets the controller and recovers. The I2C data-byte timeout
  was raised from 3 to 10 ms (clock stretching).
- A calibration from mis-hit taps was saved and broke the touch mapping;
  implausible calibrations are now rejected.
- RTC year read as 2126 (century bit misread), which also gave files 1990 dates.
- The last log lines before power-off were not written.

## Bring-up (0.1.0) — expected to need adjustment after the first hardware run

- **EPDC update path.** The EPDC is driven in its internal working-buffer mode
  (update buffer = 8-bit gray); confirmed working on hardware in 0.1.0.
- **Screen orientation** (`display.rotation`) is a best guess (`cw`); the stock
  firmware rotates in software, so the panel's native orientation is not known yet.
  Change it in `/etc/glyphex.conf` (no rebuild needed).
- **Touch orientation** defaults to the usual Kobo mapping (swap X/Y, mirror X); the
  touch test calibrates it from two taps and saves the result.
- **VCOM** is left as stored in the TPS65185 (same as the stock kernel on this board,
  whose HW CONFIG has no VCOM value). Contrast tuning may need it later.
- **USB and Wi-Fi** are only detected (controller/PHY identity, VBUS; SDIO
  enumeration of the RTL8189FS) and then powered down. No USB gadget or Wi-Fi stack yet.
- **No suspend/deep sleep yet.** Idle uses WFI; the EPD rails and front light are
  switched off when unused, but standby current is far from stock: about
  290 mW measured at idle (74 mA at 3.9 V). docs/power.md lists the causes
  in order (no WAIT/STOP mode, 1000 Hz tick, all clocks on, no DVFS, ...);
  every power report on the card repeats that list with live values.
- The L2 cache (PL310) is kept off; enabling it needs outer-cache maintenance.
- Partition 1 is 256 MiB; the rest of the card is left unpartitioned for now.

## General

- Waveform is panel-batch specific. A single waveform may not be optimal for every unit.
- Two board revisions with different PMIC wiring. GlyphexOS reports the regulators
  but does not change any of them.
- EPDC programming is complex. Partial-update region tracking and waveform mode
  selection need careful tuning to match stock quality.
- Deep sleep current must be measured on real hardware.
- Realtek Wi-Fi firmware and driver bring-up is non-trivial.
- USB gadget + charging while suspended requires careful PMIC coordination.
- Early documentation mentioned an MSP430 front-light controller: the Clara HD has none
  (the LM3630A is driven directly over I2C).
