## SRAM bank ownership

- The engine writes or reads one SRAM bank (64 KiB on the S3), selected one-hot in
  `MAC_DUMP_USAGE`.
- While it does, the CPUs cannot reach any of that bank, so nothing else may live there.
- Linker snippets reserve the banks. A link error "DRAM image overlaps the ... bank(s)" means the
  image grew into one.

### ESP32-S3

The engine's 64 KiB banks and the `ESP_SDR_HIGH_RAM` region sit at the top of internal DRAM, laid
out by the linker snippets `lib/esp_sdr/esp_sdr_bank*.ld` (picked in
`lib/esp_sdr/CMakeLists.txt`).

| Bank | Address | Use | Reserved by |
|---|---|---|---|
| 0 | 0x3fcb0000 | the ring (banks 0 to 2) | `ESP_SDR_RING` |
| 1 | 0x3fcc0000 | second bank, for DAC and capture; the ring | `CONFIG_ESP_SDR_BANK1`, which `ESP_SDR_TX` and `ESP_SDR_RING` select |
| 2 | 0x3fcd0000 | always used by the engine; the ring | always |
| `ESP_SDR_HIGH_RAM` | bank 2's end up to `DRAM_USER_END` (0x3fce9704) | buffers placed there | `ESP_SDR_HIGH_RAM` |

- Each snippet lowers `_heap_sentry` to its lowest bank, so the libc heap stays below it.
- Each snippet fails the link if the DRAM image grows into a bank.
- The bank-by-bit table is on [ESP32-S3 registers](../../dev/registers-esp32s3.md); the limits of
  the rest of internal RAM are in [Code placement](../../dev/code-placement.md).

### ESP32-C6

- The C6 engine takes a whole 128 KiB block.
- The gapless rotation needs two (blocks 1 and 2), and an image with the Wi-Fi driver fills blocks
  0 and 1. So the gapless ring needs the radio without the Wi-Fi driver (below), whose image fits
  block 0.
- The ownership register `HP_SYSTEM_SRAM_USAGE` is on
  [ESP32-C6 registers](../../dev/registers-esp32c6.md).

### ESP32-C5

- `SRAM_USAGE` (`0x60095004` bits 11:8) = 2 with `MAC_DUMP_ALLOC` (bit 16) puts the samples at
  0x40830000, 64 KiB into block 1.
- The CPU loses all of block 1, 128 KiB (0x40820000 to 0x4083ffff): reads return the last word it
  read there, writes are dropped, nothing faults.
- Blocks 0 and 2 stay with the CPU. Block 2 holds the ROM's data, so block 1 is the only capture
  bank.
- The dump engine owns all of block 1 while it plays: no diagnostic-bus ring meanwhile.
- How the image is split around the bank is in [Code placement](../../dev/code-placement.md).

### ESP32-S31

The S31's engine works in the TCM's 128 KiB groups. Group 2 is the one at 0x2F040000
(`lib/esp_sdr/Kconfig`, `ESP_SDR_S31_GROUP2`); group 3, the upper group, holds the ROM's data
and the bank.

| Path | Group it takes | When | What it means for the CPU |
|---|---|---|---|
| Snapshots ([Snapshots](../snapshots.md)) | the whole upper group, ROM data at the top included | while the engine writes | interrupts off, code and stack below the group, no ROM or PHY calls |
| Dump-engine ring ([Gapless receive](../rings.md)) | group 2 for its units; group 3 only while it copies a unit out of group 2 | group 2 for the whole run but for the turns; group 3 during a turn, up to 21 us | in group 2 CPU reads give the engine's words and CPU writes are lost; the other core waits in its stall interrupt during a turn |
| Loop transmit ([Transmit](../transmit.md)) | the group at 0x2F040000 (`0x00ff0000` in `HP_SYSTEM_TCM_DATA_DUMP_CTRL_REG`) | while it plays | the image must end below 0x2F040000 (`esp_sdr_bank_s31.ld` checks); a capture or the ring returns -EBUSY |
| diag16 ring ([Gapless receive](../rings.md)) | shares the loop transmit's group | while it runs | as for loop transmit |
| Ring stage of the Pcap engine ([Gapless receive](../rings.md)) | the bank (group 3), past the dump ring's words | during a dump-ring run | written from IRAM |

- The upper group with the ROM data stays the CPU's for loop transmit: owning it would take the ROM's data
  (PHY table, cache writeback) from the CPUs. Whether the engine would play it was not measured on air
  ([S31 findings](../../dev/txs-board-findings.md#measured-2026-11-25-the-dump-engine-and-its-groups)).
- A capture or the ring would write the ownership register, hence the -EBUSY while loop transmit plays.
