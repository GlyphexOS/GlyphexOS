# Known Issues & Hard Problems

## 0.12.0 - the new deep sleep has not run on a reader yet

Written from the stock kernel's register sequence and tested in QEMU (the
whole way down and back, with the loss of the CPU's state simulated). QEMU has
no power gating, DDR self-refresh or PMIC, so the electrical part is proven
only by the first start on a device: look for `deep sleep: OFF works on this
reader` or, if a depth failed, `deep sleep: OFF failed on this reader, using
DEEP` and `last step reached`. The real current is in the hourly `asleep for`
lines. If it is well above 1-2 mA, the next suspects are the rails the stock
firmware switches off in suspend and GlyphexOS keeps on (LDO1, 3, 5, 7, 8,
DCDC3) and its M/F mix power gating.

## 0.5.0 — the first 0.5.0 build did not boot (screen stayed off)

U-Boot loads a fixed 9216 sectors (4.5 MiB) of the kernel. Since 0.3.0 the
image builder wrote an NTX size header at sector 2047 believing U-Boot read it;
the stock card has no such header and no kernel above 4.5 MiB had ever been
booted. 0.4.7 was 4,716,200 bytes, 2.4 KB under the limit. The native library
export table (+94 KB) pushed `.data` and `.init_array` past it: the early log
showed a prefetch abort at a garbage address called from `__libc_init_array`.

Fix: the kernel no longer embeds its 2.7 MB copy of the waveform (the
fallback when the card cannot be read is now U-Boot's own copy in RAM,
`waveform_p=`/`waveform_sz=` in the boot arguments), so it is 2.1 MB; `make`
and `mksdimage.py` refuse kernels over 4.5 MiB; and kmain checks an end-of-image
marker and stops with a clear message if the image arrived incomplete.

## 0.5.0 — library refresh, Wi-Fi wording, the browser

- **New books over FTP stayed invisible until a restart.** The FTP server
  rescanned ~/Books itself, from its own task, only after the computer
  disconnected (FileZilla stays connected), and nobody told the home
  manager, whose list was a copy made at start-up. Worse, that scan could
  replace the library arrays while Atrium was reading them. Now the FTP
  server only sends a `library` event (2.5 s after the last upload, while
  still connected) and the foreground home manager rescans in its own task.
  Library header: a refresh button; Settings > Storage: Refresh library.
- **Wi-Fi wording.** Between scanning and connecting the state briefly was
  "disconnected" ("On, no saved network in range") and scans while connected
  recorded no networks at all (frames were only parsed in the `scanning`
  state), so the Networks list emptied right after connecting. Scans now keep
  the old results until they finish, the status says what is happening
  (`step`), and failed automatic retries no longer pop up a toast every 30 s.
  A router that stays silent after message 2 of the handshake almost always
  means a wrong password; it is now reported as such.
- **The browser engine was first linked into the kernel** (there was no way
  for a package to carry native code). Apps are files on the card, so 0.5.0
  now has a native library loader: the engine is the Browser package's
  `lib/web.so` (docs/sdk/native.md) and the kernel has no browser code.
- **Browser limits**: no JavaScript, no Cloudflare challenge, no WebP/AVIF,
  TLS 1.2 only. See docs/browser.md. Unverified on hardware when written:
  entropy (timing jitter), lwIP select/non-blocking connect, the 64 KB loader
  stack (layout recursion is bounded at 90 levels, ~500 B each).

## 0.4.7 — received frames were 4 bytes short

0.4.6 showed the join working on the air: every authentication request left
the chip (TX pages back at once) and the AP answered each one within
milliseconds ("management frame subtype 11 to us"). The receive path cut 4
bytes off every frame for an FCS that is not there (RCR has no APPFCS, as in
the stock driver), so the 30-byte answer arrived as 26 bytes and failed the
length check. Beacons only lost the end of their IEs, so scanning worked.

## 0.4.6 — joining a network

0.4.5 found networks (receive works) but "The access point does not answer"
to authentication. From the stock driver (join path run in the emulator,
phydm disassembled):

- **Beacon function on as a station**: before authenticating we set
  BCN_CTRL bit 3 (EN_BCN_FUNCTION), an AP/ad-hoc feature that starts the
  chip's beacon/TBTT logic. The stock join (hw_var_set_mlme_join) never does:
  join start = BSSID, MSR station, RXFLTMAP2, RCR, retry limit 0x0707; join
  done = clear DIS_TSF_UDT, retry 0x3030.
- **No dynamic gain control**: the stock ODM watchdog (every 2 s) reads the
  false alarm counters and moves the initial gain (DIG, 0x1E..0x2A before a
  link, RSSI-based when linked) and the CCK detection threshold (0xA0A: the
  table leaves 0x03). Ours stayed at maximum sensitivity: false alarms keep
  carrier sense busy and our frames wait. Ported (wl_dm_watchdog).
- The log now shows, per authentication attempt, the TX queue before and
  20 ms after sending (pages back = the frame left the chip) and how many
  frames from the AP / to us were heard.

## 0.4.5 — the real Wi-Fi bug: SD host PIO overrun

The 0.4.4 log gave it away: after the first scan, register 0x800 read back
0x0DF00140 and RCR 0x01807C0C - values we had written to the RF write port
0x840, so writes were landing one transfer late in other registers.

- `drivers/mmc/usdhc.c` moved PIO data in fixed 16-word chunks. A transfer
  that was not a multiple of 16 words (every Wi-Fi TX frame, e.g. a 100-byte
  probe request = 25 words) pushed 32 words; the extra 7 stayed in the
  controller FIFO and went out at the start of the next SDIO write. From the
  first probe request on, every register write was shifted into the next
  register (baseband, RCR, RF), and block reads stalled ("CMD53 read ...
  timed out" since 0.4.1). Init only uses 4-byte and 4 KB transfers, so it
  always looked right. Chunks are now the largest divisor of the block <= 16
  words. SD card blocks (512 bytes) are unchanged.
- Baseband reads use CMD53 again, as in the stock driver.
- The 0.4.2-0.4.4 baseband counters (CRC errors etc.) were read after the
  corruption and meant nothing.

## 0.4.4 — Wi-Fi checked register by register against the stock driver

The 0.4.3 log showed the radio receiving (163 OFDM frames) but decoding none
(all CRC errors), and transmit pages never coming back. Kobo's 8189fs.ko was
run in a CPU emulator against a fake chip and its register writes diffed
with ours (docs/wifi.md, "Checking the driver against the stock one"):

- **RF filter at 40 MHz**: the RF table leaves RF 0x87 = 0x25 / 0xDF = 0x180;
  the stock driver sets 0x87 = 0x65, 0x1C = 0, 0xDF = 0x140, 0x1B = 0xC6C for
  20 MHz on every channel change. Ours never did.
- **Wrong chip cut**: table conditions ignored the cut, so this cut-B chip got
  the cut-A RF gain values (RF 0x35/0x36/0x51/0x53).
- TX pages ran into the firmware's reserved pages (0xF5 instead of 0xF0);
  CR lacked the calibration timer; RX aggregation, RRSR, rate masks,
  beacon/TBTT, EDCCA/adaptivity (0x524, 0x908, 0x652) and NHM registers
  differed; spur notch on channels 5-8, 11, 13, 14 and scan gain 0x1E added.
- TX: free pages are 16-bit fields (0x20/0x24/0x26) plus OQT at 0x2A - we read
  the wrong bytes; the descriptor now matches rtl8188f_update_txdesc.
- Not ported: IQ calibration (the chip keeps its default IQ matrix).

## 0.4.3 — fixes after the 0.4.2 hardware run

- **Kernel panic at boot with Wi-Fi left on**: the boot applies saved
  settings before the Wi-Fi manager exists; switching Wi-Fi on reset its
  not-yet-created command queue (FreeRTOS assertion, queue.c:311). The switch
  is now only remembered until the manager starts. (This is what the "restart
  caused a panic" report was: the restart itself worked.)
- **Restart by holding the power button**: the PMIC's own long-press power-off
  was set to 4 s by the boot loader (PWRONTIMSET 0x3b), so it cut the power
  before GlyphexOS's 7 s restart. It is now 10 s: still the emergency off for
  a frozen system, but after the restart.
- **Wi-Fi hears nothing**: compared with the stock 8189fs.ko (disassembled):
  the BB/RF enable register was written 0xE3 (older Realtek chips) instead of
  0x17, RF register 1 was not set, the RF 3-wire interface was not enabled
  while the RF table was written, the crystal trim from the eFuse was never
  applied and, most likely the main problem, the antenna / T-R switch pins
  (rtl8188f_InitAntenna_Selection: 0x38, 0x40, 0x4C, 0x64, 0x930, 0x944) were
  never routed. All are now done in the vendor order; RF registers are read
  back, TX waits for free pages, and a scan that finds nothing logs the RF
  state and the baseband CCA/CRC counters (did the radio hear energy at all).
- **Reader**: the "Go back" button is gone; Back is at the top left; holding
  a word while the menu is open selects it; drag after holding to select a
  passage (Look up is greyed out for more than one word); the star and close
  icons are centred (icon-only buttons were 7 px off); font size, darkness
  and line spacing are sliders, the font a list, margins one tap; dark mode
  covers the reader's menus, dialogs, lists and keyboard.
- **Manga**: comics in a Manga folder read right to left on "Automatic";
  the View panel has a "Read right to left (manga)" switch; the series page
  shows the first page of the chapter to continue (its cover was never
  loaded).
- **Sketchpad**: a Refresh button (full refresh against eraser ghosts).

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
- **Deep sleep** was STOP mode until 0.11; since 0.12 the stock firmware's DSM (docs/power.md).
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

## 0.6.0

- **Matrix**: tested against a local Synapse (sign-in, encrypted direct
  messages both ways, repair of a broken Olm session, emoji verification
  between two devices). Not yet tested against Element on the device;
  this device's new room keys are not uploaded to the server's key backup
  (other devices get them by key sharing).
- **Downloads**: no µTP, no IPv6 peers, no protocol encryption; files over
  2 GB are refused. The device must stay awake to download (on by default).
- **Browser**: DDoS-Guard's check passed against a local copy of its
  script; not tested against the live service. Fingerprint-heavy checks may
  still refuse it.
- **Bible**: whole Bibles in Hebrew or Arabic are laid out left to right.
- **Reading statistics** start with this version: sessions before it are
  unknown; books already marked finished count on the day they were last read.

## 0.6.1

First device run of 0.6.0 (2026-12-10) and what changed:

- **Bible did not open**: its native library was built as `lib/bible.so`
  but loaded as `require("biblecore")`. Now `lib/biblecore.so`.
- **Fuel gauge lost for the rest of the boot** (boots 2 and 4, ~2 min in,
  while charging): one timed-out I2C3 read left the PMIC holding SDA, and
  every later read failed - the battery level froze and the log got 1200
  warnings. The I2C driver now frees a stuck bus (9 SCL pulses + STOP on
  the pads as GPIO3_IO21/22, then the I2C mux again) and logs what it
  found; the gauge warning is logged once per streak. Not yet verified on
  the device: check the log for "bus recovery".
- **Apps**: the system top bar (Back, clock, notifications, Wi-Fi, light,
  battery) is now shown above every app; Back closes the app.
- **Keyboard**: no gray keys, readable shift/123 at once, flash clean-up
  after bursts of typing, a hide key; screens under the editor (web page,
  chat) can no longer draw over it.
- **Sleep screen** no longer shows the battery level: it was the level at
  the moment of falling asleep and could not be kept up to date without
  waking from deep sleep.

## 0.7.0

- **System updates**: tested on the host (tools/tests/update_test.c on the real
  ext2/VFS code, including a power cut after the commit) and in the simulator;
  not yet on the device. A power cut during the ~1 s kernel write can leave the
  card unbootable (re-flash it; user files are not affected).
- Each update downloads the whole system (~21 MB): no delta updates yet.
- **App Store**: the official repository (GlyphexOS/apps) has to be published
  from the GlyphexOS/apps repository before devices can install apps; a card
  flashed with this image has no apps until then.
- **Home folder name**: chosen once in the first-start setup. Paths written for
  /home/reader keep working (the VFS maps them); a few help texts in apps still
  say /home/reader.
- **DDoS-Guard**: the JS check still fails on the device (see docs/browser.md);
  its picture CAPTCHA can be solved in the page instead.
- The I2C3 bus recovery worked on the device (0.6.1 logs: SDA held low, freed
  with 4 clock pulses). The charger flip-flopping between "power connected" and
  "on battery" every few seconds (0.6.1 logs) is not explained yet.

