# Touch Driver

- Controller: Cypress Cyttsp5 family
- Interface: I2C + dedicated interrupt GPIO
- Single-finger reading is the primary use case (multi-touch if the hardware supports it)
- Low latency is critical

Pin and interrupt details are in the mainline device tree (`imx6sll-kobo-clarahd.dts`).
