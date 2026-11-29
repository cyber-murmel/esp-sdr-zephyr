## Why placement matters

On the ESP32-S3, flash code and PSRAM code run through one instruction cache, which both CPUs
share:

| Instruction cache | ESP32-S3 |
|---|---|
| Size | 16 KB |
| Ways | 8 ways of 2 KB |
| Line | 32 bytes |

- IRAM, the DRAM image, the internal RAM above the receive banks and PSRAM differ in size, speed
  and in what may live there.
- Hot code belongs in IRAM (`IRAM_ATTR`): flash code goes through the cache, which the other core
  and PSRAM traffic contend for.
- Ubertooth showed how much it matters. Its hottest flash code, gathered into one 12 KB block
  aligned to the cache's way, cut the stream lost while following a connection from 0.062 % to
  0.0007 to 0.0025 % ([ubertooth internals](../../apps/ubertooth-internals-design.md#the-hot-block)).

## Stacks and the flash cache

On the ESP chips the flash driver turns the instruction and data cache off during a flash operation
(and stops other threads while it works, in a critical section). The thread that does the flash
operation runs on its own stack: if that stack is in PSRAM (behind the cache) the thread stalls or
hangs. Therefore: the stack of a thread that touches the flash itself (mounts or scans a file system,
settings, MCUboot's image calls, USB mass storage, the shell when its commands do) must be in
internal RAM or, on the S31, in LP RAM, which is not behind the cache. PSRAM stacks are for threads that never do (network, log, esp_timer).
Seen on the S31 CoreBoard: the multiapp loader with main, shell and work queue stacks in PSRAM hung
after the banner. DMA buffers stay internal on the S31 as hot data. The EMAC's DMA does reach PSRAM
with the driver's mixed bursts; the network stack's transmit buffers may go there
(`CONFIG_ESP_SDR_S31_TXMEM_NETTX_PSRAM`).

## Regions

Each region expands to the attribute such code or data carried before. So the default rules keep
every section name, and multiapp's extension builds (`multiapp/ext.h`) still turn them into the
loader's sections.

### Region table

| Region | Expands to | Where it is |
| --- | --- | --- |
| `ESP_SDR_IRAM` | `IRAM_ATTR` (`.iram1.<n>`) | S3 and ESP32 IRAM, S31 TCM, C5 and C6 SRAM, P4 L2MEM; an extension's `.module_fast` |
| `ESP_SDR_HOTBLOCK` | `.text.esp_sdr_hot.<n>` | The S3's hot block ([The hot block](#the-hot-block)); flash elsewhere |
| `ESP_SDR_FLASH` | nothing | Flash text |
| `ESP_SDR_DRAM` | `DRAM_ATTR` | The DRAM image, data |
| `ESP_SDR_DEFAULT` | nothing | `.data` and `.bss` |
| `ESP_SDR_HIGH` | `ESP_SDR_HIGH_RAM` (`.esp_sdr_high`, one per file), its buffer and stack forms | S3 internal RAM above the banks ([SRAM bank ownership](../../samples/index.md#sram-bank-ownership)), C6 block 3, C5 and ESP32 DRAM; an extension's host area |
| `ESP_SDR_PSRAM` | `EXT_RAM_BSS_ATTR` | S3 and ESP32 PSRAM; nothing on the others, whose HAL leaves it empty |
| `ESP_SDR_PSRAM_FILE` | `.ext_ram.bss`, one per file | PSRAM on the P4 and the S31 |
| `ESP_SDR_NOINIT`, `ESP_SDR_PSRAM_NOINIT` | `__noinit`, `.ext_ram_noinit.<n>` on the S31 (its `EXT_RAM_NOINIT_ATTR` is internal RAM; `ESP_SDR_PSRAM_NOINIT_ATTR`, also for `ESP_SDR_BUF_DEFINE()` and `ESP_SDR_STACK_DEFINE()`) | Not zeroed at boot |
| `ESP_SDR_LPRAM` | `.rtc_noinit.<n>` (`ESP_SDR_LPRAM_ATTR`) | The S31's LP RAM, 0x2E000000, about 30 KB the image does not use: small cold data (nothing the USB drive touches while a stream runs: the mass storage thread's stack, the flash disk's cache and the FATFS object in it cost 567 gaps in 60 s at 20 MS/s). Not zeroed, no DMA, no atomics (the flags `DMA` and `ATOMIC` stop the build), slower than TCM from the HP core (not measured). `apps/vrt_49_2` keeps the shell's UART output buffer in LP RAM (`hdx_lpram.ld`) |
| `ESP_SDR_RXMODE` | `.esp_sdr_hdx_rx.<n>` (`ESP_SDR_RXMODE_ATTR`) | The S31's half duplex layout: TCM group 1 from 0x2F020000, the receive mode's data, not zeroed, lost with a transmit run ([Receive mode data](#receive-mode-data)) |

`ESP_SDR_RXMODE` (category `RXMODE`) is covered under [Receive mode data](#receive-mode-data), and so is
`ESP_SDR_RXMODE_FIRST` (category `RXMODE_FIRST`), the region's first object.

`IRAM_ATTR` has no `noinline`: a tagged function the compiler inlines runs where its caller does.
[The report](#the-report) lists the tags that left no symbol.

### ESP32-S3 internal RAM

Internal RAM is the scarce resource.

- Besides the banks, the region above the bank (`.esp_sdr_high`, `ESP_SDR_HIGH_RAM`) holds
  `apps/link`'s QAM transmit context and OFDM receive context, with about 128 bytes left.
- The build message "high buffers beyond user DRAM" means it is full.
- Large buffers that are not timing critical go to PSRAM (`EXT_RAM_BSS_ATTR`).

#### Past user_dram_end

- Zephyr's `user_dram_end` (0x3fce4f00) only protects MCUboot's loader while the image loads.
- The ROM's download-mode buffers above it are free at runtime, so NOLOAD buffers can use the
  whole range, about 38 KiB.

#### Three banks for the ring

- Three banks for the ring move the DRAM limit to 0x3fcb0000.
- [osmosdr](../../../apps/osmosdr/README.rst) and [wpan](../../../tests/bench/wpan/README.rst) fit by trimming
  the network stack and moving buffers and stacks into the high region.
- The Wi-Fi driver peaks at about 15.5 KiB of kernel heap with its default receive buffers,
  12 KiB with 2 ([multiapp internals](../../apps/multiapp-internals-micropython.md#memory-budget)).

#### Not zeroed at boot

- Neither `.esp_sdr_high` nor PSRAM `.bss` is cleared at boot.
- `apps/link` clears what needs it at init (`link_mac_init()`).

### IRAM must be internal RAM

The S3's ROM calls PHY code, also with the cache off.

- The ROM's analog I2C goes through a table the PHY blob patches, to `ram_chip_i2c_readReg` in the
  blob's `.iram1`.
- `esp_restart_noos()` reaches it through `rtc_clk_cpu_set_to_default_config()` with the cache
  disabled.
- Blob `IRAM_ATTR` code in PSRAM ended a reboot with the radio up in an illegal instruction, then a
  double exception, then reset reason 16.
- So `IRAM_ATTR`, which `ESP_SDR_IRAM` expands to, really has to mean internal RAM, in a loaded
  module as well. Code that runs while the cache is off is the `NOCACHE` category
  ([Code](#code)).

### ESP32-S3 PSRAM

#### Slow for strided work

- PSRAM is slow for strided or per-sample work.
- RS units and payload bytes may live there.
- Hot buffers should not: FFT work buffers, the RS codeword being decoded (which goes on the
  stack).

#### Compare-and-set is not atomic

- S32C1I on PSRAM lets both CPUs succeed: 2 x 200000 `atomic_inc()` from the two CPUs on
  one PSRAM counter lost counts.
- A spinlock, `k_msgq`, `k_mem_slab` or `atomic_t` in PSRAM breaks under SMP.
- Espressif's HAL emulates compare-and-set (`esp_cpu_compare_and_set()`), and so does the Zephyr
  branch `west.yml` pins ("soc: espressif: esp32s3: emulate atomics in PSRAM"): every atomic in
  the PSRAM range goes through a lock in internal RAM.
- The `ATOMIC` flag keeps such objects out of PSRAM ([Flags and checks](#flags-and-checks)).

#### No flash access from a PSRAM stack

- A flash read or write (the flash API, so also MCUboot's `boot_is_img_confirmed()`) parks the
  other CPU and suspends the cache, and PSRAM goes with it.
- The thread's register window spills read back as 0xbad00add, and it double-faults with the
  other CPU still parked.
- Before the watchdog is armed (at boot, before USB starts) the board then hangs for good.
- A multiapp app's `main()` runs on a PSRAM stack. That is why the prelude turns its
  `app_usb_init()` into a call that does nothing
  ([multiapp internals](../../apps/multiapp-internals-mechanism.md#the-prelude)).

### ESP32-C5 image split

On the C5 the dump engine owns all of SRAM block 1
([SRAM bank ownership](../../samples/index.md#sram-bank-ownership)), so the image is split around
it. `esp_sdr_bank_c5.ld` is a `RAM_SECTIONS` snippet:

| Block | What links there |
|---|---|
| 0, below 0x40820000 | code and initialized data; the network stack's and the Wi-Fi driver's `.noinit`, to balance the halves |
| 1 | the bank |
| 2 | every section linked after the snippet: logging and kernel object data, the rest of `.noinit`, `.bss`, the libc heap |

Margins with the Wi-Fi driver's defaults:

| App | Left in block 0 | libc heap in block 2 |
|---|---|---|
| `samples/capture` | 8.3 KiB | 21 KiB |
| `tests/bench/rfprobe` | 4.9 KiB | 20 KiB |

| Link error | Meaning |
|---|---|
| "code and data overlap the bank" | block 0 is full |
| "will not fit in region `sram0_0_seg`" | block 2 is full |
