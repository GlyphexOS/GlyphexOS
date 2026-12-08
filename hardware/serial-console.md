# Serial Console — Kobo Clara HD N249

## Location
Four pads on the PCB. Photos and exact location are documented in:

https://github.com/aartoni/n249/blob/main/serial.md

## Connection
- TX, RX, GND (VCC usually not required if the adapter is 3.3 V tolerant)
- Baud: 115200
- Data: 8N1
- Flow control: none

## Tools
- USB-UART adapter (3.3 V logic)
- minicom, screen, or picocom on the host

## Expected Output
U-Boot banner followed by kernel messages on a stock device. GlyphexOS bootloader and FreeRTOS kernel should produce equivalent early output.

## Safety
Follow the safety notes in the aartoni/n249 repository before soldering. Use temporary contacts if you do not want permanent pins.
