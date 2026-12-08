# Front Light Driver (ComfortLight PRO)

## Hardware
- TI LM3630A on I2C1 @ 0x36, enable GPIO2_IO10
- Bank A = warm LEDs, bank B = cold LEDs (there is no MSP430 on the Clara HD)
- Implemented in `lm3630a.c` (init, per-channel brightness, self test)

## How brightness and colour work (like the stock firmware)

The stock Kobo kernel does not split one brightness value between the two
LED banks. The factory measures every panel and stores the result in the
**NTX firmware blob** on the SD card (sector 1030, 9474 bytes; U-Boot also
passes it to Linux as `ntxfw_p`). For the Clara HD it holds 11 colour tables
(`E60K02_ED060KH6_2fl_tab`, T0 = warm bank only ... T10 = cold bank only),
each with a brightness code for bank A and bank B for every percentage 1–100,
calibrated so every colour has the same perceived brightness. The kernel
writes those codes with both banks in **exponential** mapping mode, full-scale
currents 8 (A, warm) and 3 (B, cold), boost register 0x63.

GlyphexOS does exactly the same (`fl_curve.c` parses the blob,
`lm3630a.c` programs the chip), and interpolates between neighbouring colour
tables so the warmth slider stays continuous (0–100 instead of the stock 11
steps). If the blob is missing or damaged, a fitted model of the stock
tables is used and the log says so. The source of the format is the Kobo GPL
kernel (`arch/arm/mach-imx/ntx_firmware.h`, `drivers/video/backlight/lm3630a_bl.c`).

The log shows the tables found at boot:

    frontlight: stock calibration "E60K02_ED060KH6_2fl_tab_180115": 11 colour tables, default currents A=8 B=3
    frontlight:   T0: 1% A=55 B=0, 50% A=199 B=0, 100% A=249 B=0

and every change at debug level (`level 45% warmth 30% -> warm BRT .. cold BRT ..`).

## Required Features
- Independent brightness for cold and warm channels
- Smooth ramping
- Ability to reach very low brightness levels
- Optional automatic color-temperature schedule based on time of day

Study existing register-level paths (KOReader, mainline kernels) for understanding, then implement cleanly against the I2C register map in C or C++.
