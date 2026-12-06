### Layout and stream loss

#### CPU 0 on a busy channel

Measured 2026-11-12, night, after the channel moved to DC:

- Following, every run with the channel at DC lost more of the stream than every run at +1 MHz, 3
  to 12 times as much (at most 0.06 %).
- Sniffing channel 37 at gain 40 for 60 s lost 0.39, 0.20 and 0.12 % against 0.00, 0.00 and
  0.17 %, with the squelch open 12, 9 and 8 % of the time against 4, 5 and 8 %.
- The demodulator's mean load is the same (15 to 16 cycles a sample at gain 40).
- First suspect: more bursts open the squelch. On channel 37 it decoded 5815, 5210 and 4561 packets
  against 4911, 4574 and 4871.
- Second suspect: the flash code moved, most of it 148 B down from 6f80572's. The moved code was
  `ubt rx ring` and its literals, `ring_thread_fn()` without the every-4th branch, and the int16
  reader without its inlined `unpack()`.
- [Holes and laps](#holes-and-laps) had found that layout to decide such losses.
- It was the layout ([The padded layout](#the-padded-layout)).

#### The padded layout

Measured 2026-11-13.

- To tell the layout from the code, 477b629 was padded back to 6f80572's flash layout (not kept):
  every flash function but the changed ones and every constant at 6f80572's address.
- The padding had three parts:
  - `zp_fill_c()` in IRAM and its slot taken by `acquire()`, which it follows, with the literal the
    linker had shared between them;
  - `cmd_rx_ring()` grown to `cmd_rx_sum()`'s size;
  - a help text 7 characters shorter for the string pool.
- Following at gain 40, the three images rotating over three rounds, twice. The second time the
  cache's counters were read every 5 s, which costs CPU 0 some flash code of its own.

| Stream lost | 6f80572 | 477b629 | 477b629 on 6f80572's layout |
| --- | --- | --- | --- |
| Three rounds | 0.0023 % | 0.045 % | 0.0087 % |
| Three rounds, counters read | 0.013 % | 0.085 % | 0.0055 % |

- The same code lost 5 to 15 times less on the other layout.
- The demodulator's mean cost followed the layout too (14 to 16 cycles a sample against 12 to 13):
  its loop runs from IRAM, code it calls from flash.

#### The cache's counters

- The counters are `EXTMEM_IBUS_ACS_CNT` and `EXTMEM_IBUS_ACS_MISS_CNT` at 0x600C40CC and 0x600C40C8.
- Their window at 0x600C40B4 and 0x600C40B8 was set to the flash text, and they were read with
  `devmem`.
- They read alike most of the time, some 8000 misses a second. The moved layout once showed 6.4
  million in one second: the stream goes in bursts, when CPU 0's flash code thrashes.

#### Profiles of CPU 0

- `ubt prof` took 131072 samples each of following a connection, of scanning and connecting, and of
  sniffing channel 37.
- At one sample a sink call (up to 80 samples), a capture spanned about 2 s, not the 8.4 s first
  written here.
- CPU 0 was idle 43 to 66 % of the time, the mode thread 28 to 55 %, the USB threads 1.5 %.
- From flash it ran 84 functions, 21 KB, more than the cache's 16 KB.
- The USB device stack: the DWC2 driver 5.7 KB, usbd's control path 2.7 KB, net_buf and sys_heap
  1.9 KB.
- The rest: the mode loop `le_run()` (1.9 KB, the most samples), `acquire()`, `find_gap()`, the CRC
  table walk and `ubt_ctrl()`.
- The library's sampler that replaced `ubt prof` checks a fixed period in the ring's poll loop and
  before every sink call instead.
- Sniffing channel 37 it took 131072 samples at 64 us over 8.8 s, none missed, 3 gaps over 96 us
  (the longest 112 us).
- Its shares agree with the old captures' (`closed_scan()` 8 %, `le_run()` 1 %, the vector kernels
  alike), so the bursts did not bias them.

### The hot block

So that code has a place of its own now: a block of flash text at a fixed position in the cache's
ways. How the block works is in [Code placement](../../dev/code-placement.md).

- The ESP32-S3 linker script takes TEXT_SECTIONS snippets ahead of its catch-all (a line in the
  Zephyr fork), as it takes RAMFUNC_SECTION ones in the IRAM text.
- `apps/ubertooth/hot_text_s3.ld` claims the profiles' functions behind `ALIGN(2048)`, the cache's
  way, densest first (samples per byte). The linker pools their literals at the block's start.
- Its lines keep their sets whatever comes before or after. Built with and without an unrelated
  change (the clip guard's, 144 B of flash code), the block's functions kept their addresses and
  sizes.
- The block is lib/esp_sdr's since (`CONFIG_ESP_SDR_HOT_TEXT`, `esp_sdr_hot_text()`).
- `hot_text_s3.ld` holds the list, which `scripts/place/hot_text.py` makes from `prof dump`
  captures.
- A function renamed falls back to the catch-all.
- The link stops if the block outgrows its budget (`CONFIG_ESP_SDR_HOT_TEXT_BUDGET`, 12 KB).

#### Block size

Following at gain 40, three rounds each, the block in the working tree (with the clip guard's change
and the pack check's) and in 477b629 alone:

| Stream lost | Round 1 | Round 2 | Round 3 | All |
| --- | --- | --- | --- | --- |
| 6f80572 | 0.017 % | 0.0004 % | 0.0043 % | 0.0076 % |
| 477b629 | 0.054 % | 0.061 % | 0.071 % | 0.062 % |
| Block of 16 KB (69 functions) | 0.0004 % | 0.0009 % | 0.0005 % | 0.0006 % |
| The same in 477b629 | 0.0043 % | 0.0078 % | 0.0031 % | 0.0052 % |
| Block of 12 KB (66 functions) | 0.0005 % | 0.0004 % | 0.0011 % | 0.0007 % |
| The same in 477b629 | 0.0049 % | 0.0004 % | 0.0016 % | 0.0025 % |

- The block loses a tenth to a hundredth of 477b629's loss, and less than 6f80572's.
- At 16 KB the block filled nearly all 8 ways of every set, and the code outside it still made a
  factor of 9.
- At 12 KB (6 ways, 96 % of the flash samples) it made a factor of 3.5, so the block stays at
  12 KB.
- Flash code elsewhere no longer moves CPU 0's hot code, so the pack check at boot runs from flash
  now (`ubt_pack.c`, its fallback to C kept): 928 B free below the banks.

## Memory

### Freeing internal RAM

- `CONFIG_ESP_SDR_RING_FIR=n` (the ring's FIR stage, unused here) and the BLE finder's search loops
  back in flash freed 3.4 KB below the ring banks and 3.5 KB of the high region.
- The mode loop's code and the vector and slicer kernels took most of it again.
- 1488 B are free below the banks, 2.8 KB in the high region (the planes take 2.6 KB).
- A 32 KB instruction cache would need another 16 KB below the banks; the system heap is in use,
  15.5 of its 17 KB at the most.

### Without the Wi-Fi driver

`CONFIG_ESP_SDR_PHY_ONLY`, since 2026-11-13:

- The DRAM image ends 30 KB lower (31000 B free below the banks against 928), and the flash code is
  267 KB smaller.
- The system heap peaks at 2212 bytes, so it shrank to 4 KB.
- The noise floor (`ubt rx floor`, -47 dBFS per bin at gain 60, -65 at 40) and the demodulator's
  cycles (`ubt rx bench`, 53 a sample) came out the same.

Following at gain 40, three rounds each, alternating:

| | Without the driver | With it |
| --- | --- | --- |
| Stream lost per round | 0.0007, 0.0040 and 0.0008 % | 0.0046, 0.0012 and 0.0006 % |
| Stream lost over all | 0.0020 % | 0.0021 % |
| CONNECT_REQs caught | 13 of 15 | 14 of 15 |
| Events missed | 13.7 % | 18.4 % |

### The hot list remade

- The hot block's list stays the one made from the profiles with the driver.
- It was made again from three fresh profiles of the image without the driver
  (`scripts/place/hot_text.py`; CPU 0 idle 69 % of the time, flash code 1.7 % of its samples, 56
  functions in 12167 B).
- That list lost more in each of three alternating rounds: 0.0068, 0.0076 and 0.0019 % (9 to 27
  gaps) against 0.0010, 0.0009 and 0.0011 % (5 to 7 gaps).
- The new list traded the USB driver's functions for the heap's. The losses come in bursts, when
  the driver's code runs, and a profile of the average time underrates it.

### A 32 KB instruction cache

The 32 KB cache has 8 ways of 4 KB and takes 16 KB more below the banks, where 27944 B stay free.
Three alternating rounds each:

| Cache | Stream lost per round | Over all |
| --- | --- | --- |
| 16 KB with the block | 0.0030, 0 and 0.0003 % | 0.0010 %, as in the six rounds before |
| 32 KB with the block (aligned to the 4 KB way by itself) | 0.0005, 0.0025 and 0.0005 % | 0.0011 % |
| 32 KB without it | 0.0005, 0 and 0.0062 % | 0.0021 % |

- The losses come as rare bursts, a run with one of them reading ten times a run without, so three
  rounds tell a factor of two at best.
- The block still pays at 32 KB, the bigger cache alone does not, and the 16 KB stay free.
