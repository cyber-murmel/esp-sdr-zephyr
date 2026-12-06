## Frequency plan

The LO comes from a fractional-N RF PLL. A VCO with a capacitor bank is locked to the crystal through a sigma-delta divider (SDM) in its feedback. Below 2210 MHz a 5/6 divider follows the PLL.

The library tunes through the vendor's PHY calls, which calibrate the VCO and write the divider word. The library itself sets the 5/6 divider and reads the VCO's window flag.

:::{dropdown} PLL formula and fields
The SDM word sits in analog block 0x63, registers 3 to 5 on the S3 and 3 to 6 on the C6:

| Chip | PLL frequency | With the 40 MHz crystal |
|---|---|---|
| ESP32-S3 | `f_PLL = 0.75 * f_xtal * (32 + r3 + r4 / 2^8 + r5 / 2^16)` | 30 MHz per integer step, about 458 Hz per LSB |
| ESP32-C6 | `f_PLL = 1.5 * f_xtal * (32 + r3 + (r4 * 2^11 + r5 * 2^3 + r6[2:0]) / 2^19)` | 60 MHz per integer step |

- The vendor's calibration picks the VCO's capacitor code, 9 bits (`0x62:5` plus 256 times `0x62:7[2]`). A higher code means a lower VCO frequency.
- The fields, the vendor's words and the bench values are on the register pages ([ESP32-S3 registers](../../dev/registers-esp32s3.md), [ESP32-C6 registers](../../dev/registers-esp32c6.md)).
:::

### Whole MHz and the kHz offset

The library hands the PLL a whole MHz and a kHz offset. The crystal correction reaches the PLL in whole kHz too, so the LO can stay a few hundred Hz from the frequency asked for. [Crystal calibration](../crystal-calibration.md) gives that residual and `esp_sdr_get_lo_residual_hz()`.

:::{dropdown} Vendor calls per chip
Both calls are listed in [Vendor PHY](../../dev/vendor-phy.md).

- On the S3 the library calls `set_rf_freq_offset(0, PLL MHz, kHz + offset)`.
- On the C6 it calls `phy_set_freq(PLL MHz, kHz + offset)`. The C6 channel call `chip_v7_set_chan()` loses off-grid requests, hence its calibration channel plus `phy_set_freq()`.
:::

### The 5/6 divider

Below 2210 MHz the LO is the PLL through a 5/6 divider. The PLL runs at 6/5 of the LO, and LO = PLL / 1.2. One selector feeds both the receive and the transmit mixer.

Below 2210 MHz the S3's LO comes through the divider and reaches 1817 MHz (M, [Conflicting figures](#conflicting-figures)).

- The VCO does not reach below about 2130 MHz on the ESP32-C6 or 2180 MHz on the ESP32-S3, so there the divider is the only choice.
- The PLL stays inside the VCO's reach, and the LO reaches down to the VCO's lower limit divided by 1.2.
- The C5 and the S31 have no qualified divided LO path (`esp_sdr_lo_divided()`). Upstream warns that the C5, C61, H2 and S31 lay out their analog blocks differently.

:::{dropdown} Why not upstream's switch point
- The library switches at `LO_DIVIDER_BELOW_MHZ` in `lib/esp_sdr/src/esp_sdr.c`. Transmit goes through the divider too.
- Upstream's `rx_lo_plan()` uses the divider from 1842 MHz only and tries the PLL directly below.
- `tests/regression/lo_tuning` checks the divider band, the switch at 2209/2210 MHz and that a transmission in the divider band goes out where it should ([Testing](../../dev/testing.md)).
:::

:::{dropdown} Divider selector
The selector is CKGEN_LO_DIV on the S3 and RFPLL_LO_DIV on the C6. The register pages give the order of its writes.
:::

:::{dropdown} Hop engine: not used by the library
The S3's PHY can tune a Wi-Fi channel with a hardware I2C sequencer in the analog I2C master instead of a software VCO calibration. `set_chanfreq()` on a channel frequency probably loads an entry of an 85-entry table (2400 to 2484 MHz).

The field meanings are *speculative*, the flow *decompile*. Its registers start at I2C_ANA_MST_HOP_CTRL_REG on the [ESP32-S3 registers](../../dev/registers-esp32s3.md) page.
:::

