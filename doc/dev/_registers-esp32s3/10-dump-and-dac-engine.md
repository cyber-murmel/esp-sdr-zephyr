<!-- svd:registers:Dump and DAC engine -->

### Dump and DAC engine

The Wi-Fi MAC's debug dump engine moves raw baseband words between the radio
and one 64 KiB SRAM bank (see "SRAM bank ownership"). Its page, 0x60033000,
has no name in the HAL. Layout from upstream esp-sdr; the DAC side from
librftest's `dactrig()`.

**Wi-Fi MAC interrupt.** CPU interrupt line 0 (`ETS_WMAC_INUM`,
`modules/hal/espressif/components/soc/esp32s3/include/soc/soc.h:212`);
`esp_sdr_ring_run()` disables it on its CPU
([Gapless receive](../../samples/rings-s3.md#interrupts-inside-the-ring);
`lib/esp_sdr/src/esp_sdr_ring.c:508-538`).

#### Register DUMP_CTRL_REG (0x60033d5c)

Receive side: run, trigger and count of a capture

| Bits | 31 | 30:28 | 27:20 | 19 | 18 | 17 | 16 | 15 | 14:0 |
|---|---|---|---|---|---|---|---|---|---|
| Field | DUMP_RUN | DUMP_TRIG_SEL | DUMP_SRC | DUMP_TRIGGER | DUMP_DONE | DUMP_CIRCULAR | DUMP_RATE_16M | DUMP_RATE_40M | DUMP_COUNT |

**DUMP_RUN** Enables the engine. (R/W)

**DUMP_TRIG_SEL** The vendor `adctrig()`'s second argument: 0 = software trigger (DUMP_TRIGGER); 5 and 6 make it send frames while it waits. Seen 0. The trigger select could take work off the CPU; lead, not tried. (R/W)

**DUMP_SRC** The vendor's third argument; upstream calls it the source. Seen 0. (R/W)

**DUMP_TRIGGER** Write 1, then 0, to start a one-shot capture. (WO)

**DUMP_DONE** Reads 1 once DUMP_COUNT words are written; the library gives up after 20 ms. (RO)

**DUMP_CIRCULAR** With DUMP_RUN and no trigger, the engine writes continuously round a 16384-pair ring (0x00024000 = this bit plus count 16384). In `adctrig()` the same bit skips the final count check. (R/W)

**DUMP_RATE_16M** Separate 16 MS/s path: 4096 samples in 256 us. `adctrig()` sets it unless bit 0 of its fourth argument is set. (R/W)

**DUMP_RATE_40M** 80 MS/s halved, through the radio's decimation filter (each symbol spread over about +-8 samples, same MER as 80 MS/s): 4096 samples in 102 us. (R/W)

**DUMP_COUNT** Words to capture, 256 to 16380. The library uses bits 13:0 (at most 16380, `ESP_SDR_SAMPLES_MAX`); `adctrig()` writes count + 1 and checks a 15-bit written count, and the ring writes 16384 (bit 14), so the field is probably 15 bits wide. (R/W)

With neither DUMP_RATE_16M nor DUMP_RATE_40M the engine captures at 80 MS/s (4096
samples in 51 to 60 us). One-shot sequence: DUMP_CTRL_REG = 0, DUMP_CONFIG_REG, bank
select, `DUMP_RUN | rate | count`, the same with DUMP_TRIGGER, the same without,
poll DUMP_DONE, DUMP_CTRL_REG = 0, restore the bank select. The engine can stop
early without any error flag ([Burst capture](../../samples/bursts.md#short-captures)).

Evidence:

- `lib/esp_sdr/src/esp_sdr_rx.c:246-326` (sequence), `lib/esp_sdr/src/esp_sdr_rx.c:287-293, 321-323` (early stop)
- DUMP_RUN: *working* `lib/esp_sdr/src/esp_sdr_rx.c:300-310`
- DUMP_TRIG_SEL: *decompile* S3 `mac_common.o`
- DUMP_TRIG_SEL: *decompile* S3 `libphy.a` (lead)
- DUMP_SRC: *decompile* S3 `mac_common.o`; *upstream* `modules/lib/esp-sdr/main/targets/esp32s3/receiver.c:164`
- DUMP_TRIGGER: *working* `lib/esp_sdr/src/esp_sdr_rx.c:308-310`
- DUMP_DONE: *working* `lib/esp_sdr/src/esp_sdr_rx.c:311-314`
- DUMP_CIRCULAR: *working* `lib/esp_sdr/src/esp_sdr_priv.h:290-294`, `lib/esp_sdr/src/esp_sdr_ring.c:1287`; *decompile* S3 `mac_common.o`
- DUMP_RATE_16M: *measured* [capture](../../../apps/capture/README.rst), "Sample output"; *upstream* (USRP B210) `modules/lib/esp-sdr/main/targets/esp32s3/receiver.c:161-163`; *decompile* S3 `mac_common.o`
- DUMP_RATE_40M: *measured* [capture](../../../apps/capture/README.rst), "Sample output"; [Filters](../../radio/filters.md#decimation-filter-at-40-mss)
- DUMP_COUNT: *working* `lib/esp_sdr/src/esp_sdr_priv.h:34`; *decompile* S3 `mac_common.o`

#### Register DUMP_WRITE_INDEX_REG (0x60033d60)

Words written by a capture; the live write index in circular mode

| Bits | 31:15 | 14:0 |
|---|---|---|
| Field | (unknown) | DUMP_WRITE_INDEX |

**DUMP_WRITE_INDEX** Words written, a 15-bit value: after DUMP_DONE, `adctrig()` compares it with count + 1. In circular mode bits 13:0 are the live write index, mod 16384, advancing whichever bank is selected; the ring times its bank switches on it. (RO)

No read pointer is known for the DAC side; loop playback runs open loop on
CCOUNT.

Evidence:

- *measured* `lib/esp_sdr/src/esp_sdr_priv.h:237-245` (no DAC read pointer)
- DUMP_WRITE_INDEX: *decompile* S3 `mac_common.o` (words written)
- DUMP_WRITE_INDEX: *working* `lib/esp_sdr/src/esp_sdr_ring.c:43, 139-142`; *upstream* `modules/lib/esp-sdr/main/common/ring_capture.c:112` (circular mode)

#### Register DUMP_DAC_TRIG_REG (0x60033d64)

Transmit side: run, trigger and count of a playback

| Bits | 31 | 30:28 | 27:20 | 19 | 18 | 17 | 16 | 15 | 14 | 13:0 |
|---|---|---|---|---|---|---|---|---|---|---|
| Field | DUMP_DAC_RUN | (unknown) | DUMP_B27_20 | DUMP_DAC_TRIGGER | DUMP_DAC_DONE | (unknown) | DUMP_B16 | DUMP_DAC_RATE_80M | (unknown) | DUMP_DAC_COUNT |

**DUMP_DAC_RUN** Run bit; `dactrig()` sets it. (R/W)

**DUMP_B27_20** `dactrig()` writes count & 0xff here; no effect on the rate. (R/W)

**DUMP_DAC_TRIGGER** Pulsed: one pass. Held: the engine replays the first DUMP_DAC_COUNT words back to back, gapless, until the register is cleared. A retrigger leaves a hole of about 1.35 us. (R/W)

**DUMP_DAC_DONE** Done flag; `dactrig()` polls it. (RO)

**DUMP_B16** No effect on the rate: there is no 16 MS/s DAC rate. (R/W)

**DUMP_DAC_RATE_80M** The DAC has its own clock: 1 = 80 MS/s, 0 = 40 MS/s. 40 MS/s gives about 4 dB less MER. (R/W)

**DUMP_DAC_COUNT** Words to play, 256 to 16380. (R/W)

8 bytes above DUMP_CTRL_REG.

- Writing 0 stops the engine at once (`esp_sdr_dac_halt()`).
- In loop mode the DAC clock is exact (CPU stores to other banks do not slow
  it) and the engine reads whichever bank is selected at the moment, so a bank
  switch takes effect mid-pass.
- The vendor's `dactrig(count, a2, a3, ...)` fills bank 2 (0x3fcd0000) with a
  ramp, writes count to DUMP_DAC_COUNT and bits 27:20, sets DUMP_DAC_RATE_80M
  unless a2 is 1, sets DUMP_DAC_TRIGGER (and leaves it set) only if a3 is not 0,
  sets DUMP_DAC_RUN, polls its own DUMP_DAC_DONE, waits 10 ms and clears
  DUMP_CTRL_REG (0x60033d5c), not itself. It never writes the bank select. The
  library skips the ramp so the caller's samples survive, and clears
  DUMP_CTRL_REG after every transmit session as well.
- The front end must be forced to transmit, or only a spur near -6 MHz leaks
  (FE_FORCE_TXON, see "Front end").

Evidence:

- *measured* `lib/esp_sdr/src/esp_sdr_priv.h:237-245` (loop mode)
- *decompile* S3 `mac_common.o` (`dactrig()`)
- `lib/esp_sdr/src/esp_sdr_tx.c:272-273` (the library skips the ramp, clears DUMP_CTRL_REG)
- DUMP_DAC_RUN: *working* `lib/esp_sdr/src/esp_sdr_tx.c:158-166`
- DUMP_B27_20: *measured* `lib/esp_sdr/src/esp_sdr_priv.h:47-49`; *decompile* S3 `mac_common.o`
- DUMP_DAC_TRIGGER: *measured* `lib/esp_sdr/src/esp_sdr_tx.c:163-166, 253-263`, `lib/esp_sdr/src/esp_sdr_priv.h:237-245`
- DUMP_DAC_DONE: *working* `lib/esp_sdr/src/esp_sdr_tx.c:167-169`
- DUMP_B16: *measured* `lib/esp_sdr/src/esp_sdr_priv.h:47-49`
- DUMP_DAC_RATE_80M: *measured* `lib/esp_sdr/src/esp_sdr_priv.h:47-50`, [QAM and OFDM](../../modem/qam-ofdm.md#mer-ceilings)
- DUMP_DAC_COUNT: *working* `lib/esp_sdr/src/esp_sdr_tx.c:158-159`

#### Register DUMP_CONFIG_REG (0x60033d90)

Lane selectors: the sources packed into a dump word

| Bits | 31:25 | 24 | 23:18 | 17:12 | 11:6 | 5:0 |
|---|---|---|---|---|---|---|
| Field | (unknown) | DUMP_RX_AGC | DUMP_LANE3 | DUMP_LANE2 | DUMP_LANE1 | DUMP_LANE0 |

**DUMP_RX_AGC** Upstream probe flag (`rx_agc`). Seen 0. (R/W)

**DUMP_LANE3** Source of lane 3; 3 for receive I/Q. (R/W)

**DUMP_LANE2** Source of lane 2; 2 for receive I/Q. (R/W)

**DUMP_LANE1** Source of lane 1; 1 for receive I/Q. (R/W)

**DUMP_LANE0** Source of lane 0; 0 for receive I/Q. (R/W)

Four 6-bit lane selectors (lane n in bits 6n+5:6n) choose the internal sources
packed into a dump word; 0x000c2040 selects sources 0, 1, 2, 3: receive I/Q.
librftest's `mac_init()` writes 0x000c2040 here once; the library writes it
before every capture and ring run. The reading as lane selectors is upstream's.

Only sources 0 to 3 are ever used. The others could take work off the CPU;
lead, not tried.

Evidence:

- *working* `lib/esp_sdr/src/esp_sdr_priv.h:35-37`; *upstream* `modules/lib/esp-sdr/main/targets/esp32s3/receiver.c:159` (lane selectors)
- *decompile* S3 `mac_common.o` (`mac_init()`)
- *decompile* S3 `libphy.a` (lead)
- DUMP_RX_AGC: *upstream* `modules/lib/esp-sdr/main/targets/esp32s3/receiver.c:159`

<!-- svd:end -->

<!-- svd:registers:SRAM bank ownership -->

### SRAM bank ownership

#### Register SENSITIVE_INTERNAL_SRAM_USAGE_3_REG (0x600c101c)

Hands SRAM banks to the dump engine

| Bits | 31:4 | 3:0 |
|---|---|---|
| Field | (unknown) | SENSITIVE_INTERNAL_SRAM_MAC_DUMP_USAGE |

**SENSITIVE_INTERNAL_SRAM_MAC_DUMP_USAGE** One-hot: bit n hands bank n to the engine, for capture and playback alike; 0 gives every bank back to the CPUs. The HAL defines the field without a description. (R/W)

The banks by field bit:

| Bit | Bank | Use in esp_sdr |
|---|---|---|
| 0 | 0x3fcb0000, 64 KiB | ring (`CONFIG_ESP_SDR_RING`) |
| 1 | 0x3fcc0000 | second DAC and capture bank (`CONFIG_ESP_SDR_BANK1`), ring |
| 2 | 0x3fcd0000 | capture bank; the one `adctrig()` and `dactrig()` use |
| 3 | 0x3fce0000 | never: it holds ROM data |

The library saves the register and restores it after each use. Undocumented
behaviour:

- While the engine owns a bank the CPUs cannot reach any of it, so nothing else
  may live there; the linker snippets reserve the banks and lower
  `_heap_sentry`.
- CPU stores reach the DAC only if made while the CPU owns the bank; otherwise
  the DAC replays the old content.
- The engine follows a change of the field while it runs, in both directions:
  the ring splits one continuous capture into gapless units, the DAC switches
  banks mid-pass.
- Bank 3 holds ROM data (0x3fceffxx); handing it to the engine wedges the
  board, USB and shell die.

Evidence:

- `lib/esp_sdr/src/esp_sdr_rx.c:246-278`, `lib/esp_sdr/src/esp_sdr.c:123-133` (save and restore)
- `lib/esp_sdr/esp_sdr_bank_s3.ld:4-34` (reserved banks)
- *measured* `lib/esp_sdr/src/esp_sdr_tx.c:346-349` (CPU stores and the DAC)
- *measured* [Gapless receive](../../samples/rings-s3.md#circular-capture); `lib/esp_sdr/src/esp_sdr_priv.h:237-245` (a change while running)
- *measured* bench 2026-10-05, `lib/esp_sdr/esp_sdr_bank_s3.ld:43-47`; *upstream* `modules/lib/esp-sdr/main/common/ring_capture.h:26` (bank 3)
- SENSITIVE_INTERNAL_SRAM_MAC_DUMP_USAGE: `modules/hal/espressif/components/soc/esp32s3/register/soc/sensitive_reg.h:101-107`

<!-- svd:end -->

<!-- svd:registers:AGC force -->

### AGC force

#### Register AGC_FORCE_REG (0x6001c02c)

Forced receive gain index, force bit and largest calibrated index

| Bits | 31:24 | 23 | 22:15 | 14:8 | 7:0 |
|---|---|---|---|---|---|
| Field | AGC_FORCE_INDEX | AGC_FORCE_EN | (unknown) | AGC_GAIN_MAX | (unknown) |

**AGC_FORCE_INDEX** Forced receive gain index. (R/W)

**AGC_FORCE_EN** Force: 1 holds the index, 0 hands the gain to the AGC. (R/W)

**AGC_GAIN_MAX** Largest calibrated gain index, 0 to 82, written by the PHY when it builds the gain table (capped at 82). Larger reads point at uncalibrated slots; the library treats them as 0. (R/W)

Upstream calls the register AGCPWR_CTRL7. The PHY's `rom_agc_reg_init()` pulses
AGC_FORCE_EN (bit 23) with index 0x32. The ESP32-C6 has the same layout. Levels
with a 50 ohm load: AGC -25.7, index 0 -46.0, 40 -39.0, 60 -27.0,
82 -19.9 dBFS.

- `force_rx_gain(force, index, 0)` also calls `bt_rx_force(0)`, which clears
  AGC_R80_REG bits 7:6 and steps FE_R110_REG bits 9:8 through 2, 3 and 0.
- A forced gain is occasionally lost; this register does not show it
  ([Gain](../../radio/gain.md#lost-forced-gain)).
- A new forced index alone can leave stale receive state, so a gain change
  reruns the front-end setup.

Evidence:

- *decompile* S3 `phy_reg.o` (`rom_agc_reg_init()`)
- *measured* bench 2026-10-05 (levels)
- *decompile* S3 `phy_test.o` (`bt_rx_force(0)`)
- *upstream* `modules/lib/esp-sdr/main/targets/esp32s3/receiver.c:107-113`; `lib/esp_sdr/src/esp_sdr_rx.c:164-166` (gain change)
- AGC_FORCE_INDEX: *decompile* S3 `phy_test.o`; *working*
- AGC_FORCE_EN: *decompile* S3 `phy_test.o`; *working*
- AGC_GAIN_MAX: *working* `lib/esp_sdr/src/esp_sdr_rx.c:29-34`; *decompile* S3 `phy_rx_gain.o`; *upstream* `modules/lib/esp-sdr/main/common/burst_gain.h:1-4, 29-37`

#### Register AGC_R6C_REG (0x6001c06c)

AGC RSSI; lead, not tried

| Bits | 31:16 | 15:8 | 7:0 |
|---|---|---|---|
| Field | (unknown) | AGC_RSSI | (unknown) |

**AGC_RSSI** AGC RSSI. With the CCA busy counters (BB_CCA_BUSY_CNT0_REG to BB_CCA_BUSY_CNT2_REG) a candidate for 802.15.4 energy detection and CCA, work it could take off the CPU; lead, not tried. (RO)

Evidence:

- AGC_RSSI: *decompile* S3 `libphy.a`

#### Register AGC_R80_REG (0x6001c080)

Unknown; bits 7:6 cleared by `bt_rx_force(0)`

| Bits | 31:8 | 7:6 | 5:0 |
|---|---|---|---|
| Field | (unknown) | AGC_B7_6 | (unknown) |

**AGC_B7_6** Cleared by `bt_rx_force(0)`, which `force_rx_gain(force, index, 0)` calls (see AGC_FORCE_REG). (R/W)

Evidence:

- AGC_B7_6: *decompile* S3 `phy_test.o`

<!-- svd:end -->
