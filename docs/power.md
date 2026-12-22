# Power and Battery Monitoring

`kernel/core/powermon.c` measures battery use continuously and records it.
Bring-up happens without a serial console, so everything lands on the SD card.

## Where to look

| Where | What |
|---|---|
| Boot screen, top right | battery %, icon, and "charging" / "charged" / "USB power" / "~N h left" |
| Power-off screen | battery % at shutdown |
| `/var/log/latest.log` | `power report (...)` blocks after boot, every 10 min and at shutdown; one `sample:` line per minute; `charger:` lines whenever USB is plugged in or out or the charge state changes; `battery N% -> M%` on every percent change |
| `/var/log/power.log` | CSV, one row per minute, kept across boots (rotated to `power.log.1` at 1 MB) — open it in a spreadsheet |
| `/proc/power` | the current full report |
| `/proc/battery` | raw fuel-gauge values |
| `/proc/display` | display activity (updates, rail time) |

## A power report

```
power report (periodic), 2026-12-08 10:15:00, uptime 612 s
battery: 57% (790/1385 mAh), 3899 mV, -74 mA = 288 mW drawn from battery, charger off, ~10 h 40 min left at this rate
since power-on: -1%, -6 mAh in 10 min; energy out 48.0 mWh, in 0.000 mWh
activity over the last 60 s:
  CPU busy 1.2% at 792 MHz; busiest tasks: powermon 0.4% klogd 0.3% touch 0.2%
  wakeups: 1006 interrupts/s: tick 1000/s GPIO5 (touch/power key) 4/s ...
  display: 0 updates, high-voltage rails on 0 ms (0.0% of the time)
  touch: 0 reports; I2C: 3 transfers/s; front light: warm 0 cold 0; Wi-Fi: off; LED heartbeat: on
estimated breakdown (model, see docs/power.md):
  platform idle floor (SoC+DRAM+regulators)   280 mW  96%
  CPU work                                      2 mW   0%
  ...
biggest consumer: platform idle floor (SoC+DRAM+regulators) (~280 mW)
not optimised yet:
  - no low-power idle: ...
```

## Measured vs estimated

**Measured** (exact, from hardware):
- battery voltage, current, remaining/full capacity, percent, temperature
  and charger state (RC5T619 fuel gauge); power = voltage × current;
- CPU busy time, total and per task (FreeRTOS run-time statistics with the
  1 MHz GPT);
- interrupts per second per source (wake-ups);
- time the E Ink high-voltage rails were on, number of display updates;
- touch reports, I2C transfers, front-light level, Wi-Fi power pin, LED state.

**Estimated** (a model, labelled as such everywhere): how the measured
battery power splits between subsystems. Constants, from datasheet and
typical values:

| Item | Assumption |
|---|---|
| CPU work | 200 mW × busy fraction at 792 MHz (scaled with frequency) |
| Display | 120 mW while the TPS65185 rails are on |
| Front light | 0.5 mW per brightness step per LED bank |
| Wi-Fi | 60 mW when the module's power pin is on |
| Touch controller | 4 mW (continuous scanning) |
| LED heartbeat | 10 mW × duty cycle |
| **Platform idle floor** | whatever is left: SoC idle (clocks, PLLs), DRAM, regulators, PMIC |

The model only splits the measured total. It does not replace it. When the
battery is charging the current includes the charge current, so no breakdown
is computed.

## Battery usage (0.14)

*Settings › Power & battery › Battery usage* and the System Monitor's Battery tab
(`kernel/core/energy.c`, `gx.power.usage()`, `/proc/battery_usage`). Every 15 s on
battery the model of the parts (processor, display rails, front light, Wi-Fi, touch,
LED) is scaled to what the fuel gauge measured in that time; what the model cannot
explain is the *standby base* (memory, regulators, SoC idle). Then it is shared out:

| Part | Counted for |
|---|---|
| processor | each task by its run time: a task counts for the package it works for (the owner slot of `vpn.c`, inherited by an app's threads), else for a system part by its name (`display`, `touch`, `wifi`/`tcpip`/`https`... = network, the rest = GlyphexOS) |
| screen | the package in front |
| Wi-Fi | the packages that opened connections in those 15 s, by their number; without any, *Wi-Fi (staying connected)* |
| front light, touch, LED, base | themselves |
| sleep | measured over the whole sleep from the fuel gauge (`powermon_sleep_end`) |

Kept in `/var/lib/glyphex/battery-usage.txt` (every 10 minutes, before sleep and at
shutdown), 24 hourly totals for the chart. It starts again when the reader is unplugged
after charging (at least 5 points more, or 95 %), or with *Start counting again*.
*Running now* (next to it) lists the open and background apps with their memory and share,
the apps that start by themselves (switch: `apps.background.<id>`) and the system
services that cost battery.

## "Not optimised yet" list

Each report checks the hardware state and lists what still wastes power,
biggest first. On 0.1.x this is:

1. **No low-power idle.** The CPU only executes WFI. The i.MX6 WAIT/STOP modes
   (clock gating, DRAM self-refresh, PLLs off) are never used. This is most of
   the ~290 mW idle draw; stock Kobo standby is a few mW.
2. **1000 Hz scheduler tick.** It wakes the CPU 1000 times a second (no
   tickless idle).
3. **All peripheral clock gates on.** U-Boot leaves CCGR0–6 at `0xffffffff`.
4. **No DVFS.** The ARM core stays at 792 MHz even when ~99 % idle.
5. **L2 cache off.**
6. **All PMIC regulators on**, including rails of idle devices.
7. **E Ink PMIC in standby** between updates instead of sleep.
8. **Touch controller scans continuously.**
9. **LED heartbeat** (bring-up indicator; `led.heartbeat = 0` disables it).

Already done in 0.1.1: display rails off 1 s after the last update, unchanged
areas never refreshed, log flushes every 2 s after boot instead of every 250 ms
(warnings and errors still flushed immediately), front light and Wi-Fi off when
unused.

## CSV columns (`/var/log/power.log`)

`time, boot, uptime_s, percent, voltage_mv, current_ma, power_mw, remain_mah,
batt_temp_c, charger, usb, cpu_busy_pct, irq_per_s, epd_updates, epd_rails_ms,
frontlight_warm, frontlight_cold, wifi, est_floor_mw, minutes_left`

`current_ma` and `power_mw` are negative while discharging.


## Deep sleep (0.12)

What the stock firmware does in "suspend", measured by its own kernel as
0.66 mA on this board (the table in `ricoh_suspend_state_sync`, PCB 0x4A).
Sources: the stock kernel, decompressed and disassembled with its symbol
table; the stock device tree; NXP's `pm-imx6.c`.

Four depths (`kernel/arch/suspend.c`):

| Depth | What stops | Battery current |
|---|---|---|
| OFF | as DEEP, and the ARM core loses its power; it comes back through the boot ROM | stock: 0.66 mA; GlyphexOS: **not measured yet** |
| DEEP | 24 MHz oscillator and analog regulators off, PMIC at its sleep voltages, DDR in requested self-refresh with its pins off | not measured yet |
| STOP | clocks and PLLs; oscillator, regulators and voltages stay (all that 0.4–0.11 did) | 15–20 mA (measured) |
| WAIT | only the ARM clock | about 60 mA (measured) |

**The order of things going down (DEEP/OFF):** PMIC sleep voltages written and
read back (`rc5t619_sleep_voltages`: SoC 0.9 V, or 0.975 V if the SoC's own
LDOs are in use; ARM 1.15 V; DDR 1.15 V; 1.8 V rail 1.7 V; every rail stays
on) → CLPCR: STOP, SBYOS, VSTBY, well bias → analog: 2.5 V pull-down,
FET_ODRIVE, SNVS disconnected → CPU state saved, caches written back, MMU off
→ jump to OCRAM (0x905200, `suspend_low.S`) → checksum of the memory → MMDC
self-refresh (MAPSR bit 21, acknowledged in bit 25) → DDR pads off, CKE and
RESET held by IOMUXC GPR2 → bypass counter (RBC) so no interrupt comes while
the regulators fall → WFI. Coming back is the same in reverse; from OFF the
boot ROM jumps to SRC_GPR1 and the whole CPU and GIC state is restored.

**What keeps a failure harmless:**
- The watchdog runs all the time; an alarm services it every 30 s (a few ms
  awake). A reader that cannot wake restarts after at most 70 s.
- After waking, before anything runs from the DDR, the checksum (all of the
  kernel's code the first times, samples after that, and one word in every
  64 KB of the memory) must match. If not, the watchdog resets at once:
  nothing is written to the card from damaged memory.
- **The ladder** (`userspace/init.c`): `/var/lib/glyphex/sleep-level` holds
  the version, the depth and whether it has worked. A new version starts with
  OFF and tries it for 4 s at the first start ("Checking deep sleep after the
  update"), with a 20 s watchdog. A depth that fails is replaced by the next
  safer one (OFF, DEEP, STOP, WAIT) until the next update.
- `pm_check_last_sleep` decides what a failure is, from the watchdog's WRSR,
  the breadcrumb in SNVS_LPGPR and the PMIC's power-off history. An empty
  battery is not a failure. Until 0.11 it was, and the reader then used WAIT
  for good: 79 % to 0 % in 18 hours (logs of 2026-12-15/16).

**Once an hour** the reader comes up for some milliseconds, without screen,
touch or Wi-Fi, reads the battery and logs `asleep for N min: battery P% (X
mAh, V mV), Y mAh used so far, <depth>`. At 2 % or 3.5 V it draws "Battery
empty" and switches off properly. With a charger connected it goes on in
light sleep (charging limit, USB).

**What else must be off.** `wifi_suspend` looks at the module's power, not at
the Wi-Fi switch: a background update check interrupted by the cover used to
leave the radio powered for the whole sleep (about 30 mA instead of 18; log of
2026-12-14). The SDIO pins are released while the module has no power, and the
USB PHY is powered down before its clock is gated.

**Reading the logs:** `deep sleep: trying OFF`, `deep sleep: OFF works on this
reader`, `sleep voltages, as found: ...` (the PMIC's defaults), `N of M wakes
came through the boot ROM`, the hourly lines, and `asleep ... average X mA`.
After a failure: `last step reached: ...` names the step.

**The lock screen sleeps too** (0.12): closing the cover, the power button, 45 s
without a touch (15 s under a closed cover). That includes the first one after
a start and the one after "Lock now".

## Deep sleep, earlier versions

Sleeping (power button, sleep cover or the auto-sleep timer) first draws the
sleep screen, then after 3 s switches off the front light, the touch
controller (HID SET_POWER sleep), Wi-Fi, the LED and the E Ink PMIC, and puts
the SoC into STOP mode (`kernel/arch/suspend.c`): the ARM clock stops, DDR
self-refreshes, only the 32 kHz domain, GPIO wake logic and GPC run. The CCM
settings copy Linux's i.MX6SL standby (STOP_POWER_ON + the 6SL bypass bits +
the ERR007265 workaround). Wake sources: power button (GPIO5_IO08 and the
PMIC's power-key latch on GPIO5_IO11), cover, and an SNVS RTC alarm for the
automatic power off (`power.off_after`).

The stock firmware's suspend-to-RAM also power-gates the ARM core (DSM); that
needs a resume path through the boot ROM and is a later step. STOP mode
already removes the ~290 mW idle floor; the expected draw is a few mW
(weeks of standby). A marker file (`/var/lib/glyphex/sleeping`) reports a
sleep that never woke up at the next boot; `power.deep_sleep = 0` falls back to
light sleep.

**Waking (0.8.1).** Measured on the device (logs 2026-12-11): STOP works for
hours (a 4 h 25 min sleep, 397 watchdog guard alarms, ~15 mA average - far
from the few mW expected: the next power target). But a wake that the code
could not attribute (no GPIO status bit, button already up: "other") sent
the reader straight back to sleep, so a press after a long sleep looked like
nothing happened; people then hold the button and the PMIC cuts the power
after 10 s (power-off history bit 0), and plugging the charger in powers it
on again (power-on history bit 2). Since 0.8.1: every wake that is not the
sleep's own alarm wakes the reader; the power key wakes on both edges; the
reader does not go to sleep while the key is down; the watchdog guard is
15 s / 40 s (was 40 s / 90 s); the wake line logs GPIO5_ISR, the key level
and SNVS_LPSR.

**The real cause (0.8.2).** `gpio_irq_request()` only programs the edge;
the mask bit (GPIO5_IMR) is set by `gpio_irq_enable()`, which the sleep code
never called for the key and the Hall sensor. So the GPIO5 interrupt could
not wake the SoC at all: every wake came from the watchdog guard alarm, which
then found the latched edge or the still-held key. The logs show it exactly:
"woke up after 360 s" = 24 guard periods of 15 s (0.8.1), 15920 s = 398 x 40 s
(0.7.0). A press whose edge did not latch while the clocks were stopped was
lost. Since 0.8.2 the key and the cover are unmasked for the sleep (and
masked again afterwards; the buttons task polls them while awake), and the
power key also reaches the SoC through the RC5T619, like the stock kernel's
`ricoh619-pwrkey` ("PMU: PWR_KEY Wakeup"): PWRIREN bit 0 + INTEN bit 0 let a
press latch in PWRIRQ and pull GPIO5_IO11 (the PMIC interrupt, stock DT
`gpios = <&gpio5 11>`) low until the flag is cleared over I2C. That line is a
level wake source and is also checked at every guard alarm, so no press can
be lost. The wake line says `PMIC key pressed / line low / no / not armed`;
"only noticed at a guard alarm" would mean the interrupt path still fails.

## Battery learning (0.4.0)

`kernel/core/powermon.c` learns what the battery really does:

- `/var/lib/glyphex/battery.dat` (96 bytes, rewritten at most every 15
  minutes and at sleep/shutdown): decayed totals of mAh and hours while awake
  and asleep, capacity estimates, lifetime discharge, charge current.
- `/var/log/battery.log` (one line per awake or asleep period, rotated at
  256 KB): `start,kind,seconds,%start,%end,avg mA,% per hour`.
- `/var/log/power.log` now gets one row per minute only during the first 30
  minutes of a boot, then one every 10 minutes.

The fuel gauge does not count while the SoC is stopped and catches up a few
seconds after waking, so a sleep is accounted 8 s after the wake (two sleeps
in quick succession count as one).

Time left uses the learned average drain once 3 hours awake have been seen
(before that: the smoothed current, marked "learning"). Capacity comes from
counting the charge (mAh) used over discharges of at least 15 % without
charging, divided by the fuel gauge's drop; health = capacity / 1500 mAh
(the Clara HD battery), shown only after 150 % of drops (several
discharges) were measured — until then the battery panel says
"Calculating… (n%)". Equivalent charge cycles = mAh out / capacity.

## Sleep, power-off and the power button (0.6.0)

- (Until 0.11; see "Deep sleep (0.12)".) **Sleep depth** (Settings > Power > Deep sleep mode): *stop* (the default:
  clocks stopped, lowest draw) or *wait* (the core waits, clocks run: more
  draw, for boards where STOP does not wake). If a STOP sleep ever fails to
  wake (the next boot sees it), GlyphexOS switches to *wait* by itself and
  logs it.
- **Breadcrumbs**: every step of going to sleep and waking is written to the
  SNVS general-purpose register, which survives a reset; the next boot logs
  where a failed sleep stopped. The register values before STOP are dumped
  once per boot (`before STOP`).
- **Watchdog guard**: while asleep, WDOG1 is armed (90 s) and the SNVS alarm
  wakes the CPU every 40 s to service it, so a hang in sleep resets the
  device instead of leaving it dead.
- **Power button while asleep**: a short press wakes. Holding it while
  asleep also wakes (it never powers off from sleep - too easy by accident);
  the restart hold (7 s) and the PMIC's emergency power-off (10 s) are
  unchanged.
- **Power-off**: interrupts are cleared and the RC5T619 is told to switch off
  three times; every attempt is logged. If it is still on, the power button
  restarts it.
- **The reading journal**: going to sleep ends the current reading session
  (`reading_pause`), waking starts a new one, so the time asleep never counts
  as reading (see docs/sdk/reading-managers.md).

