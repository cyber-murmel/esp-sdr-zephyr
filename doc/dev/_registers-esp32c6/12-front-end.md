<!-- svd:registers:Front end -->

### Front end

The library uses the IQ estimator (paced receive) and the TX DC value (paced transmit);
the rest is the vendor's. Evidence marked *decompile* in this
section comes from C6 `libphy.a` `phy_reg.o`, `phy_pbus.o`, `phy_init.o` and
`phy_tx_cal.o`, `librftest.a` `rf_test.o`, `esp_phy_api.o`, `phy_test.o` and `wifi.o`,
and the C6 ROM.

How the vendor functions drive the front end:

- `esp_phy_wifi_tx_tone(start, chan, backoff)` (`wifiscwout()`) tunes with
  `chip_v7_set_chan(chan, 0)` (above 2000 the argument is MHz, truncated to a channel:
  2437 to 2441 all give channel 6), forces the analog TX chain on through pbus debug
  mode (`ram_txcal_debuge_mode()`: `pbus_force_mode(1)`, `ram_pbus_xpd_tx_on()`, the
  calibrated DC offset, the TX clock), and starts tone 0 at frequency 0, attenuated by
  the calibrated value + backoff + 12 in quarter dB. It never calls `force_txon()`.
  Stopping runs ROM `txcal_work_mode()` (0x400047d6): tone off, TX clock off, pbus back
  to receive and to normal mode. On the bench the carrier arrives at the channel centre
  (*measured* bench 2026-10-11).
- `ram_stop_tx_tone()` stops the tones and selects the data path, leaving the pbus
  forcing and the TX clock on: the C6 counterpart of the C5's `phy_stop_tx_tone(1)`.
  The DAC engine played with the source left at 0 (see "Dump and DAC engine"); with 3
  it is untested.
- `force_txon(on)` clears `0x600a70dc` bit 16 and sets FE_RX_FORCE to 2, then
  FE_TX_FORCE to 3; off goes in reverse.
- In `force_txon_mode(on, bt, idx)` the second argument, which
  [Transceiver](../../radio/transceiver.md#vendor-phy-functions) calls mode on the S3,
  acts as a BT flag: the function always writes the power index force
  (FE_PWR_INDEX_FORCE = `on`, index in FE_PWR_INDEX), then calls `force_txon(0)` and
  `force_txon(on)`; only with the flag it first adds 32 to the index, stops the
  hardware frequency engine (FE_HW_FREQ_STOP), writes `0x600af4b4` bit 0, FE_BT_FORCE
  and `0x600a28a0` bits 31:30 (all ones with `on`, 0 without), and restarts the engine
  if it ran before.
- `set_dump_mode(x)` clears FE_R958_REG bits 1:0 and writes `0x600a70b8` bits 2:0 = 1
  when x is 0, else 0 (C6 `librftest.a` `phy_test.o`).

#### Register FE_RC0_REG (0x600a00c0)

Hardware frequency engine stop

| Bits | 31:27 | 26 | 25:0 |
|---|---|---|---|
| Field | (unknown) | FE_HW_FREQ_STOP | (unknown) |

**FE_HW_FREQ_STOP** The hardware frequency engine stop: the BT branch of `force_txon_mode()` stops the engine (this bit) and restarts it afterwards if it ran before. (R/W)

#### Register FE_PWR_INDEX_REG (0x600a0410)

Power index force

| Bits | 31:24 | 23 | 22 | 21:16 | 15:0 |
|---|---|---|---|---|---|
| Field | (unknown) | FE_PWR_INDEX_FORCE | (unknown) | FE_PWR_INDEX | (unknown) |

**FE_PWR_INDEX_FORCE** Forces the power index FE_PWR_INDEX. `force_txon_mode()` sets it to its `on` argument, so `force_txon_mode(0, ...)` releases the force. (R/W)

**FE_PWR_INDEX** The forced power index: `force_txon_mode(on, bt, idx)` writes idx here, plus 32 with the BT flag. (R/W)

Evidence:

- FE_PWR_INDEX_FORCE: *decompile* C6 `libphy.a` `phy_reg.o` (`force_txon_mode()` passes `on != 0`), C6 ROM `phy_force_pwr_index` (0x400057e2, bit 23 = its first argument)

#### Register FE_DAC_SRC_REG (0x600a0414)

DAC source select

| Bits | 31:2 | 1:0 |
|---|---|---|
| Field | (unknown) | FE_DAC_SRC |

**FE_DAC_SRC** DAC source select as the vendor uses it: `ram_start_tx_tone_step()` writes 0 with a tone and 3 without, `ram_stop_tx_tone()` writes 3; the ROM tone functions leave it alone. The DAC engine plays with 0 (see "Dump and DAC engine"); with 3 it is untested. (R/W)

Evidence:

- FE_DAC_SRC: *decompile*; *measured* bench 2026-10-11

#### Register FE_TXDC_CAL_REG (0x600a0418)

TX DC calibration comparator

| Bits | 31:30 | 29 | 28 | 27:23 | 22 | 21:2 | 1 | 0 |
|---|---|---|---|---|---|---|---|---|
| Field | (unknown) | FE_TXDC_CMP_ROW2 | FE_TXDC_CMP_ROW3 | (unknown) | FE_TXDC_CAL_DONE | (unknown) | FE_TXDC_CAL_EN | FE_TXDC_CAL_START |

**FE_TXDC_CMP_ROW2** Comparator output for pbus row 2 (presumably I). (RO)

**FE_TXDC_CMP_ROW3** Comparator output for pbus row 3 (presumably Q). (RO)

**FE_TXDC_CAL_DONE** Calibration done. (RO)

**FE_TXDC_CAL_EN** Calibration enable. (R/W)

**FE_TXDC_CAL_START** Calibration start. (R/W)

Layout as libphy `txdc_cal_new()` drives it. The result goes into pbus rows 2 and 3
through `rom_pbus_force_test()`. The ROM `txdc_cal()` (0x4000761e) uses another
layout on the same register and no C6 library calls it. Shell writes sometimes made
a carrier, not reproducibly.

Evidence:

- *decompile* `libphy.a` `phy_tx_cal.o`, C6 ROM; *measured* bench 2026-10-11

#### Register FE_TONE0_REG, FE_TONE1_REG (0x600a0420, 0x600a0424)

Tones 0 and 1: enable, attenuation, frequency

| Bits | 31:19 | 18 | 17:10 | 9:0 |
|---|---|---|---|---|
| Field | (unknown) | FE_TONE_EN | FE_TONE_ATTEN | FE_TONE_FREQ |

**FE_TONE_EN** Tone enable. (R/W)

**FE_TONE_ATTEN** The attenuation, negated. (R/W)

**FE_TONE_FREQ** The frequency >> 2. libphy `ram_start_tx_tone_step()` puts the frequency's low two bits in FE_TONE_FREQ_LO_REG; the ROM version splits the frequency so only while FE_TONE0_REG bit 29 is set, else it writes it unshifted and leaves FE_TONE_FREQ_LO_REG alone. (R/W)

The vendor keeps bits 31:28 and writes 0 to bits 27:19. The vendor CW leaves tone 0
at 0x00068400 or 0x00068c00: frequency 0, a carrier at the LO.

Evidence:

- *decompile*; *measured* bench 2026-10-11

#### Register FE_TONE_FREQ_LO_REG (0x600a042c)

Fine tone frequency: the low two bits of each tone's frequency

| Bits | 31:4 | 3:2 | 1:0 |
|---|---|---|---|
| Field | (unknown) | FE_TONE1_FREQ_LO | FE_TONE0_FREQ_LO |

**FE_TONE1_FREQ_LO** Low two bits of tone 1's frequency. (R/W)

**FE_TONE0_FREQ_LO** Low two bits of tone 0's frequency. (R/W)

libphy `ram_start_tx_tone_step()` puts the frequency's low two bits here. The ROM
version does so only while FE_TONE0_REG bit 29 is set, else it writes the frequency
unshifted and leaves this register alone.

Evidence:

- *decompile*

#### Register FE_TXDC_REG (0x600a0444)

TX DC value

| Bits | 31:20 | 19:10 | 9:0 |
|---|---|---|---|
| Field | (unknown) | FE_TXDC_Q | FE_TXDC_I |

**FE_TXDC_Q** TX DC value, Q. (R/W)

**FE_TXDC_I** TX DC value, I. (R/W)

The C6 `set_txdc_dig(i, q)`, the only code that writes the register, writes only
FE_TXDC_I and FE_TXDC_Q; the identical C61 function writes 0x600a0c08, the register
upstream's first C5 code drove CPU-paced I/Q through (`TXDC_REG`, `emit_iq()`).
The library's paced transmit (`esp_sdr_paced.c`, `TXDC_REG`) writes it CPU-paced
after the vendor CW and `ram_stop_tx_tone()`, keeping bits 31:20.

Evidence:

- *decompile* C6 and C61 `librftest.a` `phy_test.o`; *measured* a XIAO ESP32C6 transmitting through it (bench 2026-10-12); *upstream* `git show e605684:main/c5_main.c:32, 211-238`

#### Register FE_R44C_REG (0x600a044c)

Unknown; init sets bits 27 and 25 and clears bit 22

| Bits | 31:28 | 27 | 26 | 25 | 24:23 | 22 | 21:0 |
|---|---|---|---|---|---|---|---|
| Field | (unknown) | FE_B27 | (unknown) | FE_B25 | (unknown) | FE_B22 | (unknown) |

**FE_B27** Set at init. (R/W)

**FE_B25** Set at init. (R/W)

**FE_B22** Cleared at init. (R/W)

ROM `fe_reg_init()` and libphy `reg_set_new()` set bits 27 and 25 and clear bit 22
at init, at the step where the C61's `phy_fe_reg_init()` sets bits 25 (IQ swap) and
26 (inject) of its TX DC register 0x600a0c08. That 25 and 27 are the C6's IQ swap
and inject bits is a guess.

Evidence:

- *decompile* (the writes; C61 `libphy.a` `phy_reg.o`); *speculative* (the meaning)

#### Register FE_IQE_CTRL0_REG (0x600a0470)

IQ estimator: mode

| Bits | 31:28 | 27:26 | 25:0 |
|---|---|---|---|
| Field | (unknown) | FE_MODE | (unknown) |

**FE_MODE** Estimator mode; the library writes 1. (R/W)

The estimator sums the 80 MHz receive input in hardware (ROM `rom_iq_est_enable`,
`dc_iq_est`); the library selects mode 1 for its paced receive and its trigger.
Modes 0 to 3 gave the same sums in FE_IQE_POW_REG and FE_IQE_POW_I_REG.

Evidence:

- *working* `lib/esp_sdr/src/esp_sdr_priv.h:119-121`, `lib/esp_sdr/src/esp_sdr_paced.c`; *measured* bench 2026-10-19 (modes)

#### Register FE_IQE_CTRL1_REG (0x600a0474)

IQ estimator: source, input count, start and enable

| Bits | 31:21 | 20:19 | 18:17 | 16:2 | 1 | 0 |
|---|---|---|---|---|---|---|
| Field | (unknown) | FE_SRC | (unknown) | FE_COUNT | FE_START | FE_EN |

**FE_SRC** Input select; the library writes 2 (the receive I/Q). (R/W)

**FE_COUNT** Inputs to sum, minus one. (R/W)

**FE_START** Set after IQE_EN to start a run. (R/W)

**FE_EN** Enables the estimator. (R/W)

A run sums IQE_COUNT + 1 inputs (at most 32768, 410 us), then stops; the sums
can be read while it counts. Restarting is enable, then enable with start.

Evidence:

- *working* `lib/esp_sdr/src/esp_sdr_priv.h:122-129`, `lib/esp_sdr/src/esp_sdr_paced.c`

#### Register FE_IQE_SUM_I_REG (0x600a0488)

IQ estimator: sum of I since the run started, times 64 (signed)

| Bits | 31:0 |
|---|---|
| Field | (unknown) |

Differencing two readings gives the sum over the inputs between them: the paced
receive's boxcar decimator.

Evidence:

- *working* `lib/esp_sdr/src/esp_sdr_paced.c`

#### Register FE_IQE_SUM_Q_REG (0x600a048c)

IQ estimator: sum of Q since the run started, times 64 (signed)

| Bits | 31:0 |
|---|---|
| Field | (unknown) |

Evidence:

- *working* `lib/esp_sdr/src/esp_sdr_paced.c`

#### Register FE_IQE_POW_REG (0x600a0490)

IQ estimator: sum of I squared plus Q squared since the run started, over 8

| Bits | 31:0 |
|---|---|
| Field | (unknown) |

Over the full 80 MHz input, the 10-bit values (the dump's bits 19:10 and 9:0)
squared: measured against the dump's own samples of the same inputs, 28 runs at
three frequencies and four gains, DC from 1 to 19 and noise to strong Wi-Fi, all
within 0.1 % once the count is matched by FE_IQE_SUM_I_REG. It keeps counting while
the dump engine runs, so it is a wideband power detector next to a capture: the
library's triggered snapshots difference it every 10 us and take the window's mean
out with FE_IQE_SUM_I_REG and FE_IQE_SUM_Q_REG. Whether it saturates or wraps past
2^32 is not known: the library restarts the run every 8000 inputs.

Evidence:

- *measured* bench 2026-10-20 (simultaneous dump and estimator); *working* `lib/esp_sdr/src/esp_sdr_trig.c`

#### Register FE_IQE_POW_I_REG (0x600a0494)

IQ estimator: sum of I squared since the run started, over 4

| Bits | 31:0 |
|---|---|
| Field | (unknown) |

Measured as FE_IQE_POW_REG.

Evidence:

- *measured* bench 2026-10-20

<!-- svd:end -->
