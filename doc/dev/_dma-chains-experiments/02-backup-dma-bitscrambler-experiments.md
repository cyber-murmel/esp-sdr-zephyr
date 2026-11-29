## The S3 backup DMA (register lists)

Part of the same files (`esp_sdr_bkdma_*`, `include/esp_sdr/esp_sdr_dma.h:148` ff.,
`lib/esp_sdr/src/esp_sdr_dma.c:386` ff., Kconfig `ESP_SDR_DMA`). The S3 has a second DMA that the
GDMA layer does not use: the peripheral backup DMA (the "APB backup DMA"), which the ROM uses to
save and restore peripheral registers around sleep. It copies a list of words between SRAM and the
APB address space and, unlike the GDMA, writes registers.

**Base address, and a hal bug.** The block is at **0x6001A000**. The hal's
`DR_REG_PERI_BACKUP_BASE` was 0x6002A000
(`components/soc/esp32s3/register/soc/reg_base.h:44`); that address reads 0 and ignores writes.
The right one comes from the ROM: `ets_backup_dma_copy` (0x40000624, `esp32s3.rom.ld:30`, a jump to 0x40041804 and from there to the
worker at 0x400416a0) programs 0x6001A000, found by dumping the ROM with `devmem`. The hal
line is fixed in this workspace (the value above); nothing else in the hal or in Zephyr names the
block (no linker symbol, no devicetree node). Without the fix every `PERI_BACKUP_*` macro points
at the wrong place.

**Fields** (`soc/peri_backup_reg.h`, names as the hal has them):

| Register (offset) | Field | Meaning, as measured |
| --- | --- | --- |
| clock | `SYSTEM_PERIP_CLK_EN1_REG` `SYSTEM_PERI_BACKUP_CLK_EN`, reset `SYSTEM_PERIP_RST_EN1_REG` `SYSTEM_PERI_BACKUP_RST` | gated and held in reset after boot; the claim enables and releases them |
| `CONFIG` (0x0), reset value 0x6480 | `ENA` bit 31 | engine enable |
| | `TO_MEM` bit 30 | 0 SRAM to registers, 1 registers to SRAM |
| | `START` bit 29 | write trigger |
| | `SIZE` bits 28:19 | a word count (SIZE 1 wrote one word), at most 1023 |
| | `TOUT_THRES` 18:9 (50), `BURST_LIMIT` 8:4 (8) | kept at the reset values (0x6480) |
| | `ADDR_MAP_MODE` bit 3 | map mode, see below |
| | `FLOW_ERR` bits 2:0 | read only |
| `APB_ADDR` (0x4) | start register | word address of the first register |
| `MEM_ADDR` (0x8) | start SRAM address | |
| `REG_MAP0..3` (0xC to 0x18) | | in map mode a 128-bit mask of register words; the first set bit is `APB_ADDR` (below) |
| `INT_RAW` (0x1C) | `DONE` bit 0, `ERR` bit 1 | cleared through `INT_CLR` (0x28) |

Which registers it reaches is set by `SENSITIVE_BACKUP_BUS_PMS_CONSTRAIN_*` (one 2-bit field per
peripheral, open at reset, the monitor `SENSITIVE_BACKUP_BUS_PMS_MONITOR_*` latches a violation).
Measured to land on 2026-11-24: SRAM into `RTC_CNTL_STORE7`, into the MAC dump engine's
`DUMP_CONFIG_REG` (0x60033d90) and into `GDMA_DATE_REG`.

**The API** (S3 only, behind `CONFIG_ESP_SDR_DMA`, the GDMA backend untouched):

| Call | What it does |
| --- | --- |
| `esp_sdr_bkdma_claim()` / `_release()` | Clock on and reset released, `CONFIG` to its default; refuses a second user (`-EBUSY`). Release puts the clock and reset back as found |
| `esp_sdr_bkdma_prepare(run, apb, mem, words, flags, map)` | Builds the run: the `CONFIG` word (ENA, `TO_MEM`, SIZE, map mode), the two addresses and the map words. `ESP_SDR_BKDMA_TO_MEM`, `ESP_SDR_BKDMA_MAP`; a `mem` in a bank is refused like the GDMA's unless `ESP_SDR_DMA_CPU_OWNS_BANKS` |
| `esp_sdr_bkdma_start(run)` | Stores `APB_ADDR`, `MEM_ADDR`, map words and `CONFIG` only where they differ from the last run, then one store of `CONFIG | START`. A repeat of the same run is one store |
| `esp_sdr_bkdma_done()` / `_wait(cycles)` | Poll `INT_RAW`, clear it; `-EIO` on `ERR` or `FLOW_ERR`, `-ETIMEDOUT` after the cycles; a failed wait resets the engine (`esp_sdr_bkdma_reset()`) |
| `esp_sdr_bkdma_forget()` | The next start stores everything again (for measuring the saving) |
| `esp_sdr_dma_arm()`, `_kick_cpu()` | The GDMA side of "kick": everything `esp_sdr_dma_start()` does except the two starts, and the two link words and their register addresses (`struct esp_sdr_dma_kick`) for a run to store |

The ROM entry `ets_backup_dma_copy()` and its lock hook `ets_apb_backup_init_lock_func`
(`esp32s3.rom.ld:31`) are not used. Nothing else in our build uses the block: the hal's
`apb_backup_dma.c` (which installs the hook) is not compiled and `esp_apb_backup_dma_lock_init()`
is never called, and the IDF's one user, the Bluetooth controller, is the C3's. The software claim
is therefore the whole exclusion. Anything that later brings in the IDF's light sleep with CPU
retention must go through the claim (the hook would be the place to take the same lock).

**Benches** (`tests/bench/rfprobe`, `src/dmabench.c`). The register block is RMT RAM (0x60016800, 384
words of plain read/write memory, no side effects, `SENSITIVE_BACKUP_BUS_PMS_CONSTRAIN_RMT`), with
the RMT clock on only while a row runs; its words, `SYS_CONF`, clock and reset are saved and put
back.

| Command | What it measures |
| --- | --- |
| `probe dma regs [n]` | n words (default sweep 1 to 384) SRAM to RMT RAM and back: CPU cycles of the start call, START to DONE (cold: every register stored; warm: the same run again), cycles per word, marginal cycles per word, words landed |
| `probe dma regs mac` | one word into `DUMP_CONFIG_REG` through the API (radio initialised once, MAC clock on, dump engine idle, value restored) |
| `probe dma map` | `ADDR_MAP_MODE` and `REG_MAP0..3`: which register words got which SRAM words, and the reverse |
| `probe dma kick` | the backup DMA stores a GDMA chain's `IN_LINK` and `OUT_LINK` (address and START in one word each) |

**Map mode, measured** (`probe dma map`, RMT RAM). `REG_MAP0..3` is a 128-bit mask over register
words, bit k of `REG_MAPj` being word 32j + k. The first set bit is the register at `APB_ADDR`;
every further set bit is a register at its distance from the first. The SRAM side is packed, one
word per set bit, in order. `SIZE` must equal the number of set bits: with more, the extra words
land at offsets that make no sense (9 and 11 words on, in two rows).

| Mask (`REG_MAP0`, `REG_MAP3`) | `SIZE` | Register words written, from `APB_ADDR` |
| --- | --- | --- |
| 0x5 (bits 0, 2) | 2 | 0, 2 |
| 0x5 | 1 | 0 |
| 0xa (bits 1, 3), registers to SRAM | 2 | 0, 2 read into SRAM words 0, 1 |
| 0x80000000 and bit 96 | 2 | 0, 65 (96 minus 31) |
| 0xffffffff | 16, 32 | 0 to 15, 0 to 31 |
| 0x5 with `APB_ADDR` 16 words on | 2 | 16, 18 |
| 0x5 | 3 | 0, 2, 11 (too large a `SIZE`) |
| 0 | 2 | 0, 9 (too large a `SIZE`) |

So a map run reaches up to 128 registers in a 512-byte window, in address order, from one packed
SRAM list. Registers in different blocks need one run each.

**Measured numbers** (DevKitC, 240 MHz, interrupts locked, CPU cycles; target RMT RAM unless named;
"cold" stores every register of the run, "warm" repeats the same run, which is one `CONFIG` store):

| Row | Cycles |
| --- | --- |
| `regs` 1 word, start call: first run after boot, cold, warm | 2093, 405 (to SRAM 849), 400 |
| `regs` 1 to 16 words, START to DONE | 409 to 413, the same for any size up to 16 |
| `regs` 64, 128, 256, 384 words to registers, START to DONE (warm) | 1197, 2085, 3861, 5637 (13.7 a word beyond the first) |
| `regs` 64, 128, 256, 384 words to SRAM, START to DONE (warm) | 1095, 1791, 3183, 4575 (10.9 a word beyond the first) |
| `regs mac` 1 word into `DUMP_CONFIG_REG`: start call, START to DONE (cold; warm) | 1595, 2049; 688, 697 |
| A warm start (one `CONFIG` store) is enough | yes: every warm row landed n of n, `ENA` and both addresses survive a run |
| `kick`, 4092 B chain: `esp_sdr_dma_start()` | 474 in the call; GDMA EOF after 18999 (79 us) |
| `kick`: the same two link words stored by the CPU (`esp_sdr_dma_arm()` before, `_kick_cpu()`) | 22 in the call; EOF after 18599 (77 us) |
| `kick`: two backup runs, `IN_LINK` then `OUT_LINK` | 127 in the calls; backup DONE after 320; EOF after 18904; data arrived |
| `kick`: two backup runs, `OUT_LINK` first | 127; 320; 18649; data arrived |
| `kick`: one map run (bits 0 and 24: `IN_LINK` 0x6003f320, `OUT_LINK` 0x6003f380) | 99; 150; 18726; data arrived |

Reading them:

- The start call into RMT RAM is about 400 cycles even warm, for one `CONFIG` store: the CPU's
  store does not complete until the run has moved its first words (up to 16 words fit in that
  time). Runs into the GDMA's registers take 99 to 127 cycles in the start calls and are done
  after 150 to 320. Not explained; it depends on the block written, not on the library (the
  timed window starts after a fence).
- Past the fixed cost a run moves a word in 11 to 14 cycles (68 to 87 MB/s), about what a CPU
  store to a GDMA register costs (11 cycles, from the `kick` row).
- For a GDMA start the CPU's own two stores (22 cycles) beat any backup run. The saving in that
  row is elsewhere: `esp_sdr_dma_start()` spends 474 cycles on work that `esp_sdr_dma_arm()` can do
  ahead, leaving the 22-cycle kick.
- Both orders of the link starts delivered the chain whole here (RX first stays the safe order).

**What it gives gapless dump and loop transmit on the S3.** A list of register writes (bank switch,
dump trigger, a GDMA link start) is prepared once in SRAM and fired by one CPU store, with the CPU
free until it wants the result. The S3 has no ETM and no REGDMA, and nothing starts a DMA from a
hardware event: the GDMA cannot write its own `START` (the register is out of its reach, above) and
the backup DMA is started by a store to its `CONFIG`. So a run cannot be fired by the radio, a
timer or a GPIO: something on a CPU has to do the one store, at the right time (CPU 1 already
does, `wait_until_locked()` in `esp_sdr_tx_dac.c`). What the DMA saves is the work after that
store: the several register writes of a step, and the GDMA setup (`kick`).

The measured costs set where that pays. A run costs about 400 cycles before its first words land
and 11 to 14 a word after that, while the CPU's own stores to GDMA registers cost about 11 each.
So a step of a few register writes is cheaper from the CPU (pre-arm the chain with
`esp_sdr_dma_arm()`, then `esp_sdr_dma_kick_cpu()`). The backup DMA pays for a long list (a
reconfiguration of dozens of registers, a snapshot of a register block into SRAM) that a CPU on
a tight loop should not wait for, and it runs while the CPU does other work. For gapless dump
and loop transmit on the S3 the per-step trigger therefore stays a few CPU stores on CPU 1, fired from
its loop, with the chains prepared ahead.

Open: why the CPU's `START` store into a run on RMT RAM takes about 400 cycles, and what a store
to the MAC dump registers costs the CPU directly (the comparison for a bank switch).

## The S31 BitScrambler repack

The transmit stream ([Transmit stream library](../txs.md)) needs 8+8 bit I/Q from the network turned
into 32 bit DAC words (I in bits 9:2, Q in bits 19:12) at 20 or 40 MS/s. The CPU does it at 7.5 to 8.3
cycles a sample, the PIE at about 2 ([measured](../txs-board-findings.md#measured-2026-11-25-the-dump-engine-and-its-groups)). The S31's
BitScrambler is a small programmable bit shuffler. In loopback it sits between the transmit and
the receive channel of a GDMA pair, so a memory to memory copy goes through it with no CPU work per sample.

Measured 2026-11-25 on the CoreBoard, RF off (`probe dma31 grp bs`, 16384 samples, destination TCM
group 1; the probe is at the tag `archive/s31-dma`, the program is `apps/rfprobe/tools/repack8.bsasm`
there). The program is one bundle per sample (`set 2..9 0..7`, `set 12..19 8..15`, `write 32`, `read 16`,
`jmp`). The ESP-IDF at hand had no S31 entry in the assembler's `bsasm_targets/`, so `tools/bsasm.py` assembled
the program for the ESP32-C5 (`esp32c5.json`) and the S31 ran it unchanged. The probe loads it with the hal's `bitscrambler_ll` calls (no Zephyr driver):

| Path | Result |
| --- | --- |
| AHB GDMA, UHCI attach (loopback) | works: 0 of 16384 words wrong, 13.6 CPU cycles a sample start to end = about 23 Msamples/s with the CPU free |
| AXI GDMA, AES attach (loopback) | fails: IN raw `0x08` (descriptor error), destination untouched; not investigated |

So the AHB path covers 20 MS/s (about 17 % headroom) and not 40. Nothing in the tree uses it: the
transmit stream's expansion is the PIE kernel (`txs_pie.S`), which does 40 MS/s on CPU 1. A working AXI
path (or a faster AHB one) would be the zero-CPU alternative.

## Starting and stopping transfers

The movers run on their own once started. What has to be on time is the start and the stop.

- **C5, C6, P4, S31:** ETM can start or stop GDMA channels and REGDMA lists from timer and GPIO
  events with no CPU. The task ids are in `soc_etm_source.h` per chip (table above).
- **S3:** no ETM and no REGDMA. CPU 1 already starts transfers on a cycle with interrupts locked
  (`wait_until_locked()` in `esp_sdr_tx_dac.c`, `burst_run()` in `esp_sdr_ring.c`). A shared
  `esdr_seq` with "at cycle t, write register r" entries is the only sequencer the S3 needs; the
  [backup DMA](#the-s3-backup-dma-register-lists) can execute the register part of an entry (one
  store fires a prepared list), the "at cycle t" stays a CPU's.
- Branching on a CRC or waiting on ring positions stays in the apps that need it until a second
  user appears.

## Experiments, in order

| # | Experiment | Chip, board | Done when | Status |
| --- | --- | --- | --- | --- |
| 1 | `esdr_dma_ring` extracted from diag16 and diag, no behaviour change | S31, C5 | `tests/regression/stream_gapless` and osmosdr_hs 300 s at 20 MS/s unchanged | deferred: needs S31 and C5 |
| 2 | osmosdr_hs with `esdr_dma_ring_swap()` instead of `memcpy()` (slabs of 8 nodes) | S31 | 40.157 MB/s for 300 s with no bad block; CPU time per second down by the copy's share (`esp_sdr_prof`) | deferred: needs the S31 |
| 3 | C6 GDMA memory-to-memory: SRAM to SRAM throughput, and reading a block the engine just released while it writes the other | C6 (badge) | MB/s; data matches a CPU copy; markers unchanged | deferred: needs the C6 badge |
| 4 | C6 gapless with the gather beside the CPU copy | C6 and P4 | longest whole burst over 50 us; an 802.15.4 ACK decoded whole on the P4 | deferred: needs the C6 badge and P4 |
| 5 | S3 GDMA gather of the 802.15.4 ACK tail into bank 2 | S3 | bit-identical bank to the CPU's; CPU 0 cycles for the tail under 10k; ACK late count not worse | measured 2026-11-24: bit-exact, but 389 us against a 192 us turnaround: the CPU build stays (see [Decision](#decision)) |
| 6 | REGDMA spike: one write node to a GPIO register, then to the TX DC value register, looped, paced by the read interval and by ETM | C6 (S31 unpaced) | write rate and jitter on a logic analyzer or in a capture; a tone heard | C6 deferred: needs the C6. S31 measured 2026-11-25: the write lands in `GPIO_DATE_REG` and the TX register, 146 cycles a node (208 to `GPIO_DATE_REG`), run from the software entry, not paced ([S31 results](../dma-chains-levers.md#s31-measured-2026-11-25-no-dma-route-to-the-tx-register)) |
| 7 | REGDMA backup of the estimator sums | C6 | samples equal to the CPU-paced ones at 250 kS/s | deferred: needs the C6 |
| 8 | GDMA memory-to-memory into a peripheral register | C6, S3, S31 | writes land, or a PMS/APM fault is recorded | S31 measured 2026-11-25: AHB bus response error, AXI reports success and writes nothing, also with every APM/TEE filter open ([S31 results](../dma-chains-levers.md#s31-measured-2026-11-25-no-dma-route-to-the-tx-register)). S3 measured 2026-11-24: refused by the GDMA itself (IN_DSCR_ERR, no PMS record), see [Experiment 8](#experiment-8-the-gdma-cannot-write-a-register); the backup DMA writes registers (`probe dma reg`, `probe dma regs`); C6 part deferred: needs the C6 |
| 9 | S3 backup DMA: n words SRAM to registers and back, map mode, starting a GDMA chain | S3 | cycles per word, whether the list can start the GDMA | measured 2026-11-24: 11 to 14 cycles a word after about 400 a run; map mode decoded; one map run starts a GDMA chain, but two CPU stores do it in 22 cycles (see [the section](#the-s3-backup-dma-register-lists)) |
| 10 | S31 BitScrambler repack of 8+8 bit I/Q to DAC words in a GDMA loopback | S31 (CoreBoard) | 0 wrong words, cycles a sample, which GDMA attach works | measured 2026-11-25: AHB/UHCI works at 13.6 cycles a sample (about 23 MS/s), AXI/AES gives a descriptor error ([section](#the-s31-bitscrambler-repack)) |

The badge and the P4 board are not in `tests/regression/hardware-map.yaml` (it lists the XIAO C6, the C5-Zero, the S31 board and the two S3 boards), so experiments 3 and 4 also need a map entry.

## Open questions

- Whether the S3 or the C6 modem has a diagnostic bus the repo has not found. With one, PARLIO
  (C6) or LCD_CAM (S3) plus a GDMA ring would give them the C5's or S31's gapless path.
- GDMA throughput, memory-to-memory, on each chip.
- Why the S31's BitScrambler through the AXI GDMA (AES attach) ends in a descriptor error.
- REGDMA's pacing on every chip, and its reach into the modem registers on the C6 and C5 (on the S31 a list
  reaches the TX register but costs more per write than the CPU).
- The S3 backup DMA: why a `START` store into a run on RMT RAM costs the CPU about 400 cycles;
  the C6's answer to experiment 8.
- The C6 dump engine's "four-slot mode", mentioned under "Chasing the engine" in
  [Rings](../../samples/rings.md). If it takes several bank addresses, it is the closest the engine
  comes to a descriptor list.
