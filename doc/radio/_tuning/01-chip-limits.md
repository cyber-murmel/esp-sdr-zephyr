## Chip limits

Each chip has its own limits. The table above gives the range; these notes say what to expect at the edges.

### ESP32-S3 and ESP32-C6

- Both tune below 2210 MHz through the divider ([The 5/6 divider](#the-56-divider)). The ESP32-S3 does not lock directly below about 2180 MHz, the ESP32-C6 not below about 2130 MHz.
- The library tunes, then returns `-ERANGE` about 12 MHz inside the lock limits.
- Capacitor code against PLL frequency, and the exact limits, are in the [VCO bench](../../dev/tuning-measurements.md#vco-window-and-lock-limits-bench-2026-10-09).

### ESP32-C5

The C5 is the only chip that tunes 5 GHz (M, [windows log](../../dev/tuning-measurements.md#esp32-c5-lock-windows)). It has no divider and no lock flag.

- It tunes 2150 to 2716 MHz and 4734 to 5900 MHz without `-ERANGE`. The normal path locks 2400 to 2716 MHz and 4734 to 5900 MHz.
- 2717 to 4733 MHz does not lock, and above 5900 MHz the full channel setup fails.
- Below 2400 MHz the library tunes in two steps, which keeps the VCO locked down to 2140 MHz (the lowest measured; 2130 failed, possibly the receiver's limit).
- Transmit checks the same windows with the offset and returns `-ERANGE` in the 2717 to 4733 MHz hole. Below 2400 MHz its carrier reaches down to 2150 MHz.
- A carrier from 2150 to 2400 MHz was seen by a C6 22 to 39 dB above the noise (M, [low-edge log](../../dev/tuning-measurements.md#esp32-c5-low-edge-carrier-2026-12-04)). Below about 2250 MHz, spurs 7 to 19 MHz off are stronger than the tone.

:::{dropdown} How the C5 checks its range
- Wi-Fi bursts received with the LO off the channel grid (2433, 2444, 5190, 5200 MHz) center on 2437, 5180 and 5220 MHz within one 0.31 MHz bin.
- Below about 1100 MHz the PLL word goes negative, so those requests tune nothing.
- The tune calls compare the tuned LO (MHz plus offset) with a table of measured lock windows (`c5_lo_windows` in `lib/esp_sdr/src/esp_sdr.c`). A table is not a lock flag, so another board may lock a little differently at the edges.
- The table's floor `C5_LO_MIN_MHZ` is 2150 MHz.
- `phy_set_chanfreq()` takes any MHz above 14 and runs a full channel setup, including 5 GHz. The PHY takes its 5 GHz path from 4500 MHz up.
- Below 2400 MHz the PHY writes the channel index `(f - 2400) & 0x7f`, which wraps, so the full setup never locks there.
- `esp_sdr_tune()` therefore does the full setup at 2400 MHz and then calls `phy_set_rf_freq_offset()` with the real frequency.
- `esp_sdr_tx_chain_on()` sets the vendor tone up at 2400 MHz and does the same.
:::

### ESP32-S31

The S31 tunes 2200 to about 2900 MHz (S). It has no divided LO, so it returns `-ERANGE` below 2200 MHz.

- A retune rebuilds the gain tables at the LO. It keeps the I/Q correction from startup, whose loopback would transmit.
- Its transmit calls return `-ERANGE` outside 2200 to 2900 MHz.
- Below 2400 MHz the vendor calibration can stop short of the required code. The library then finds both edges of the lock window with the PLL's own comparator and takes the middle, for drift margin.

:::{dropdown} S31 symbols
`pll_recover()` finds the window edges, in `lib/esp_sdr/src/esp_sdr_s31.c`. `TX_MIN_MHZ` and `TX_MAX_MHZ` in the same file bound the transmit calls.
:::

