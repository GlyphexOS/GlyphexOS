# How GlyphexOS is put together

A tour for people who want to find their way around the code.

## From the power button to the library

1. The **boot loader** of the stock firmware (U-Boot, sector 2 of the card) starts
   as always. It reads 4.5 MiB from sector 2048 and jumps there. In the stock
   firmware that is Linux; here it is the GlyphexOS kernel, wrapped as an ARM
   zImage.
2. **`boot/`** sets up the stack, the MMU and the caches and calls `kmain`.
3. **`kernel/core`** starts the clock, the log, the SD card and the file system, then
   every driver in turn. Each one writes what it found to the log, and from
   the first lines on the log is also written straight to the card, so a
   hang still leaves a trace.
4. **`userspace/init.c`** shows the boot menu or the lock screen and starts the
   home manager. From then on everything you see is drawn by packages written
   in Lua; the system itself only draws the boot menu, the lock screen, the
   update screen and the messages while it goes to sleep.

## The parts

**Kernel.** FreeRTOS schedules tasks; newlib is the C library. Between them and the
rest sits a small VFS with mount points: ext2 on the card, `/dev`, `/proc`.
Programs use `open`, `read`, `printf`, `errno` as they would anywhere.

**Display** (`drivers/epdc`, [display-refresh.md](display-refresh.md)). The panel needs a
waveform: tables that say which voltages to apply, frame by frame, to get a
pixel from one gray to another at a given temperature. They are made for each
batch of panels and come from your own card. A refresh policy looks at what
changed and chooses between fast black-and-white updates, gray ones and
full flashes, and keeps count of the ghosting that builds up.

**Power** ([power.md](power.md)). While you read, the processor stops between page
turns. When the reader sleeps, the memory refreshes itself and nearly everything
else loses power. The clock chip can wake it for an alarm.

**Wi-Fi** ([wifi.md](wifi.md)). A driver for the RTL8189FS and an 802.11 station with WPA2
written for it, lwIP for TCP/IP, Mbed TLS for encryption, and a WireGuard tunnel
([vpn.md](vpn.md)).

**Processes** ([sdk/architecture.md](sdk/architecture.md)). Every app is a Lua state with
its own memory limit, event queue and task. An app that crashes or hangs is
stopped and the one below it comes back. Compiled code in a package is loaded
like a shared library ([sdk/native.md](sdk/native.md)).

**Documents.** `userspace/doc` opens the formats and hands out chapters or rendered pages.
What they look like is up to the reading manager.

**Text.** HarfBuzz shapes it and SheenBidi orders it, so Arabic, Hebrew or
Hindi come out right everywhere. Missing characters come from the Noto fonts.

**Built-in packages.** Atrium is the home screen, Lectern the reading app; the App
Store and the first-start setup complete the set. They use the same API as
everything else and can be replaced.

## Working on it

Most of the interface can be developed on a PC with the simulator
([sdk/simulator.md](sdk/simulator.md)), which runs the same code with the hardware
replaced. The kernel also boots in QEMU far enough to test the file system,
crashes and the way into sleep. What is left needs the reader, and the log on
the card: [building.md](building.md) explains where to look.
