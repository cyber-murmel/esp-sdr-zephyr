## What runs where

### Constraints

- **Every app still builds and runs standalone**, with its own `prj.conf`, overlay and `main()`,
  unchanged in behavior. multiapp compiles the same sources; no app source moves.
- **Internal RAM is the binding constraint.** IRAM and DRAM share one pool, and the image must end
  below the banks the configured apps reserve ([Code placement](../../dev/code-placement.md)).
  Extensions therefore run from PSRAM.
- **Kernel configuration cannot differ per app.** USB classes, network buffers, SMP and heap sizes
  are fixed when the loader is built; the loader carries the union of what its apps need.
- **Constructs that register through linker iterable sections** do not work in an extension as
  written, because its sections do not join the loader's: `SHELL_CMD_REGISTER`,
  `USBD_DEFINE_CLASS`, `SYS_INIT`, `LOG_MODULE_REGISTER`, `K_THREAD_STACK_DEFINE`, static memory
  slabs, `NET_BUF_POOL_DEFINE`. On the S31 `exports.py` fails the build for the ones that need the loader's boot-time
  initialization (`k_heap`, `k_mem_slab`, `net_buf_pool`, `K_THREAD_DEFINE` data) and for an extension with more than
  one NOBITS section.
- **Exit is an unload, or a reboot.** `multiapp run` stops the loaded app, unloads it and the
  modules the next app does not take over, and loads the rest, when the two boots are compatible
  ([Unloading](#unloading)). A different USB profile, a console app, anything that refuses to stop
  or an error half way leaves the name in RTC memory and resets, as before.

### Code in PSRAM

- The S3's cache MMU maps the data bus window (0x3c000000) and the instruction bus window
  (0x42000000) through one table.
- So a PSRAM page written at data address D executes at D + 0x06000000, after a data cache
  write-back and an instruction cache invalidate.
- llext keeps one address per region. A local Zephyr change (`CONFIG_LLEXT_EXEC_ALIAS`,
  `llext_heap_init_harvard_exec()`) copies and patches through the writable address and uses the
  alias for relocations, the symbol table and the init/fini check.
- The ESP cache driver has no instruction cache operations: the loader syncs the range itself after
  `llext_load()` (`sync_text()` in `src/apps.c`).

Both heaps are in PSRAM and not zeroed at boot:

| Heap | Option | Size |
| --- | --- | --- |
| Code | `CONFIG_MULTIAPP_INSTR_HEAP_KB` | 1344 KiB |
| Data | `CONFIG_MULTIAPP_DATA_HEAP_KB` | 1024 KiB |

### Internal RAM: bank 0 and the area

#### NCM's buffers in bank 0

NCM's DMA buffers are in bank 0 (`multiapp_bank0.ld`): USB DMA needs internal RAM, and `vrt_49_2`
never runs the ring, so bank 0 is free in its boots.

#### The area

- An internal RAM area has one user per boot.
- Buffers an app must keep in internal RAM (`ESP_SDR_HIGH_BUF_DEFINE()`,
  `ESP_SDR_HIGH_STACK_DEFINE()`) become loader objects in `multiapp_area`, 24 KB of the high region
  (`AREA` in `multiapp_extension()`).
- osmosdr takes 23 KB; the 802.15.4 driver gets the area in the other boots
  (`CONFIG_ESP_SDR_IEEE802154_HIGH_RAM_APP`).
- The area has one owner per boot: an `AREA` app, `ieee154`, or the `wifi` module (its private heap
  is the whole area, so `wifi` is declared `AREA`). The objects of every extension start at the
  area's beginning, so two owners would overlay each other.
- The rule is checked three times. `exports.py` fails the build when an extension that does not
  own the area has buffers in it (`--area-owner`). The loader refuses a second owner
  (`area_claim()`, `-EBUSY`) and an extension with a region inside the area (`area_check()`,
  `-EFAULT`); `ieee154` gets no area when anything owns it. `tests/host/test_exports.py` covers
  the first.


- `multiapp run` reboots when the USB profile or the area's owner changes.

### USB profiles

- All class code lives in the loader.
- The S3's OTG controller has 4 IN endpoints for classes (`GHWCFG4.INEps`), and the union of the
  apps' classes needs 6.
- So the loader registers a subset per boot: `app_usb_classes()`, a weak hook in `lib/app_common`
  between registering the classes and `usbd_init()`, unregisters what the boot's profile does not
  name.
- The profile is `multiapp_usb_profile()` (`src/profile.h`): the app's `USB` mask in
  `multiapp_extension()` plus the drive, `MULTIAPP_USB_MSC`, for every app that leaves an IN
  endpoint free. A boot without an app has the drive alone.

| Class | In the profile of | IN endpoints |
| --- | --- | --- |
| CDC-ACM (shell) | every boot | 2 |
| CDC-NCM | vrt_49_2 | 2 |
| vendor bulk (`usb_sdr.c`) | osmosdr (S3 and S31) | 1 |
| MSC (the volume as a drive) | every boot but vrt_49_2's, and the boots without an app | 1 |
| DFU | every boot | 0 |

The classes take IN endpoints first fit, in registration order (the classes sort by name:
`cdc_acm_0`, `cdc_ncm_0`, `dfu_dfu`, `esp_sdr_usb`, `msc_0`), and an endpoint is bulk only if its
FIFO holds a packet (`dwc2_driver_preinit()`: 64 bytes at full speed, 512 on the S31, whose
controller is high-speed capable). The endpoints each profile ends up with:

| Chip, profile | EP1 | EP2 | EP3 | EP4 |
| --- | --- | --- | --- | --- |
| S3, 0x4 (hello, capture, rfprobe, wpan, link, ...) | CDC notification | CDC data | MSC | free |
| S3, 0x1 (vrt_49_2) | CDC notification | CDC data | NCM notification | NCM data: no MSC, no endpoint left |
| S3, 0x6 (osmosdr) | CDC notification | CDC data | vendor stream | MSC |
| S3, 0xc (micropython) | CDC notification | CDC data | MSC (its own disks) | free |
| S31, 0x4 (hello, capture, rfprobe) | CDC notification | CDC data | MSC | |
| S31, 0x6 (osmosdr) | CDC notification | CDC data | vendor stream | MSC |

- S3 (OTG FS): FIFOs `<32 32 32 24>` words for EP1 to EP4, so every one takes a 64-byte bulk
  packet, and the fourth takes MSC next to osmosdr's three.
- S31 (OTG HS): `g-tx-fifo-size = <16 128 288 128 16 16 16>`. RX (256) and EP0 (32) and these 608
  words are the 896 the controller has, and no FIFO is deeper than its power-on 512. EP1's 16
  words make it interrupt-only (CDC's notification); EP3's 288 keep osmosdr's stream above the
  256 words it needs; EP4's 128 are one 512-byte packet, the least a bulk IN endpoint has.
  The earlier table is in [History](#history).
- `tests/host/test_multiapp_drive.py` does this arithmetic from the devicetree's FIFO tables
  and the apps' masks, and also shows that `vrt_49_2` has no room for the drive.

osmosdr's vendor class is built in the loader. Its calls into the app go through forwarders in
`src/osmosdr.c` that look the app's functions up by name, so the boot's app is loaded before USB
starts.
