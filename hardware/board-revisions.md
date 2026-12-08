# Board Revisions

Two known mainboard variants exist for the Clara HD:

- 37NB-E60K00+4A4
- 37NB-E60K00+4B0

They differ in PMIC regulator wiring and OTP defaults. Using the wrong regulator configuration can damage the board or prevent boot.

## What GlyphexOS does

- It never changes a regulator: the RC5T619 settings left by U-Boot are only logged
  (every DCDC/LDO with its voltage and on/off state), so both revisions are safe.
- At boot all three I2C buses are scanned and the variant is logged, e.g.
  `board variant: touch Cypress TT21000 @0x24, EPD PMIC TPS65185 @0x68, main PMIC RC5T619 @0x32, front light LM3630A @0x36`.
  The E60K02 board family also exists with a FocalTech touch controller (@0x38)
  and a SY7636A E-Ink PMIC (@0x62); these are recognised but not driven yet.
- The NTX HW CONFIG block (sector 1024) is hex-dumped into the log.

Once logs from both revisions are available, the differences will be documented here.
