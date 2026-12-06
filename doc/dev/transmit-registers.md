# Transmit registers

<!-- nav-start -->
Previous: [Transceiver registers](transceiver-registers.md) · Up: [Reference](index.md) · Next: [Analog I2C](analog-i2c.md)
<!-- nav-end -->

This page holds the addresses, bit fields, memory groups and bench dates behind [Transmit](../samples/transmit.md): the dump engine as the ESP32-C5 and the ESP32-S31 use it for loop transmit, and the cost of the front-end switch. Register pages of the chips: [ESP32-S3 registers](registers-esp32s3.md), [ESP32-C6 registers](registers-esp32c6.md).

## ESP32-C5 dump engine

- The dump engine (`0x600a900c`) plays up to 16383 words (I 9:0, Q 19:10) out of the bank, at 80 MS/s, or at 40 MS/s with bit 17 (upstream's layout; the C6 uses bit 15 instead).
- Bits 14 to 16 are no rate field on the C5: with them the pass time is not proportional to the count, and some codes never set DONE.
- A repeat count (bits 27:20, with LOOP) plays the passes back to back: 255 passes of 16000 words took 12240047 cycles against 12240000 for the samples.
- Repeat count 0 with LOOP plays until RUN clears, and its seam is invisible: a C6 capture folded at the loop period shows no step above 1 degree, where one lost sample would make 31.5.
- Restarting a finished pass from the CPU leaves a hole of 35 to 37 samples at 80 MS/s, about 0.45 us: the poll, and about 0.25 us until the engine plays. So periodic content uses the repeat count.
- The level follows the samples times the DAC scale register; the register and the compression are in [Gain](../radio/gain.md#level-per-chip).

## ESP32-S31 DAC reader

The S31 has a DAC reader at `0x2010900c`, the dump block's third word as the C5's trigger. No vendor code, ROM or upstream program writes it (upstream only clears bit 31 before receive), so all of this was measured on the VIEWE board.

The tools were a scratch probe, rfprobe's `probe tx replay` and `tests/integration/esp_sdr_replay_api`, heard on the XIAO ESP32-S3 (`tmp/s31/tx/replay_s*.py` and `replay_lib*.py` in the workspace).

### Fields

The fields are as on the C5 but for the rate:

| Field | Bits | Behaviour |
|---|---|---|
| RUN | 31 | plays while set |
| REPEAT | 27:20 | with LOOP, n passes back to back; 0 plays until RUN clears |
| LOOP | 19 | cleared while it plays, it ends the pass and sets DONE |
| DONE | 18 | read only |
| COUNT | 16:0 | counts up to `0x10000` finish; `0x10001` never sets DONE |

- Bit 17 does not latch: there is no rate bit.
- A finite pass does not hold its last word.

### Rate field

The rate is the capture's field, `0x20109008` bits 24:21:

| Field value | CPU cycles a word | Rate at 320 MHz |
|---|---|---|
| 0 | 4 | 80 MS/s |
| 1 | 8 | 40 MS/s |
| 3 | 16 | 20 MS/s |
| 4 | 24 | |

- The other values are unmeasured.
- 255 passes of 16000 words at 80 MS/s take the samples' cycles and 89 more.

### Memory groups

- It plays the group that `HP_SYSTEM_TCM_DATA_DUMP_CTRL_REG` hands the engine, from its first word: `0x00ff0000` is the group at `0x2F040000`. Written during play, `0x0000ff00` moves it to the group at `0x2F020000`, from the same index (heard on air, [S31 findings](txs-board-findings.md#measured-2026-11-25-the-dump-engine-and-its-groups)).
- With nothing owned it plays nothing: a receiver's spectrum of 2026-11-08 shows the tone with group 2 owned and none with nothing owned. The DONE flag does not tell the two apart (it rises in both).
- Whether it plays the upper group (`0xff000000`) was not measured on air: a log of 2026-11-08 has only the DONE flag for it, and that proves nothing ([S31 findings](txs-board-findings.md#measured-2026-11-25-the-dump-engine-and-its-groups)).
- The index wraps at the group's 32768 words.
- It writes nothing: the group, the vector table and the IRAM code read the same afterwards.
- The CPU runs on while it plays: sleeps, a 1 ms timer and a busy wait keep time, and the IRAM code is unchanged (the test).
- What the library reserves for it is in [SRAM bank ownership](../samples/chain.md#sram-bank-ownership).

### Words and level

- The words are the TX DC value's (I 9:0, Q 19:10), with the chain on as for the paced path.
- `0x2010040c`'s source bits do not matter.
- The DAC scale bytes and the levels they give are in [Gain](../radio/gain.md#level-per-chip); the image, the LO leakage and the level of a tone are in [Impairments](../radio/impairments.md#transmit-per-chip).

## Paced transmit registers

| Chip | TX DC value register | Fields |
|---|---|---|
| ESP32-C5 | `0x600a0c08` | bit 26 enables the injection |
| ESP32-S31 | `0x20100c08` | I 9:0, Q 19:10 |

The IQ estimator of the C5 is the C6's, 0x24 lower. The paced table of [Paced streams](../samples/paced.md) names the registers in words.

## Front-end switch cost

Measured on 2026-10-12 on the XIAO S3 against the C6, with `esp_sdr_tx_loop_begin()` and `_end()` and the 50 us settle: RX to TX 143 to 156 us, TX to RX 140 to 158 us. Per call, in cycles at 240 MHz:

| RX to TX | Cycles | TX to RX | Cycles |
|---|---|---|---|
| `rom_pbus_workmode()` | 1811 | `phy_stop_tx_tone(1)` | 4512 |
| `rom_pbus_xpd_rx_on(0)` | 753 | `force_txon_mode(0, ...)` | 365 |
| `rom_pbus_xpd_tx_on(1)` | 1092 | workmode, xpd tx off, rx on, rxclk | 2533 |
| `force_tx_gain()` | 9013 to 9511 | `force_rx_gain()` | 9767 to 11822 |
| `tx_lo_select()` (I2C) | 2766 | `rx_lo_select()` (I2C) | 1720 |
| `force_txon_mode(1, ...)` | 2227 | filter code (I2C) | 1412 |

The two gain calls are half of it.

## Taught in

- [Transmit](../samples/transmit.md): loop transmit, turnaround and switch cost in prose.
- [Paced streams](../samples/paced.md): the paced registers.
- [Radio comparison](../radio/comparison.md): the acquisition modes per chip.

<!-- nav-start -->
Previous: [Transceiver registers](transceiver-registers.md) · Up: [Reference](index.md) · Next: [Analog I2C](analog-i2c.md)
<!-- nav-end -->
