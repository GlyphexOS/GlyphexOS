# Hardware Reference — Kobo Clara HD N249 (GlyphexOS)

Everything here was verified against this device's own stock firmware (the
device tree U-Boot passes to the kernel, the decompressed stock kernel and the
raw boot area — see `stock-firmware/README.md`) and agrees with mainline
`imx6sll-kobo-clarahd.dts` / `e60k02.dtsi`.

## SoC

- NXP i.MX6SLL, 1× Cortex-A9 (r0p?, VFPv3-D32 + NEON), up to 1 GHz
- GIC (PL390) at 0x00A01000 (distributor) / 0x00A00100 (CPU interface)
- PL310 L2 cache at 0x00A02000 (GlyphexOS keeps it disabled for now)

## Memory map (used by GlyphexOS)

| Range | Use |
|---|---|
| 0x80000000–0x807FFFFF | free (U-Boot area at boot) |
| 0x80800000– | kernel image (U-Boot `loadaddr`), then .bss, stacks, heap |
| 0x83000000 | U-Boot's device tree at entry (parsed before the heap grows) |
| heap – 0x9BFFFFFF | newlib heap (≈440 MB) |
| 0x9C000000–0x9FFFFFFF | uncached DMA region (waveform, EPDC buffers) |

## Peripherals and addresses

| Block | Base | Notes |
|---|---|---|
| UART1 | 0x02020000 | console, 115200 8N1 (J4) |
| GPT | 0x02098000 | 1 MHz free-running from the 24 MHz crystal: uptime + RTOS tick |
| GPIO1–6 | 0x0209C000 + n·0x4000 | |
| WDOG1 | 0x020BC000 | serviced if U-Boot enabled it |
| CCM / ANATOP | 0x020C4000 / 0x020C8000 | |
| USBPHY1 | 0x020C9000 | |
| SRC | 0x020D8000 | reset reason (SRSR) |
| IOMUXC | 0x020E0000 | |
| PXP | 0x020F0000 | waveform engine (WFE-B, "V3P") builds the EPDC working buffer (`drivers/epdc/pxp.c`) |
| EPDC | 0x020F4000 | IRQ 129 |
| USB OTG1 | 0x02184000 | |
| uSDHC2 | 0x02194000 | internal microSD (boot + root) |
| uSDHC3 | 0x02198000 | Wi-Fi (SDIO) |
| I2C1/2/3 | 0x021A0000 / 0x021A4000 / 0x021A8000 | 100 kHz |
| OCOTP | 0x021BC000 | unique ID, thermal calibration |

## Board devices

| Device | Bus / pins | Notes |
|---|---|---|
| Ricoh RC5T619 PMIC | I2C3 @ 0x32, IRQ GPIO5_11 | regulators, charger, fuel gauge, RTC, power-off |
| TI TPS65185 E-Ink PMIC | I2C2 @ 0x68 | PWRALL GPIO2_14, WAKEUP GPIO2_7, PWRUP GPIO2_8, VCOM_CTRL GPIO2_3, PWRGOOD GPIO2_13, nINT GPIO2_9 |
| Cypress TT21000 touch (cyttsp5) | I2C2 @ 0x24 | IRQ GPIO5_6 (low = report pending), reset GPIO5_13 (active low). Some E60K02 boards have a FocalTech @ 0x38 instead |
| TI LM3630A front light | I2C1 @ 0x36 | enable GPIO2_10; bank A = warm, bank B = cold. **No MSP430 on this board.** |
| Realtek RTL8189FS Wi-Fi | uSDHC3 (SDIO) | power GPIO4_29 (high), reset GPIO5_0 (low) |
| Power button | GPIO5_8 | active low |
| Hall (cover) sensor | GPIO5_12 | active low = cover closed |
| White LED | GPIO5_7 | active low |

## Display

- E Ink Carta 6", 1448×1072 native scan order (the long side is the scan line), 16 gray levels
- Stock panel mode "PENG060D" (recovered from the stock kernel's EPDC mode table):
  85 Hz, pixel clock 80 MHz (PLL3 480 MHz ÷ 6), left/right margin 16/102, upper/lower 4/4,
  hsync 28, vsync 2; TCE: vscan holdoff 4, SDOED 10/20, SDOEZ 10/20, GDCLK_HP 562,
  GDSP 662, GDOE 0, GDCLK 225, 3 source-driver chip enables
- Waveform: see `docs/waveform.md`
- VCOM: kept as stored in the TPS65185 (the stock kernel only overrides it from HW CONFIG,
  whose VCOM bytes are 0 on this board)
- TPS65185 sleep: WAKEUP (GPIO2_7) low = SLEEP. In SLEEP the chip does not answer on I2C,
  ignores PWRUP, resets its registers, and releases PWRGOOD, which then **reads high**.
  After deep sleep WAKEUP must go high again and the power sequence be rewritten before
  the next update (`tps65185_wake()`); up to 0.9.3 it never was, and the screen stayed
  dead after every long sleep while the log said "rails up in 2 us". Real rails take ~24 ms.
- Orientation: the stock UI rotates in software; GlyphexOS uses `display.rotation` in
  `/etc/glyphex.conf` (portrait `cw` by default)

## SD card layout (stock and GlyphexOS)

| Sector | Content |
|---|---|
| 0 | MBR |
| 2 | U-Boot (i.MX IVT image) |
| 1023/1024 | NTX header / HW CONFIG v3.0 (board description, 110 bytes) |
| 1029/1030 | NTX header / MCU firmware blob (unused on this board) |
| 1285/1286 | NTX header / device tree U-Boot passes to the kernel |
| 1536 | U-Boot environment (`bootcmd` → `load_ntxkernel`, `bootz 0x80800000`) |
| 2048 | kernel (plain ARM zImage; GlyphexOS puts its image here) |
| 14335/14336 | NTX header / E-Ink waveform (2.6 MB) |
| 49152 | partition 1 (stock: ext4 rootfs; GlyphexOS: ext2 root, 256 MiB) |

The "NTX header" is the last 16 bytes of the preceding sector: magic
`ff f5 af ff 78 56 34 12` followed by the 32-bit little-endian payload size.

## Debug

- UART1 115200 8N1 on J4 (see `hardware/serial-console.md`)
- Without serial: the log on the SD card (`/var/log/latest.log`) and the white LED
  (solid = kernel started but hung early; double blink every 2 s = running)
