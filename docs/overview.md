# Ordered Overview — Building GlyphexOS to Stock-Equivalent Capability

Status after 0.1.0 "bring-up": items 1, 3, 4 and 5 done; 6 and 7 implemented and
awaiting the first hardware run; 8 and 9 started (detection only). See
`docs/known-issues.md`.

This is the high-level sequence of work required to reach a fully functioning system with the same core capabilities as the stock Kobo OS. Do the items in order. Each major item should produce something you can verify before moving on.

1. **Backup and extract waveform**  
   Open the device, image the original microSD completely, and extract the length-prefixed E-Ink waveform from the unpartitioned area. Store it and document the exact offset and format. Keep a working original card as fallback.

2. **Serial console**  
   Connect to the UART pads (115200 8N1) and confirm you can see U-Boot output. This is required for all early bring-up and recovery.

3. **Bootloader**  
   Use or port U-Boot (pragmatic choice) so it can load a FreeRTOS kernel image, a simple hardware description, and the waveform into RAM.

4. **Minimal FreeRTOS kernel**  
   Port FreeRTOS to the i.MX6SLL Cortex-A9. Bring up vector table, MMU (or early identity mapping), UART, timer, and basic GPIO. Print a message over serial.

5. **Core HAL**  
   Implement pinmux, GPIO, I2C, SDHC/MMC, interrupt controller (GIC), and the clocks needed by the peripherals. Add a simple memory allocator on top of Newlib. Confirm you can read files from the microSD and talk over I2C.

6. **EPDC display driver**  
   The hardest and most important piece. Initialize the EPDC, load the waveform, implement full and partial updates with the correct modes (GC16, A2, DU, etc.), and provide a clean framebuffer / damage-region interface. Verify image quality against stock.

7. **Input and front light**  
   Cypress Cyttsp5 touch driver (I2C + IRQ). Front-light driver for independent cold/warm control with smooth low-level brightness. Power button and Hall sensor.

8. **Power management**  
   PMIC support for both board revisions, battery reading, and a proper suspend/resume path that reaches deep sleep. Target multi-week standby with front light and Wi-Fi off.

9. **Storage, USB, and Wi-Fi**  
   Robust filesystem on the internal microSD. USB gadget for file transfer. Wi-Fi driver + firmware + minimal networking stack.

10. **Userspace e-reader and application API**  
    Library browser, EPUB/PDF/MOBI/CBZ/TXT/HTML rendering, font engine suitable for 300 ppi, optimized partial page turns, front-light UI, settings, and a clean API so others can write apps. Keep the memory footprint reasonable for 512 MB.

11. **Packaging and recovery**  
    Produce a single flashable microSD image. Add a recovery mechanism (serial or on-screen). Document the flashing procedure. Stress-test suspend/resume, long reading sessions, and low battery.

Once all of the above are working, GlyphexOS has the same core capabilities as the stock Kobo OS (and can be extended further via the application API).
