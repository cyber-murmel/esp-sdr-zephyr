## How to read this page

### Conventions

- The register part follows Espressif's technical reference manual: a register summary, then each
  register with a bit-field table and its fields' descriptions.
- The table's Init row, where present, is the value after the PHY's initialization (written by
  the vendor's init code or read on the bench after it), not the reset value.
- "(unknown)" marks bits nobody has tied to a function yet, "(documented)" bits that Espressif's
  SVD documents in a register this page only adds to.
- Names are spelled as in Espressif's headers (`REGISTER_REG`, `FIELD`): Espressif's own for the
  registers its SVD has (RTC_CNTL_USB_CONF_REG, SENSITIVE_INTERNAL_SRAM_USAGE_3_REG), this
  project's elsewhere, also for the registers under "Baseband" that this page adds to Espressif's
  BB peripheral.
- Access: R/W read and write, RO read only (set by the hardware), WO written only (reads
  unknown). It is inferred from the vendor code and this project's use.
- Analog I2C registers are 8 bits wide and addressed `block:reg` with a decimal register number:
  `0x62:12[3:2]` is bits 3:2 of register 12 in analog block 0x62. Upstream esp-sdr uses the same
  form.
- The analog blocks are not memory-mapped: see
  [Transceiver](../../radio/transceiver.md#analog-i2c-access) for how the library reaches them and
  which block is which.

### Generator

The register part is generated from [esp32s3.svd](../../registers/esp32s3.svd), a CMSIS-SVD file of
this project's additions to Espressif's SVD ([espressif/svd](https://github.com/espressif/svd) at
be20aa1), by `doc/registers/svd2md.py`. Edit the SVD, then run the script.

### Evidence sources

- Evidence paths are relative to this repository (`lib/`, `doc/`, ...) or, for files outside it,
  to the west workspace: `modules/lib/esp-sdr/` is upstream esp-sdr (commit 1fe5535),
  `modules/hal/espressif/` the HAL.
- `git show <commit>:<path>` cites a file at an older upstream commit: run it in
  `modules/lib/esp-sdr/`.
- "Bench" with a date is a measurement with scratch tools that are not in the repository.

| Bench dates | Boards |
|---|---|
| 2026-10-05 and 06 | two XIAO ESP32S3 |
| 2026-10-07 to 09 | one XIAO ESP32S3 next to one XIAO ESP32C6 |
| 2026-10-11 | the same pair: the C6 transmitting into the S3 over coax, the S3's receive gain fixed at index 0 |

#### Decompiled objects

- Entries marked decompile cite the blob object they were read from, as in "S3 `phy_i2c.o`", and
  the function where the text names one.
- The `phy_*.o` objects except `phy_test.o` are members of
  `modules/hal/espressif/zephyr/blobs/lib/esp32s3/libphy.a`.
- `bb_common.o`, `crypto_common.o`, `esp_phy_api.o`, `mac_common.o`, `phy_test.o`, `rf_test.o` and
  `wifi.o` are members of `zephyr/blobs/lib/esp32s3/librftest.a` (esp-phy-lib e37ecdc9).
- Decompiled C drops the arguments of indirect calls, so argument values come from the
  disassembly.
- ROM addresses refer to `esp32s3_rev0_rom.elf` of esp-rom-elfs 20230320.

### Confidence levels

| Confidence | Meaning |
|---|---|
| measured | Seen on the bench boards or on air between them. |
| working | The library depends on it and works; the meaning is not proven beyond that. |
| upstream | Stated by upstream esp-sdr (code, comments, docs); not re-checked here. |
| decompile | Read from vendor code (decompile or disassembly); not confirmed on hardware. |
| speculative | A guess. Treat the field as unknown. |

### Reading the decompile

The PHY calls ROM helpers through the function table `g_phyFuns` (ROM image at `.data_phyrom`,
0x3fcef3d8). The slots that this page and [Transceiver](../../radio/transceiver.md) cite:

| Slot | Function |
|---|---|
| 0x28 | `get_data_sat(value, max, min)` |
| 0x5c | `mhz2ieee` |
| 0x6c | `bb_bss_cbw40` |
| 0xbc | `force_txon` |
| 0x154 | `get_i2c_read_mask` |
| 0x158 | `get_i2c_mst0_mask` |
| 0x15c | `get_i2c_hostid` (libphy's) |
| 0x160, 0x164 | `enter/exit_critical_phy` (empty) |
| 0x168 | `chip_i2c_readReg_org` |
| 0x16c, 0x18c | `chip_i2c_readReg/writeReg` (libphy's) |
| 0x188 | `i2c_readReg(block, host, reg)` |
| 0x190 | `i2c_writeReg(block, host, reg, data)` |
| 0x194 | `i2c_readReg_Mask(block, host, reg, msb, lsb)` |
| 0x198 | `i2c_writeReg_Mask(block, host, reg, msb, lsb, data)` |
| 0x1d4 | `chan_to_freq` |
| 0x200, 0x204 | `phy_en/dis_hw_set_freq` (libphy's) |
| 0x20c | `write_pll_cap` (libphy's) |
| 0x210 | `set_tx_gain_mem` |

Evidence: *decompile* S3 ROM image, S3 `phy_init.o`.
