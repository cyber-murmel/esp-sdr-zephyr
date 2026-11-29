## How to read this page

### Conventions

The layout, the "(unknown)" marks, the access letters and the `block:reg` addressing of analog I2C
registers are those of the S3 page ([Conventions](../registers-esp32s3.md#conventions)). The C6
differs in these points:

- The table's Init row, where present, is the value after the PHY's initialization, read on the
  bench after it, not the reset value.
- "(documented)" marks bits that Espressif's SVD or headers document in a register this page only
  adds to.
- Names are spelled as in Espressif's headers (`REGISTER_REG`, `FIELD`): Espressif's own in the
  peripherals its SVD has (HP_SYS, IO_MUX, MODEM_SYSCON, MODEM_LPCON), this project's elsewhere.
- The analog blocks are not memory-mapped: see
  [Transceiver](../../radio/transceiver.md#analog-i2c-access) for how the library reaches them and
  which block is which.

### Generator

The register part is generated from [esp32c6.svd](../../registers/esp32c6.svd) the same way as the
S3's ([Generator](../registers-esp32s3.md#generator)).

### Evidence sources

- Evidence paths, `git show <commit>:<path>` citations and "Bench" dates read as on the S3 page
  ([Evidence sources](../registers-esp32s3.md#evidence-sources)).
- 34bb79b and e605684 are in the history of upstream's commit 1fe5535.
- "Build" with a date is the link map of an app of this repository built that day.

| Bench dates | Boards |
|---|---|
| 2026-10-07 to 09 | one XIAO ESP32C6 next to one XIAO ESP32S3 |
| 2026-10-11 | the same pair: the C6 transmitting into the S3 over coax, the S3's receive gain fixed at index 0 |

#### Decompiled objects

- Entries marked decompile come from `objdump` of the C6 blobs and of the C6 ROM:
  `modules/hal/espressif/zephyr/blobs/lib/esp32c6/libphy.a`,
  `zephyr/blobs/lib/esp32c6/librftest.a` and, where an entry names them, `libcoexist.a` and
  `libble_app.a` from the same directory as `libphy.a`.
- ROM addresses refer to `esp32c6_rev0_rom.elf` of esp-rom-elfs 20230320.
- An entry citing an S3 object, as in "S3 `phy_rfpll.o`", means a member of
  `modules/hal/espressif/zephyr/blobs/lib/esp32s3/libphy.a`.
- ESP32-C5 and ESP32-C61 entries marked decompile come from `objdump` of those chips' `libphy.a`,
  `libcoexist.a` and `libble_app.a` in `modules/hal/espressif/zephyr/blobs/lib/esp32c5/` and
  `esp32c61/`, their `librftest.a` from esp-phy-lib e37ecdc9, and their ROMs from esp-rom-elfs
  20260528.

### Confidence levels

The levels are those of the S3 page ([Confidence levels](../registers-esp32s3.md#confidence-levels)),
with one wider definition:

| Confidence | Meaning on this page |
|---|---|
| measured | Seen on the bench boards, on air between them, or in the link map of a build. |

### Reading the decompile

The C6 libphy calls ROM helpers through the function table `g_phyFuns`:

| Slot | Function |
|---|---|
| 0x50 | `i2c_readReg(block, host, reg)` |
| 0x58 | `i2c_writeReg(block, host, reg, data)` |
| 0x5c | `i2c_readReg_Mask(block, host, reg, msb, lsb)` |
| 0x60 | `i2c_writeReg_Mask(block, host, reg, msb, lsb, data)` |

Evidence: *decompile* C6 `libphy.a` `phy_rfpll.o`.
