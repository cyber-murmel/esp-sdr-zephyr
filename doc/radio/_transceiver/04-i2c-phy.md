## Analog I2C access

The analog blocks of the diagram (PLL, divider, filters) sit behind an internal I2C bus, not in the memory map. The library reaches their 8-bit registers through two ROM functions, a read and a write. The routing, the locking evidence and the block map of both chips are on [Analog I2C](../../dev/analog-i2c.md).

:::{dropdown} How the library reaches the analog blocks

- Two I2C masters serve the blocks. The `host` argument of the ROM functions is ignored, so the host values in code are cosmetic.
- The ROM functions take no lock. The vendor PHY and the library each serialize their own sequences with one shared critical section.
- An access costs tens of microseconds. The library writes the filter codes at front-end setup, not around every capture ([Filters](../filters.md)).
:::

## Vendor PHY functions

The library drives the analog chain through the vendor's PHY blobs (libphy, librftest, the ROM) and the Wi-Fi driver. The functions per chip, how the library calls them and the decompile evidence are on [Vendor PHY](../../dev/vendor-phy.md).

:::{dropdown} Vendor calls the library makes
Four groups of calls matter:

- Tuning calls convert a frequency to a channel or to a PLL word, and run or restore the VCO calibration. They differ per chip, and the C6's channel call loses off-grid requests ([Tuning](../tuning.md)).
- Chain calls force the analog chain and the receive clock on with the MAC idle, so the engine sees live ADC data. The chain then needs to settle: after a retune see "Retune time" in [Tuning](../tuning.md), without one see "Turnaround" in [Transmit](../../samples/transmit.md).
- Gain calls force the receive gain index and, on the S3, a transmit gain step and the force-transmit bit.
- Wi-Fi driver calls set power save off, promiscuous mode and channel 1. NULL mode accepts a channel only in promiscuous mode.

The register pages state that the engine and the PHY calls need the Wi-Fi driver up. `CONFIG_ESP_SDR_PHY_ONLY` brings the PHY up without the driver on the S3, C6 and S31 ([Samples in and out](../../samples/chain.md#radio-without-the-wi-fi-driver)).
:::

## Per chip

Where the five chips differ in the analog chain:

- **ESP32-S3:** has the 5/6 divider selector, the VCO window flag and both receive and transmit low-pass codes. [ESP32-S3 registers](../../dev/registers-esp32s3.md) documents it best.
- **ESP32-C6:** the same as the S3, with the divider selector in another register and no analog block for the LNA side. It has receive low-pass codes only; transmit pairs are probable (decompile). [ESP32-C6 registers](../../dev/registers-esp32c6.md) documents it.
- **ESP32-C5:** no divider and no VCO window flag. It tunes 2.4 and 5 GHz, see [Tuning](../tuning.md). It needs a board antenna switch, see [above](#board-antenna-selection). Its decompile entries are on the C6 register page, see [Chip notes](../../dev/chips.md).
- **ESP32-S31:** no divider. It recovers the lock window below 2400 MHz ([Tuning](../tuning.md#esp32-s31)). It needs the receiver enable ([below](#esp32-s31-receiver-enable)), and a tone generator serves transmit.
- **ESP32:** no VCO window flag, because the PLL status is not mapped, and no transmit. A capacitor hold, released after the channel call, lets the PLL relock at the offset frequency.

The lookup per chip, with the registers, is in [Transceiver registers](../../dev/transceiver-registers.md#per-chip-differences).

### ESP32-S31 receiver enable

One bit in the modem turns the S31 receiver on. Without it the ADC gives only its own noise: rms 1 to 2 counts at any gain.

- Nothing else looks wrong. The PHY calibrates, the AGC register reads back the forced index and snapshots have the right length.
- Upstream never writes the bit, because its Wi-Fi driver's start does. Without the driver the library must set it.
- The vendor's MAC start sets it, among much that the receive path does not need. The last thing it writes takes the signal away again.
- Do not call the vendor's RF test init: it stops the system timer under Zephyr.

:::{dropdown} Vendor symbols
The calls are `mac_init()` and `rftest_init()`; see [Vendor PHY](../../dev/vendor-phy.md).
:::

The bit's address and name are in [Transceiver registers](../../dev/transceiver-registers.md#esp32-s31-receiver-enable).

## Limits

- No chip has a known register for the LNA, the mixers, the modulator or the PA. The diagram's dashed blocks are inferred.
- The receive gain index splits across the amplifier stages in a way nobody knows.
- The sources disagree on whether the C6 can receive below 80 MS/s ([Digital edge](#digital-edge)).
- The ESP32 cannot transmit.
