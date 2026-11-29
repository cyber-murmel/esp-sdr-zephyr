## Other chips

### ESP32-C6: complete images

- multiapp does not exist for the C6. What the WHY2025 badge's C6 has instead does the same job
  differently; its usage is in [osmosdr_serial](../../../apps/osmosdr_serial/README.rst).
- This design cannot move there: no PSRAM for code, about 13 KB left in SRAM block 0 with the SDR's
  image, blocks 1 and 2 the gapless capture's, and loader options and module linking built around
  Xtensa shared objects.
- So MCUboot holds five complete images, and `lib/boot_select` starts the SDR unless a flash sector
  asks for another, until the next power-on.

#### Capture under MCUboot

The SDR had to move from the ROM's simple boot to MCUboot, and its capture was measured on both,
15 s each:

| Through the P4 | Simple boot | Under MCUboot |
| --- | --- | --- |
| Gapless 80 MS/s: radio pairs, ring errors, bad blocks | 1199765484, 0, 0 | 1199766546, 0, 0 |
| Gapless 40 MS/s: radio pairs, ring errors, bad blocks | 1799686878, 0, 0 | 1799680769, 0, 0 |
| `spectrum` at 250 kS/s, 20 s: gaps, overflows | 0, 0 | 0, 0 |

- Over the air against the Communicator, two rounds on the same desk: about -55 dB on both images in
  the first, about -65 dB on both in the second. The level moves with the room, not the image.
- Each app ran from its slot: `capture`'s survey, 0 failed; `rfprobe` and `wpan` answer on their
  shells; `zstack` boots.
- A damaged image fell back to the SDR, and a power-on ended a request.

### ESP32-S31: RISC-V extensions

On the ESP32-S31-Function-CoreBoard-1 the chip has one core, 16 MB of octal PSRAM and the USB 2.0
HS port J4 for the shell, the drive, DFU and osmosdr_hs's stream, and gigabit Ethernet for MCUmgr, SSH and MicroPython's
REPL ([Network services](../../dev/network-services.md)). It boots into `osmosdr_hs`, and
`hello`, `capture`, `rfprobe` and `micropython` are the other apps. Where it differs from the S3:

#### Relocatable objects

- On RISC-V llext loads only those (`ld -r`).
- A shared object's `.rela.dyn` names no section, so llext skips it, and its PLT reaches `.got.plt`
  PC-relative across regions llext places apart. <!-- term-ok -->
- `ext/llext_riscv.ld` groups each kind in one section per llext region and makes one `.bss`
  (llext takes a single NOBITS section; libphy alone has six).
- It also collects the IRAM_ATTR code as `.module_fast` and drops `.eh_frame` (its SET6/SUB6
  relocations are not llext's).
- An extension with archives links with `--gc-sections`: what it compiles is kept, and of the
  archives only what it reaches.
- So are the hal's sources it compiles, built with a section per function: the PHY glue's antenna
  helper calls `gpio_config()`, which the loader lacks.
- `exports.py` reads the objects' symbol tables.

#### No alias

- Code runs where llext writes it: one heap of 2368 KiB in PSRAM (`.ext_ram_noinit`, not zeroed at
  boot).
- This Chip's `EXT_RAM_NOINIT_ATTR` is internal RAM, so `esp_sdr_place.h` names the section.
- `sync_text()` writes the data cache back, invalidates both instruction caches (`Cache_*_Addr()`
  with this Chip's cache map) and runs `fence.i`.
- PMA marks PSRAM executable and PMP's entries are unlocked, so the code runs from PSRAM and
  internal RAM alike.

#### TLS

The libc uses thread-local storage, and llext relocates no TLS access:
`CONFIG_CURRENT_THREAD_USE_TLS=n` makes `k_current_get()` a call.

#### The radio as one module

- `sdr` holds the hal's PHY glue, the library and the blobs.
- The PHY library's calls into two ROM functions go to wrappers in the library (`--wrap` in the
  partial link), which only a module holding both can link; the loader links the ROM's PHY symbols.
- 9.2 KB of it is internal RAM (IRAM_ATTR code, data, bss), the rest PSRAM.
- It comes up in about 116 ms.

#### osmosdr_hs

- It is built from its own sources as `INTERNAL BANK2`, so its 104 KB of USB batches, which carry
  40 MB/s, are internal RAM, and in TCM group 3 (the bank, 0x2F060000 up to the ROM boot stack
  at 0x2F07AFB0) as the loader's `bank2_heap` (`src/bank2.h`): the boot of an app that does not capture
  lends the group out, and `esp_sdr_bank2_reserve()` keeps the capture, loop transmit, ring and transmit paths off it
  (-EBUSY). The radio module stays in the module heap.
- `ext/usbd_prelude.h` gives it the loader's USB device where it brings up its own, and
  `CONFIG_APP_USB_MSG_HOOK` passes it the device's messages (a suspend stops the stream).
- Its crystal calibration lives in Zephyr settings on ZMS in a partition of its own,
  `calibration` (`cal_partition`, 16 KiB, four erase sectors, at 0x7e0000 in
  `lib/app_common/dts/partitions_s31.dtsi`; chosen as `zephyr,settings-partition` in `socs/esp32s31_hpcore.overlay`).
  The FAT volume is not involved: the device never writes it, GET_CAL never reads it, and SET_CAL on
  the USB thread writes the partition, which the host cannot see ([The calibration partition](../multiapp-internals-swapping.md#the-calibration-partition)).
  `ext.h` registers the settings handlers as the extension loads.
- `west dfu --storage` writes the volume anew; the calibration stays.

#### Memory

The module heap is 16 KB (`CONFIG_MULTIAPP_MODULE_HEAP_SIZE`): the radio module's 9.2 KB of internal RAM
and about 7 KB for an app's fast kernels; osmosdr_hs's 107 KB are in group 3 instead (above). With the
network host (Ethernet, MCUmgr over UDP, `lib/app_common/net`), the image ends at 0x2F02EE80 (UART variant
0x2F02E500), which left 70 KB of the libc arena below the receive ring at 0x2F040000 (SSH, MicroPython's imports and FPU sharing
took most of it later: 23808 B in the product build and 25984 B in the UART variant); the network threads'
stacks are in PSRAM, cold stacks and the system heap in LP RAM, nothing the USB drive touches while a stream runs
(`doc/dev/network-services.md`, "Fit with the LP RAM"). Without the network, with the module heap of 120 KB that held
osmosdr_hs, `_end` was 0x2f03d180, 11904 bytes below the ring (the stage hot-swap, the drive's proxy and the
calibration on ZMS: 2026-11-26).

#### Measurements on the CoreBoard

Against the standalone builds on the same board (2026-11-13 and 14):

| | multiapp | standalone |
| --- | --- | --- |
| osmosdr_hs, 300 s at 20 MS/s | 5,993 M samples, 0 gaps, 0 bad blocks | 5,986 M samples, 0 gaps |
| osmosdr_hs, free CPU at 20 MS/s (loadlog) | 83 %, idle reads 102 to 107 % | 79 %, idle reads 96 to 101 % |
| osmosdr_hs, overflows the device counts | 0 while streaming, 3 to 4 at the stop (0 since, below) | 0 while streaming, 4 at the stop |
| rfprobe, snapshots at the six rates | duration 1.000 of the rate's | 1.000 |
| rfprobe, ring at 20 and 40 MS/s, 3 s | 0 gaps | 0 gaps |

- The overflows at the stop were `esdr_usb`'s: it cancelled its transfers before it turned the
  device off, which then streamed on into nothing.
- It turns the device off first now: three 10 s runs at 20 MS/s each way, alternating, counted 2
  overflows at every stop before and none after (2026-11-15).

#### More osmosdr_hs runs

osmosdr_hs under multiapp also:

- ran 30 s at 10 and 5 MS/s with 0 gaps;
- showed the 2400 MHz crystal harmonic at -3.000 MHz from LO 2403 and +5.000 MHz from LO 2395;
- kept a stored calibration across a reboot;
- streamed through 360 random retunes and a 3 s host stall without a fault, and through SoapySDR.

Its vendor interface is number 3 there (0 standalone); `esdr_usb` and the SoapySDR module find it
by its class.

## Bugs found

### Loader and relocations

#### A pointer past a section

- `R_XTENSA_RELATIVE` looks a GOT entry's target up by section. A table's end pointer, one past its
  last object, lies in no section when padding follows.
- llext said "0x136204 not found in any of the sections", `Failed to link, ret -2`, and the app did
  not start. Small extensions never had a table end at such a place.
- The lookup now accepts one past the end of an allocated section (`arch/xtensa/core/elf.c`).

#### An unseen init table

- A module's init table bounds were linker script symbols, which llext does not export.
- So `wpan`'s radio device never initialized, and nothing reported it until `wpan` said "no radio".
- See [Devices in a module](../multiapp-internals-mechanism.md#devices-in-a-module); `hello mod` covers it now.

#### The PLT in internal RAM

- The PLT in internal RAM was a mistake, and hid a limit. It sat with the fast code, on the belief
  that fast code called the loader through it.
- Its stubs only do lazy binding, which llext does not use. It cost `sdr` 3.2 KB.
- For `wifi`, whose code is over 256 KB, it failed the link: a stub's `l32r` reaches only 256 KB
  back to `.got.plt`, and `ld` reports that as a bare assertion.

#### Extensions built at -O0

Zephyr drops `-Os` from Xtensa extensions. A 1472-byte frame (32 at `-Os`) overflowed a 2048-byte
stack. multiapp keeps the loader's `-Os`.

#### llext relocations

Local Zephyr fixes for:

- `R_XTENSA_GLOB_DAT` dropping its addend;
- alignment padding making `.bss` claim `.exported_sym`'s relocations;
- a shared object's `.bss` 12 bytes off its 16-byte alignment, which the S3's 128-bit loads round
  down silently.

#### Stale extensions

Zephyr's llext CMake rule never rebuilt `<target>_debug.elf` after an edit. Local Zephyr fix.

#### The freed symbol table

llext frees an extension's symbol table after loading; the shell recognizes dynamic entries by loader
section address.

### USB, CPUs and threads

#### USB on the radio's CPU

- `main` could start USB on the radio's CPU. USB's and the watchdog's interrupts land on the CPU
  that allocates them, and a thread can come back from any wait on the other CPU.
- A `capture` boot reported CPU 1.
- With MicroPython's ring on, an image update then died part way through on a watchdog reset
  (reset reason 7) in 2 of 3 tries, with no crash record, because the ring masks interrupts on that
  CPU.
- `main` now pins itself to CPU 0 first (`app_cpu_pin_self()`): 6 of 6 updates with the ring on and
  3 of 3 with the transmitter on.
- Every boot had this hazard, not only this app.

#### NCM unregistered before init

Unregistering NCM before init crashed: its shutdown removed a descriptor it never added. Local
Zephyr fix.

#### link's shell stack

`link decode` and `link bench` overflowed the shell stack (a 3.6 KB decode chain). They run on the
paused MAC thread now (`link_mac_run_paused()`). osmosdr's receive thread has 2560 bytes.

### Updates and the volume

#### Refusals taken for crashes

- After a new image, a file-only module's old file is refused and the boot comes up as a drive.
- The guard against crash loops then skipped the autostart once more, even with the right volume
  written.
- Now only a boot that dies is skipped.

#### The volume 4 KiB off

`flash_img` writes an MCUboot image, from the start the swap-using-offset layout gives the update
slot: the volume landed 4 KiB into its partition. Its DFU target uses `stream_flash`.
