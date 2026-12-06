## VCO window and -ERANGE

After each tune the library asks the VCO whether the requested frequency lies inside its tuning window. The VCO is the oscillator inside the PLL.

The call returns 0 inside the window and `-ERANGE` outside it ([What the call returns](#what-the-call-returns)).

- `esp_sdr_freq_window_checked()` tells whether a chip has this check. It is false on the ESP32, which returns 0 wherever the PLL ends up. The ESP32-C5 checks a table of measured windows instead, so it reports true ([ESP32-C5](#esp32-c5)).
- The limits are the same with and without the divider, so they are VCO limits. They are untested over temperature.

Capacitor code against PLL frequency, with the window shaded, is in the [VCO bench](../../dev/tuning-measurements.md#vco-window-and-lock-limits-bench-2026-10-09).

:::{dropdown} Window flag and capacitor code
After the vendor's calibration, `0x62:12[3:2]` (RFPLL_VCO_WINDOW) compares the requested frequency with the VCO's tuning window: 0 inside it, 1 below it (capacitor code at its maximum), 2 above it (code 0).

- The capacitor code has 9 bits: `0x62:5` plus 256 times `0x62:7[2]`. Below the window the calibration pins the code at its maximum: 383 on the S3 and 351 on the C6.
- Repeated calibrations at one frequency land a few codes apart.
- `0x62:12[1]` is set from about 2700 MHz up on both chips, `0x62:12[0]` below about 2412 MHz on the C6. Their meaning is unknown.
- The window flag is RFPLL_R12 on the register pages ([ESP32-S3](../../dev/registers-esp32s3.md#register-rfpll_r12-0x6212), [ESP32-C6](../../dev/registers-esp32c6.md#register-rfpll_r12-0x6212)).
- The capacitor code is RFPLL_R5 and RFPLL_R7 ([ESP32-S3](../../dev/registers-esp32s3.md#register-rfpll_r5-0x625), [ESP32-C6](../../dev/registers-esp32c6.md#register-rfpll_r5-0x625)).
:::

