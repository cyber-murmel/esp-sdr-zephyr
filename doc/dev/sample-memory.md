# Sample memory

<!-- nav-start -->
Previous: [Code placement](code-placement.md) · Up: [Reference](index.md) · Next: [Rate measurements](rate-measurements.md)
<!-- nav-end -->

This page holds the addresses and evidence behind [The sample chain](../samples/chain.md): the SRAM banks and groups the dump engine takes on each chip, the C5 snapshot registers, the evidence for the sample word layout and the S3 comparison with and without the Wi-Fi driver.

## Bank ownership by chip

The engine writes or reads one SRAM bank at a time (64 KiB on the S3), selected one-hot in `MAC_DUMP_USAGE`. While it does, the CPUs cannot reach any of that bank. Linker snippets reserve the banks. A link error "DRAM image overlaps the ... bank(s)" means the image grew into one.

### ESP32-S3

The engine's 64 KiB banks and the `ESP_SDR_HIGH_RAM` region sit at the top of internal DRAM, laid out by the linker snippets `lib/esp_sdr/esp_sdr_bank*.ld` (picked in `lib/esp_sdr/CMakeLists.txt`).

| Bank | Address | Use | Reserved by |
|---|---|---|---|
| 0 | 0x3fcb0000 | the ring (banks 0 to 2) | `ESP_SDR_RING` |
| 1 | 0x3fcc0000 | second bank, for DAC and capture; the ring | `CONFIG_ESP_SDR_BANK1`, which `ESP_SDR_TX` and `ESP_SDR_RING` select |
| 2 | 0x3fcd0000 | always used by the engine; the ring | always |
| `ESP_SDR_HIGH_RAM` | bank 2's end up to `DRAM_USER_END` (0x3fce9704) | buffers placed there | `ESP_SDR_HIGH_RAM` |

- Each snippet lowers `_heap_sentry` to its lowest bank, so the libc heap stays below it.
- Each snippet fails the link if the DRAM image grows into a bank.
- The bank-by-bit table is on [ESP32-S3 registers](registers-esp32s3.md); the limits of the rest of internal RAM are in [Code placement](code-placement.md).

### ESP32-C6

- The C6 engine takes a whole 128 KiB block.
- The gapless rotation needs two (blocks 1 and 2), and an image with the Wi-Fi driver fills blocks 0 and 1. So the gapless ring needs the radio without the Wi-Fi driver, whose image fits block 0.
- The ownership register `HP_SYSTEM_SRAM_USAGE` is on [ESP32-C6 registers](registers-esp32c6.md).

### ESP32-C5

- `SRAM_USAGE` (`0x60095004` bits 11:8) = 2 with `MAC_DUMP_ALLOC` (bit 16) puts the samples at 0x40830000, 64 KiB into block 1.
- The CPU loses all of block 1, 128 KiB (0x40820000 to 0x4083ffff): reads return the last word it read there, writes are dropped, nothing faults.
- Blocks 0 and 2 stay with the CPU. Block 2 holds the ROM's data, so block 1 is the only bank the engine can use for a snapshot.
- The dump engine owns all of block 1 while it plays: no diagnostic-bus ring meanwhile.
- How the image is split around the bank is in [Code placement](code-placement.md).

### ESP32-S31

The S31's engine works in the TCM's 128 KiB groups. Group 2 is the one at 0x2F040000 (`lib/esp_sdr/Kconfig`, `ESP_SDR_S31_GROUP2`); group 3, the upper group, holds the ROM's data and the bank.

| Path | Group it takes | When | What it means for the CPU |
|---|---|---|---|
| Snapshots | the whole upper group (3), ROM data at the top included | while the engine writes | interrupts off, code and stack below the group, no ROM or PHY calls |
| Dump-engine ring | group 2 for its units; group 3 only while it copies a unit out of group 2 | group 2 for the whole run but for the turns; group 3 during a turn, up to 21 us | in group 2 CPU reads give the engine's words and CPU writes are lost; the other core waits in its stall interrupt during a turn |
| Loop transmit | the group at 0x2F040000 (`0x00ff0000` in `HP_SYSTEM_TCM_DATA_DUMP_CTRL_REG`) | while it plays | the image must end below 0x2F040000 (`esp_sdr_bank_s31.ld` checks); a capture or the ring returns -EBUSY |
| diag16 ring | shares the loop transmit's group | while it runs | as for loop transmit |
| Ring stage of the Pcap engine | the bank (group 3), past the dump ring's words | during a dump-ring run | written from IRAM |

- The upper group with the ROM data stays the CPU's for loop transmit: owning it would take the ROM's data (PHY table, cache writeback) from the CPUs. Whether the engine would play it was not measured on air ([S31 findings](txs-board-findings.md#measured-2026-11-25-the-dump-engine-and-its-groups)).
- A capture or the ring would write the ownership register, hence the -EBUSY while loop transmit plays.

## ESP32-C5 snapshot registers

| Field | Address and bits |
|---|---|
| Raw source (value 15) | `0x600a9008` bits 20:17 |
| Rate index | `0x600a9008` bits 23:21 |
| Count | `0x600a9008` bits 15:0: advances by 10 samples per 2.5 us at index 5 |
| Lanes | `0x600a9018`, as librftest's `adctrig()` |

## Sample word evidence

| Word | Chip | Grade and source |
|---|---|---|
| Receive, in the bank | ESP32-S3 | *measured* `include/esp_sdr/esp_sdr_rx.h:209-225`, bench 2026-10-05; *upstream* `modules/lib/esp-sdr/main/common/ring_capture.c:290, 857` |
| Receive, in the bank | ESP32-C6 | the same helpers as on the S3 (`include/esp_sdr/esp_sdr_rx.h:209-225`); not checked against a tone, so the I/Q order is assumed |
| Transmit, played by the DAC | ESP32-S3 | *measured* `include/esp_sdr/esp_sdr_tx.h:83-87` |
| Transmit, played by the DAC | ESP32-C6 | *measured* bench 2026-10-11 (tone side and image) |

- Receive, bits 31:20: on the S3 unused here, though upstream reads bits 27:20 as gain metadata (unverified); on the C6 not stated.
- The orientation was found on the S3 by detuning only the receive LO against a known carrier: with I taken from the low field, a tone below the LO showed up above it.
- Upstream's code comments call the low field I (`modules/lib/esp-sdr/main/targets/esp32s3/s3_unpack.S:7`, carried into `lib/esp_sdr/src/esp_sdr_ring_fir.S:12`).
- Upstream's docs say the raw ring comes out spectrally inverted, so hosts conjugate (`modules/lib/esp-sdr/docs/iq-stream.md:32-35`): the same finding from the other side.
- The ring keeps upstream's kernels, filters `j conj(z)` and swaps the outputs (`lib/esp_sdr/src/esp_sdr_ring.c:214-216`).
- Packed form: IQ8 is bits 19:12 then 9:2 (I then Q; `include/esp_sdr/esp_sdr_rx.h:231-238`).

## PHY-only against the Wi-Fi driver on the S3

*Measured* on an S3 board, the same builds with the Wi-Fi driver and without it (`CONFIG_ESP_SDR_PHY_ONLY`). No bench log is linked for this run.

| Measure | With the Wi-Fi driver | Without it |
|---|---|---|
| Noise floor on the AGC (`wpan measure`) | about -33 dBFS | the same within 0.7 dB |
| Noise floor at a forced gain | about -55 dBFS | the same within 0.7 dB |
| `apps/osmosdr` at 250 kS/s | no overflows | no overflows; filter cycles and 1.25 M samples transmitted the same |
| `tests/bench/wpan` | frames and ACKs both ways | the same |
| DRAM image end below bank 0, before shrinking the heap | `osmosdr` 1.7 KB, `wpan` 56 B | `osmosdr` 31.8 KB, `wpan` 23 KB (about 30 KB lower) |
| Signed image | | about 300 KB smaller |
| Kernel heap peak in `osmosdr` | about 12 KB | 2184 bytes |

## Taught in

- [The sample chain](../samples/chain.md): the sample word, the hardware and the bank ownership in words.
- [Snapshots](../samples/snapshots.md): the C5 snapshot registers.
- [Gapless receive](../samples/rings.md): the groups the S31 rings take.
- [Transmit](../samples/transmit.md): the banks and groups loop transmit plays from.

<!-- nav-start -->
Previous: [Code placement](code-placement.md) · Up: [Reference](index.md) · Next: [Rate measurements](rate-measurements.md)
<!-- nav-end -->
