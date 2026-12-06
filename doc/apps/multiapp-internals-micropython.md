# multiapp internals: MicroPython and the memory budget

<!-- nav-start -->
Previous: [multiapp internals: hot-swapping, apps as files and drivers](multiapp-internals-swapping.md) · Up: [multiapp internals](multiapp-internals.md) · Next: [multiapp internals: measurements](multiapp-internals-measurements.md)
<!-- nav-end -->

How MicroPython is built and booted as a multiapp extension, and where the loader's internal RAM and PSRAM go. Read it before you change the MicroPython app or the loader's memory. It assumes the [mechanism](multiapp-internals-mechanism.md) page.

Status: current design; dated figures are builds or runs (M), sums are D.

## MicroPython as an app

(On the ESP32-S31 the same sources build as a RISC-V extension with the REPL on an SSH session too:
[MicroPython on the S31](multiapp-internals-micropython-measurements.md#micropython-on-the-s31).)

The app is built by `micropython.cmake` and `ext/mp/`. The loader stays `CONFIG_MICROPYTHON=n`, so the
module's own build does not run.

### What it builds

- The port's sources (`ports/zephyr/sources.cmake`, on the MicroPython fork), the C modules in
  `apps/micropython/cmod`, `boot.c`, `setjmp.S`, `usb_disks.c` and the frozen Python.
- They build with the same flags as the port, through MicroPython's own `py/mkrules.cmake` on the
  extension's target.
- That file reads a target's flags as plain lists, which an llext target's generator expressions are
  not, so `micropython.cmake` gives the qstr scan its flags itself.
- `-Bsymbolic` is not needed: `ext/mp/micropython.ver` exports only `multiapp_info`, and
  `--gc-sections` drops the rest.

### Its Kconfig

- The second pass, as for Wi-Fi, with `ext/mp/micropython.conf`.
- The port's `mpconfigport.h` includes `autoconf.h` again, which undoes any `#undef` made before it,
  so those are in `ext/mp/mpconfigport_multiapp.h`.

### The console

- `CONSOLE`: before its constructors run, the boot's loader stops the serial shell (`shell_uninit()`,
  `k_thread_join()`), which also ends its log backend, so nothing prints into the REPL.
- `multiapp_usb_up()` starts its `main()` once USB is up, as the standalone app's order is.
- The loader's console driver has no input path, so `ext/mp/mp_glue.c` provides the two functions the
  port's `zephyr_getchar.c` calls, on the CDC-ACM port's callback.
- `multiapp run` always reboots into such an app, since it runs on the shell that has to go.

### esdr.shell()

- On the S3, Zephyr's `shell_dummy.c` is built into the extension, its stack and buffers in PSRAM, so every
  other boot pays nothing. (The S31's extension has none: `esdr.shell()` calls the loader's `multiapp_shell_exec()`,
  [MicroPython on the S31](multiapp-internals-micropython-measurements.md#micropython-on-the-s31).)
- `west dfu` drives the loader's commands through it, as standalone.
- It must not become a log backend (`CONFIG_SHELL_DUMMY_INIT_LOG_LEVEL_NONE`), since the loader's list
  of those cannot take one.

### The heap

- The heap is `multiapp_psram_spare()`: everything from the end of what the linker placed in PSRAM
  to the top.
- That space holds the shared heap, which only the `wifi` module imports, and the buffer that held
  the app's file. That is why that buffer is the top of PSRAM and not an array of its own.
- It is one block, so a large buffer fits.
- `CONFIG_APP_MP_PSRAM_HEAP_KB` is a token here.

### The stack

The stack stays in internal RAM, in the area, because Python writes the flash: `mp_stack`,
`fast_heap` and the radio threads' stacks take 24064 of its 24128 bytes.

### The file system

- `/FLASH:` is the loader's FatFs with MicroPython's settings (8 files, 4 directories, long names up
  to 64) and an fstab entry, with its own FATFS object in internal RAM.
- The flash disk's cache moved out of bank 0, because the ring may run while Python reads a file.
- The loader's read-only mount for the app files is gone by then.

### The display and the board's peripherals

- `CONFIG_MULTIAPP_MICROPYTHON_GUI`, set by the board's fragment, compiles LVGL and the board's
  drivers into the extension (`DEVICES`), so no other boot pays for them.
- On the XIAO: SPI, MIPI-DBI, ST7789V, the knob's input drivers and the SD stack.
- On the Communicator: SPI, MIPI-DBI, NV3007, I2C and the TCA8418 keyboard.
- `micropython.cmake` picks them from what the extension's Kconfig pass enabled, and a device
  without its driver fails the link.
- The loader's `.config` has none of them. The XIAO's devicetree would otherwise switch the SD stack
  on in the loader, which the second Kconfig pass caught (`CONFIG_DISK_DRIVER_SDMMC=n` there).
- The peripherals come from `lib/app_common/dts/<board>_periph.dtsi`, shared with the
  standalone app, and the extension reads the same board fragment the standalone app does.
- A display board without a fragment fails at configure time: without it the panel's colours come
  out wrong ([Wrong colours](multiapp-internals-chips-bugs.md#wrong-colours)).

### Two USB drives

- The loader defines two LUNs, because their list is a loader section (`src/drive.c`).
- In a boot with the loader's drive the first is the volume (through the proxy `HFLASH`, above), and the
  second, on a board with `sd_fs`, has no medium.
- A MicroPython boot points the first at `UFLASH` and the second at `USD`, the proxies
  `src/usb_disks.c` registers from the extension, unchanged from the standalone app.
- They report no medium while the board writes a volume.

### Design choices

- **No new partition table.** The volume takes the upper 4 MB the board's 4 MB table leaves unused,
  so MCUboot, the slots and DFU stay compatible with the standalone apps.
- **No `fs_loader`.** It reads the symbol table and every relocation entry by entry (about four
  times the file size in flash reads) and would overflow main's stack. The loader reads the file
  whole into PSRAM and keeps the buffer loader.
- **The module builds its own list of the driver's sources** (`wifi.cmake`), not the hal's. A loader
  with `CONFIG_WIFI_ESP32` and those sources taken off its targets would leave the hal's global
  Wi-Fi definitions on everything the loader compiles, and the radio's PHY-only path depends on the
  driver being off.
- **A build id, not an ABI hash with a manual bump.** llext binds by name only, so a file is
  accepted only from a loader built from the same inputs.
- **Built-in copies stay on** (`CONFIG_MULTIAPP_EMBEDDED`) until the volume has proven itself on
  more boards; off, the image shrinks by 340 KB. `wifi` has none: at 540 KB it would be most of the
  image.

## Memory budget

Sizes read from a build, from `multiapp info` or from `kernel thread stacks` are M; sums of them are D. Dates name the build. The memory of the other apps and the bench runs are in the [measurements](multiapp-internals-measurements.md) log.

### Internal RAM

- The loader's image (`_end`) ends 5248 bytes below bank 0 (0x3fcb0000) on the board. With the
  stage hot-swap it was 4360 bytes (2026-11-26), and 3672 with the FATFS object (564 bytes) out of bank 0
  and the drive's proxy (96 bytes and a disk record).
- On the XIAO it ends 3800 bytes below: its loader also carries a second LUN, exFAT and a larger
  drive thread.
- Before the shared `phy` (`module_heap` 31744) the gaps were 12120 and 10096 bytes (2026-10);
  the build of 2026-11-08 had 10144 on the XIAO.
- The image holds `module_heap` (35840 bytes), the volume, the drive (2.2 KB) and what
  MicroPython's `/FLASH:` needs from the loader (5.5 KB: the flash disk's cache, a FATFS object and
  the extra file slots).
- The signed image is 880 KB, against 1096 KB with the radio in the loader.
- Serving Wi-Fi costs every boot about 4 KB of internal RAM and 80 KB of flash (IPv4, DHCPv4,
  `net_mgmt` and its thread, the interface).

What got the image there:

- no radio and no Wi-Fi driver in the loader;
- a kernel heap of 3072 bytes (peak 2144 in any boot, 236 in a drive boot, against 12216 with the
  driver);
- `CONFIG_ESP32_WIFI_NET_ALLOC_SPIRAM`;
- the export group ([Generated loader glue](multiapp-internals-mechanism.md#generated-loader-glue));
- `CONFIG_NUM_MBOX_ASYNC_MSGS=0`;
- the app's `main()` stack in PSRAM.

### PSRAM

Of the 8192 KiB:

- 3.4 MiB the linker places, mostly the code heap (1344 KiB), the data heap (1024 KiB) and the
  transmit ring (1 MiB);
- the shared heap only `wifi` allocates from (1 MiB);
- the top 2048 KiB (`CONFIG_MULTIAPP_FILE_MAX_KB`) for the file being loaded.

In a MicroPython boot everything above the first of those is its heap: 4785664 bytes, one block,
against 5126144 standalone, the same with a display. On the XIAO the app takes 1116427 bytes of the
2368 KiB of code and data heaps.

### Module sizes

In bytes, from the section sizes of the 2026-11-24 build (the `ieee154` row is from 2026-11-08, its
file is 28304 bytes now). Before the shared `phy` the rows were `phy` 55892 and `wifi` 539948 as
files, `wifi` 8477 internal code, 5460 data and 15580 bss with its own libphy:

| Module | Code in PSRAM | Code internal | Data | Bss | Read-only in PSRAM | File |
| --- | --- | --- | --- | --- | --- | --- |
| `phy` | 38641 | 6025 | 4339 | 364 | 1992 | 68736 |
| `sdr` | 24678 | 8963 | 604 | 14384 (high region) | 864 | 55040 |
| `ieee154` | 16024 | 722 | 768 | 1216 | 452 | 27224 |
| `wifi` | 290816 | 2529 | 4758 | 15432 | 57074 | 485376 |
| `wifi` (`espnow.o` split off, 2026-11-24) | 302612 | 2529 | 4762 | 15544 | 60506 | 509956 |
| `espnow` | 6806 | 0 | 0 | 2380 (PSRAM) | 1261 (data) | 19080 |

The `micropython` app, in PSRAM:

| Build | Code | Read-only data | Data | Bss | File | Relocations | Imported symbols |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Headless | 168558 bytes | 113 KB | 38 KB | 163 KB | 441656 bytes | 8.7 k | 181 |
| With display and LVGL (the XIAO) | 586195 bytes | 236 KB | 122 KB | 164 KB | 1275216 bytes | 26.4 k | 220 |

`esdr`'s FFT and monitor buffers are 128 KB of the headless bss. The symbols are imported from the
loader and the modules.

### module_heap and the high region

- `module_heap` held 29532 of 31640 bytes in a Wi-Fi boot and 20168 in a `wpan` boot
  (`multiapp info`, 2026-11-08), and is empty in a drive boot. It is 35840 bytes now.
- The sum of a module's internal code, data and bss (all but `sdr`'s high-region bss) matches
  `multiapp info` (29528 against 29532 for the old `wifi`). From the 2026-11-24 build: `phy` 10.7
  KB, `sdr` 9.6 KB, `wifi` 22.7 KB, so a Wi-Fi boot (`wifi`, `phy`) needs 33.4 KB and `coex`
  (`wifi`, `phy`, `sdr`) 43.0 KB. That is 7.2 KB more than `module_heap` (35840) has, and the gap
  below bank 0 does not leave it (at 38400 bytes the XIAO's was 1240 bytes and the board's 2688).
- So an app can take bank 2 as a second heap (`BANK2` in `multiapp_extension()`, set for
  `coex`; [Bank 2 as a module heap](#bank-2-as-a-module-heap)).
- The high region is full: the area (24128 bytes, of which osmosdr takes 24064) and
  `module_high_mem` (14528, of which `sdr` takes 14372).
- micropython takes 24064 of the area too.
- The log queue holds 256 messages; link's shell stack is 3072 bytes.

### Bank 2 as a module heap

- `BANK2` (an app flag next to `AREA` and `CONSOLE`, in the app table) gives the boot bank 2,
  64 KiB at 0x3fcd0000 (`__esp_sdr_bank_start`, the bank; the ring's banks 0 and 1 are
  below it). `heaps_init()` makes it a `k_heap` only in such a boot; other boots are as before.
- Loading a module, llext first takes its regions from `module_heap`. On `-ENOMEM` (llext frees
  what it took) the module loads again, as a whole, with the bank-2 heap in `module_heap`'s place
  (`region_heaps_bank2`, the same per-region mechanism; its bss stays in the high region where it
  was). Whole modules, not regions, so a module's code and data stay together. In `coex`
  `phy` and `wifi` (33.4 KB) fill `module_heap` and `sdr` (9.6 KB) goes to bank 2, which has room
  for all three (65536 bytes).
- The SDR then stays off the bank. `ext/sdr_up.c` calls `esp_sdr_bank2_reserve()` when the loader
  says so (`multiapp_bank2_reserved()`), and the library:
  - runs every ring on banks 0 and 1 (`spare_bank_app`, unit 0 becomes 2048 pairs; a longer unit
    is `-EINVAL`), whatever the caller's configuration;
  - gives no snapshot buffer (`esp_sdr_ring_burst_buf()`), and `burst_arm()` refuses already;
  - makes `esp_sdr_bank_usage()` fail with `-EBUSY`, which every user of the bank checks first:
    `esp_sdr_rx_capture()`, `_capture_with()` and the other captures into it, transmit
    (`esp_sdr_tx.c`, DAC), the trigger snapshot and loop transmit (not built here). `esp_sdr_init()`
    does not need the check.
  - Not touched: the bank-1 capture (`esp_sdr_rx_capture_bank()`), which runs outside a ring.
  - The ring stage and chancap, which use bank 2 with `spare_bank_app`, are not built into
    multiapp; `esp_sdr_stage_init()` has no refusal and must not be enabled with `BANK2`.
- Nothing else is in the bank: MCUboot's segments load at 0x3fcb6900 and 0x3fce4f08, outside it
  and only at boot. The heap is not zeroed (llext zeroes its bss).
- `multiapp run` reboots into an app with `BANK2` unless the boot already is one, as for the area.
- `coex` therefore has the ring only (`coex sdr ... burst` is refused).
- Run on the DevKitC: `sdr` lands in the bank (data 0x3fcd0060, fast code at its instruction
  alias 0x403c027c) and its ring windows run beside Wi-Fi.

### Stacks

Internal RAM stacks are sized so their peak with every app exercised is at most 85 %. The peaks
come from `kernel thread stacks`; main's is in `multiapp info`, the USB thread's in the last DFU
download in `multiapp crash`. In bytes:

| Stack | Peak of size | Note |
| --- | --- | --- |
| main | 1936 of 2432 | the PHY calibrates on it as its module loads |
| `esdr_rx` | 1792 of 2560 | |
| `esdr_tx` | 800 of 2048 | |
| the driver's event thread | 1152 of 1536 | |
| network receive thread | 1680 of 2560 | in PSRAM |
| USB thread | 1008 of 1280 | |
| drive thread | 880 of 1152 | while the host copies 2 MB |
| drive thread, with the display | 1264 of 1728 on the XIAO (73 %) | the SD stack runs on it |
| `logging` | 77 % | the highest of the others |
| kernel heap | 2364 of 3072 | |
| `IRQ 01` | 512 of 768 | |
| `mp_stack` | 13696 of 16384 (83 %) | the highest; with the `receiver` and `datalink` eggs; 10080 with the others, 13664 standalone |

- The drive thread's peak with the display comes from a card that never reports an error. The SD
  stack's error paths have not run on this stack, which is why it has more room than the rule asks.
- Python's own check stops recursion at about 15520, and C code called from Python at that depth
  has about 860 bytes left.

### History: the standalone apps, 2026-10-09

Each app's S3 build (M), read from `zephyr.elf`. The gap is from the end of the DRAM image to the first
bank the app reserves.

| App | IRAM | DRAM | Gap to first bank | High region | Flash code | Flash rodata | PSRAM |
| --- | --- | --- | --- | --- | --- | --- | --- |
| capture | 61 KB | 170 KB | 125 KB | 0 | 341 KB | 447 KB | 0 |
| rfprobe | 67 KB | 189 KB | 106 KB | 0 | 408 KB | 528 KB | 0 |
| wpan | 89 KB | 164 KB | 0.2 KB | 37 KB | 430 KB | 532 KB | 2.6 MB |
| osmosdr | 87 KB | 163 KB | 0.4 KB | 37 KB | 413 KB | 530 KB | 2.6 MB |
| vrt_49_2 | 84 KB | 228 KB | 1.7 KB | 20 KB | 491 KB | 628 KB | 2.6 MB |
| link | 92 KB | 228 KB | 1.0 KB | 39 KB | 460 KB | 599 KB | 1.7 MB |

- The part every app has (kernel, drivers, Wi-Fi and PHY blobs) is 60 to 75 KB of IRAM and 60 to
  90 KB of DRAM; the apps' own DRAM is mostly buffers.
- Imports per app from the loader: capture 17, rfprobe 56, wpan 60, osmosdr 68, vrt_49_2 108, link 92;
  197 symbols in the union.

<!-- nav-start -->
Previous: [multiapp internals: hot-swapping, apps as files and drivers](multiapp-internals-swapping.md) · Up: [multiapp internals](multiapp-internals.md) · Next: [multiapp internals: measurements](multiapp-internals-measurements.md)
<!-- nav-end -->
