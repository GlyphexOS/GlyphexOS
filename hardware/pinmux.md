# Pinmux Reference

GlyphexOS takes its pin configuration from this device's **stock device tree**
(read from the original card's boot area). `tools/gen_pinmux.py` decompiles it
and generates `drivers/soc/pinmux_clarahd.c`; every pin was cross-checked
against the mainline pin-function names (`imx6sll-pinfunc.h`) and agrees with

https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/arch/arm/boot/dts/nxp/imx/imx6sll-kobo-clarahd.dts

Groups applied at boot: hog, UART1, I2C1-3, uSDHC2 (SD), uSDHC3 + Wi-Fi power,
EPDC data/control, TPS65185 control, touch IRQ/reset, LM3630A enable, RC5T619
IRQ/charger, LED, power key + Hall sensor, USB OTG ID.

Board pins by function are listed in `docs/hardware.md` and `include/glyphex/gpio.h`.

Do not invent pin assignments. Regenerate the table from the stock DTB if needed:

    tools/gen_pinmux.py > drivers/soc/pinmux_clarahd.c
