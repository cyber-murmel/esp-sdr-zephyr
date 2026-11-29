## The S3 layer as built

`include/esp_sdr/esp_sdr_dma.h` and `lib/esp_sdr/src/esp_sdr_dma.c` (Kconfig `ESP_SDR_DMA`, S3
only, off by default in `tests/bench/wpan`, on in `tests/bench/rfprobe`, see "Open crash"). It is the S3 backend of the layer above: `gdma_ll.h` calls, a pair of
GDMA channels in memory-to-memory mode (`mem_trans_en`), polled, no interrupt. The code is in
flash; an IRAM start and wait is a later step if a caller needs it.

| Piece | What it does |
| --- | --- |
| `esp_sdr_dma_claim()` / `_release()` | One of the five channel pairs, from channel 4 down; bus clock on, only the claimed channel reset, never the controller |
| `struct esp_sdr_dma_job` | Two caller-owned descriptor lists: `tx` reads the pieces, `rx` writes the contiguous destination |
| `esp_sdr_dma_gather_build()` | Pieces `(src, len)` (each up to 4092 B) into one destination, the source list ending in EOF; the destination list is cut at 4092 B |
| `esp_sdr_dma_copy_build()` | The same for one source cut into pieces of a chosen size |
| `esp_sdr_dma_desc_set_buf()` | Re-points a built source descriptor: the per-ACK cost of a gather whose lengths do not change |
| `esp_sdr_dma_start()` / `_wait()` / `_done()` | Reset the pair, re-arm the destination list, start; poll the RX success EOF (errors reset the pair) |
| `esp_sdr_dma_burst()` | 16 byte INCR bursts on both channels (pieces, source and destination multiples of 16) |
| `esp_sdr_dma_in_bank()` | The guard's test |

Decisions:

- **Channel ownership.** Zephyr's `dma_esp32_gdma` driver owns the controller when the `dma` node
  is enabled; the S3 devicetree leaves it `disabled`, and only the XIAO's `procpu_sense` board
  overlay enables it (for the camera and sensor variant, which no app of this repo builds). So
  the library keeps its own claim mask and `ESP_SDR_DMA` depends on `!DMA_ESP32`: the two never
  share the controller. It resets only its channel, because a controller reset would stop any
  other user (the S31 note above, "every run resets the whole AXI GDMA group"). SPI, LCD_CAM and
  I2S users that go through Zephyr's driver exclude the layer; one that drives `gdma_ll` itself
  has to pick another channel.
- **Banks.** A source or destination inside bank 2, bank 1 (`ESP_SDR_BANK1`) or bank 0
  (`ESP_SDR_RING`) is refused with `-EACCES` unless the caller passes
  `ESP_SDR_DMA_CPU_OWNS_BANKS`: no capture, ring or loop transmit may run. The test uses the linker
  symbols of `esp_sdr_bank_s3.ld`. `esp_sdr_bank_usage()` returns the usage word to write, not a
  state, so it cannot serve as a check.
- **Descriptors** are refused in any bank, flag or not. In the image they cannot be there: the
  S3 snippet already asserts that the DRAM image ends below the lowest bank, so descriptor arrays
  in `.bss` need no linker change (`tests/bench/wpan` keeps 300 + 8, 3696 B of DRAM).
- **Source and destination** words: destination 4-byte aligned and the total a multiple of 4;
  bursts need multiples of 16.

### The bench

`probe dma sram|reg` in `tests/bench/rfprobe` (`src/dmabench.c`, shell commands of the S3 build), and
`wpan bench dma ack` in `tests/bench/wpan` (radio off, one `wpan on` since boot: the ACK code needs the
802.15.4 driver):

- `probe dma sram`: the bank (the CPUs' while nothing captures or loops) as source and
  destination, one 4092 B descriptor, then 16 KiB in pieces of 4092, 1600, 400, 160 and 80 B (the
  last four also with bursts of 16): CPU cycles to write the lists, DMA cycles from start to EOF,
  cycles per descriptor, MB/s, the result compared with the source; `memcpy` of 16 KiB for
  reference; a loop of 1024 CPU reads alone and while a 1600 B chain runs, over image data and
  over the destination. Moved from `wpan bench dma sram`, where the numbers below were taken
  (bank 1 to bank 2).
- `wpan bench dma ack`: the 289 slots from slot 416 of a 5-byte ACK gathered from the template
  table into bank 2, compared word for word with `ieee154_dsp_tx_gen()` (the CPU build, run under
  the ring's conditions). It reports the full list write, the pointer patch of an already built
  list (`tail_patch()`, what an ACK needs: lengths and links are fixed), the start call and the
  DMA time.
- `probe dma reg [mac]`: one 32-bit GDMA write into `RTC_CNTL_STORE7` (a scratch register of the
  always-on RTC block, used by the deep sleep wake stub only, no clock gate to stall the bus), or
  with `mac` into the Wi-Fi MAC dump engine's `DUMP_CONFIG_REG` (0x60033d90, radio initialised
  once, dump engine idle), with both PMS violation monitors (`DMA_APBPERI` and `BACKUP_BUS`)
  armed, then a read back, the old value restored. Experiment 8, result below.

### Measured numbers

DevKitC (S3, 240 MHz), the earlier `wpan bench dma` (now `probe dma sram` and `wpan bench dma ack`), bank 1 to bank 2, best of 4. Setup is the CPU time to write
both lists; a descriptor costs the CPU about 37 cycles to write.

| Row | Setup (CPU cycles) | DMA cycles | Cycles per descriptor | MB/s | Bursts of 16: DMA cycles, MB/s |
| --- | --- | --- | --- | --- | --- |
| 1 x 4092 B | 363 | 19079 | 19079 | 51.5 | n/a |
| 16 KiB in 5 x 4092 B | 535 | 74689 | 14937 | 52.6 | n/a |
| 16 KiB in 11 x 1600 B | 745 | 74841 | 6803 | 52.5 | 62487, 62.9 |
| 16 KiB in 41 x 400 B | 1795 | 75666 | 1845 | 52.0 | 63108, 62.3 |
| 16 KiB in 103 x 160 B | 3965 | 77358 | 751 | 50.8 | 64406, 61.1 |
| 16 KiB in 205 x 80 B | 7535 | 80102 | 390 | 49.1 | 66545, 59.1 |
| `memcpy` of 16 KiB (CPU) | | 10281 | | 382 | |

The transfer is bandwidth bound at about 50 MB/s (62 with bursts): the descriptor fetch costs
about 3 % at 80 B pieces. The CPU copies the same bank to bank at 7 times the speed. A CPU read
loop (1024 words) is not slowed by a chain running (image 4641 against 4500 cycles, destination
bank 4108 against 4107): the copy overlaps CPU work.

| ACK tail gather (289 slots, 23120 B) | Cycles |
| --- | --- |
| CPU build, ring conditions (item 3: 11.9k) | 11864 |
| Gather: write both lists whole | about 21.5k to 28.8k (first run cold) |
| Gather: patch the 289 pointers | 8140 (28 a slot, not the 7 estimated) |
| Gather: start call | 580 (4563 on a cold cache, code in flash) |
| Gather: patch + start, the CPU side | 8672 |
| Gather: DMA, start to EOF | 112702 (469 us) |
| Gather with bursts: DMA, start to EOF | 93574 (389 us) |
| Words differing from the CPU build | 0 |
| GDMA write to a peripheral register (`RTC_CNTL_STORE7`, `DUMP_CONFIG_REG`) | refused by the GDMA (IN_DSCR_ERR), nothing written; see "Experiment 8" below |

### Experiment 8: the GDMA cannot write a register

Measured 2026-11-24 on the DevKitC (`probe dma reg`, the same code ran first as
`wpan bench dma reg`): a memory-to-memory GDMA write of one word to `RTC_CNTL_STORE7`, and to
`DUMP_CONFIG_REG`, ends with the RX channel's raw `IN_DSCR_ERR` (0x8), the descriptor's owner bit
still set and the destination unchanged. Neither PMS monitor records a violation
(`SENSITIVE_DMA_APBPERI_PMS_MONITOR_*` for the GDMA's APB side, `SENSITIVE_BACKUP_BUS_PMS_MONITOR_*`
for the backup bus). So it is an address check of the GDMA itself (a destination in peripheral
space is a descriptor error), not a permission: no PMS flag, world or lock changes it. The CPU
writes both registers fine. Experiment 8 on the S3 therefore ends here for the GDMA; the other DMA
of the chip does write registers (next section).

### Decision

**The CPU build of the ACK tail stays.** The tail is built between the frame's end and the ACK
(192 us turnaround, [IEEE 802.15.4](../../modem/ieee802154.md)), and the gather alone takes 389 us
with bursts, 469 us without: it cannot finish in time, whatever it overlaps. It would also save
only about 3.2k CPU cycles of 11.9k, because writing the pointers costs 8.7k. A gather would pay
for waveforms built well before they are sent (a burst queued ahead, a frame prepared while the
radio listens), not for the ACK. `wpan bench dma ack` prints the verdict against both the CPU cycles
and the 192 us.

### Open crash

With `CONFIG_ESP_SDR_DMA=y`, the earlier `wpan bench dma sram` (that bench has moved to
`probe dma sram` in rfprobe, which has no `wpan on`, so this cannot be reproduced from wpan now)
followed by `wpan on` resets the DevKitC a few
seconds after "radio on: 0": reset reason 0x7 (TG0WDT_SYS_RST), saved PC `_DoubleExceptionVector` <!-- term-ok -->
(`xtensa_asm2_util.S:649`), no fatal dump, garbage on the UART just before. `wpan on` alone and
`wpan bench dma ack` followed by `wpan on` are fine. The cause is not found. Checked by reading:
every chain ends (`next` NULL, EOF on the last source descriptor, sizes exact, the last
destination descriptor holds the rest); sources, destinations and lists are 4-byte aligned and
inside banks 1 and 2 and the image; nothing a chain targets is on a stack; `wait` now waits for
the channel to go idle, `release` stops and resets it; the ring rewrites the ACK head
(`ack_prefix()`) before each run, so bank 2's contents do not matter. Left unexplained: what
`sram` does that `ack` does not (16 KiB random fill of bank 1, chains into bank 2 from word 0, the
overlap rows with interrupts off, the shell stack, 2560 B with `cmd_bench` 240 B and `dma_row` 144
B added). The bench now prints the address ranges and checks canary words after both buffers on
every row. So the option is off by default in `tests/bench/wpan` (`-DCONFIG_ESP_SDR_DMA=y` builds `bench dma ack`
only); the layer and its numbers stay. In rfprobe, which has the option on, `probe dma sram`
followed by `probe f 2440`, `probe rx 4096` and an 8 s `probe tone on` did not reset the DevKitC
(2026-11-24, uptime kept counting): the radio alone does not bring it back, so it needs something
wpan's path adds (the ring, the ACK build into bank 2). Still open.

### Rules learned

- The controller is gated and held in reset after boot; with Zephyr's driver off the layer
  enables the clock and resets the controller when it was not running (first claim).
- A chain into a bank must be waited for before the radio may take that bank:
  `esp_sdr_dma_wait()` also waits for the FSM to go idle, `esp_sdr_dma_start()` refuses
  while a chain runs (`-EBUSY`), `esp_sdr_dma_release()` stops and resets the channel.
