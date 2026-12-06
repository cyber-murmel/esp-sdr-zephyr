# Shell benches

<!-- nav-start -->
Previous: [rfprobe reference](index.md) · Up: [rfprobe reference](index.md) · Next: [Shell command details](commands.md)
<!-- nav-end -->

The `probe` shell commands of the [rfprobe](../../../tests/bench/rfprobe/README.rst) bench that measure single mechanisms: the S3's I2S divider, its two DMAs, the crystal calibration and the gapless rings of the S31 and C5. Read it to find a command's arguments and what its output means. Part of the reference of rfprobe.

## I2S divider bench (S3)

`probe i2s <bck_div> [pattern hex] [slot bits] [src MHz]` programs I2S0 TX straight through the
hal LL, not Zephyr's I2S driver.

### Settings

- Source clock: 160 (PLL_F160M, default), 240 (PLL_F240M) or 40 (XTAL) MHz.
- The mclk divider is fixed at 2.
- The bit clock divider is `bck_div`. The hal writes the field as `bck_div - 1`, so 1 puts 0 in
  `tx_bck_div_num`.
- Slot width: 1 to 32 bits (default 32).
- The pattern word (default `55555555`, the data pad toggles every bit) comes from a one-descriptor
  GDMA ring on channel 0.
- Bit rate = source / (2 * bck_div).
- The data goes to GPIO4 and its GPIO-matrix inverse (`inv_sel`) to GPIO5. Nothing may be wired to
  them: they are free on the DevKitC (no strapping, flash, PSRAM, USB or UART pin; I2C1 and TWAI are
  disabled).
- The `esp32s3_devkitc` build needs no PSRAM overlay.

### Readback and output

Both pads are read back through the matrix into four PCNT units (D edges, D edges while DN is high,
DN edges while D is high, DN edges) and into one `GPIO.in` snapshot per sample. The output holds:

- configured and expected rates;
- measured rising edges per second on both pads;
- the measured bit rate (edges * 32 / rising edges per word);
- held-1 and held-0 pad levels, same-level samples and PCNT overlap per mille;
- `complementary: yes|no` (held levels swap, same-level and overlap each under 1 %);
- the registers, with `tx_bck_div_num` read back.

### Limits

- PCNT counts on the 80 MHz APB clock and needs pulses of at least one APB cycle. So rising edges
  beyond about 40 MHz (bit rates above 80 Mb/s for the alternating pattern) are not counted
  reliably: measure at a larger `bck_div` and extrapolate.
- The pad itself is limited to about 40 MHz through the matrix.
- Counts wrap at 32767, and the gate loop (10 ms, interrupts locked) folds in the limit events.
- The overlap figures are only meaningful where the edges are well inside the PCNT limit.

## DMA benches (S3)

`probe dma` (`src/dmabench.c`, `CONFIG_ESP_SDR_DMA`, on in the S3 build) measures the S3's two
DMAs as the radio's register writers and chain starters (`esp_sdr_dma.h`, design and numbers in
[DMA chains](../../dev/dma-chains.md)). Nothing may capture, loop or ring while it runs: the
SRAM rows use the bank. The register rows use RMT RAM (idle, clock on only during the row,
saved and restored); only `regs mac` touches the radio (radio initialised once, dump engine
idle, value restored).

| Command | Effect |
| --- | --- |
| `probe dma sram` | GDMA SRAM to SRAM: 4092 B in one descriptor, 16 KiB in pieces of 4092 to 80 B (also with 16 byte bursts) against `memcpy`, and a CPU read loop during a chain |
| `probe dma reg [mac]` | one GDMA write into `RTC_CNTL_STORE7` (`mac`: the MAC's `DUMP_CONFIG_REG`) with both PMS monitors armed: refused with `IN_DSCR_ERR`, kept to document it |
| `probe dma regs [n]` | the backup DMA (peripheral register list engine at 0x6001A000) writes n words (default 1, 2, 4 up to 384) from SRAM into RMT RAM and reads them back: cycles of the start call, START to DONE (cold, warm), per word, words landed |
| `probe dma regs mac` | one word into `DUMP_CONFIG_REG` through `esp_sdr_bkdma_*` |
| `probe dma map` | the backup DMA's map mode (`ADDR_MAP_MODE`, `REG_MAP0..3`) by experiment: which words landed where |
| `probe dma kick` | the backup DMA stores a GDMA chain's link registers: CPU cycles of `esp_sdr_dma_start()` against one backup run, two runs (both orders) and one map run, to backup DONE and to GDMA EOF |

## Crystal calibration

How the measurement works is in [Crystal calibration](../../radio/crystal-calibration.md).

| Command | Effect |
| --- | --- |
| `probe cal lte [start MHz] [stop MHz] [gain\|-1]` | measure the crystal's error against an LTE cell (default band 1 downlink, 2110 to 2170 MHz), apply and store it with the die temperature; minutes. Where carriers fill the band nothing stands out of it: start = stop at a known carrier's center searches only there |
| `probe cal show` | correction in force, where it leaves the LO (whole kHz at the PLL), temperature, the stored record, its temperature points and what the model gives now |
| `probe cal set <ppb>` | apply and store a constant correction (drops the points) |
| `probe cal clear` | correction 0, nothing stored |
| `probe temp` | the die temperature |

## ESP32-S31 ring

| Command | Effect |
| --- | --- |
| `probe ring <MS/s> <s> [edge] [nodes] [pad] [pad] [dc]` | the gapless ring: its numbers, large samples in one node of 64, the DC servo to choose, then a dump of some nodes in base64, bytes, I then Q. A pad of -1 keeps the board's pads; a pad number chooses two lines' pads, the others as on the Function CoreBoard |
| `probe dc` | the DC servo at the fixed gain |

## ESP32-C5 diagnostic-bus ring

| Command | Effect |
| --- | --- |
| `probe diag level` | the nibble window (lsb) the signal needs |
| `probe diag run <s> [div] [lsb\|-1] [edge] [R]` | the gapless diagnostic-bus ring for s seconds: byte rate, skips, ppm against the system timer, sink cost |
| `probe diag snap [lsb\|-1] [bytes] [edge]` | the first ring bytes (Q nibble low, I nibble high), base64 |
| `probe diag iq <R> [pairs] [lsb\|-1]` | box16 and CIC output (2.5 MS/s / R), base64 |
| `probe diag poke [<addr> <clear> <set>]` | a register change applied once the dump engine runs (bench ablation); without arguments clears the list |
| `probe diag regs` | 0x600a9000, 0x600a9400 and 0x600a9c00 (64 words each) as the last run had them right after the pokes |

<!-- nav-start -->
Previous: [rfprobe reference](index.md) · Up: [rfprobe reference](index.md) · Next: [Shell command details](commands.md)
<!-- nav-end -->
