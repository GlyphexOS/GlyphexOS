# Front Light Driver (ComfortLight PRO)

## Hardware
- TI LM3630A on I2C1 @ 0x36, enable GPIO2_IO10
- Bank A = warm LEDs, bank B = cold LEDs (there is no MSP430 on the Clara HD)
- Implemented in `lm3630a.c` (init, per-channel brightness, self test)

## Required Features
- Independent brightness for cold and warm channels
- Smooth ramping
- Ability to reach very low brightness levels
- Optional automatic color-temperature schedule based on time of day

Study existing register-level paths (KOReader, mainline kernels) for understanding, then implement cleanly against the I2C register map in C or C++.
