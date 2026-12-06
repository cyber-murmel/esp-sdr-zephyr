## Constraints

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

## How it works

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

### Prelude, loader glue and app Kconfig

#### The prelude

`include/multiapp/ext.h`, put in front of every C source with `-include`, turns what an extension
cannot do into what it can:

- `SHELL_CMD_REGISTER()` and `SYS_INIT()` become constructors.
- `LOG_MODULE_REGISTER()` becomes a declaration.
- Slabs are initialized in a constructor.
- `NET_BUF_POOL_DEFINE` leaves a descriptor in `.multiapp_host`, from which the loader defines the
  pool: net_buf finds pools by their index in a loader section.
- `.noinit` and the PSRAM section attributes join `.bss`, because llext loads only one NOBITS
  section.
- The app's `app_usb_init()` becomes a call that does nothing
  ([Flash access from a PSRAM stack](../multiapp-internals-chips-bugs.md#flash-access-from-a-psram-stack)).

#### Generated loader glue

- `exports.py` makes the loader export exactly the symbols the extensions import, in its own export
  group, and register their log modules.
- Zephyr's default export groups, every syscall kept in IRAM, are off.
- A symbol the loader lacks fails the loader's link.
- With `CONFIG_LLEXT_IMPORT_ALL_GLOBALS` the loader finds an app's hooks by name, such as
  `app_usb_dfu_prepare()`.

#### The app's own Kconfig values

An extension compiles against the loader's `autoconf.h`. `appconfig.py` writes the app's
`CONFIG_APP_*` values into a header included after it.

#### Proxy shell roots

- The loader (`src/apps.c`) registers the apps' root commands (`probe`, `wpan`, `sdr`, `link`,
  `ofdm`, `hello`) as dynamic commands that forward to the loaded app.
- So the shell, and the tools that drive it, look as standalone.
- The app's `main()` runs in a loader thread (`CONFIG_MULTIAPP_STACK_SIZE`, stack in PSRAM).

### Modules

Modules (`multiapp_module()`) are extensions without a `main()` that other extensions call.

- Each is named by the apps and modules that need it (`REQUIRES`).
- The loader loads them in order before the app, each from its file with its
  [trailer](../multiapp-internals-swapping.md#the-trailer) checked as an app's, and runs their constructors.
- llext finds what an extension imports in the loader first, then among the loaded extensions.
- `exports.py` leaves what a module defines out of the loader's exports, and modules link with
  `-Bsymbolic`, so their own globals stay theirs even where the loader has the same name.

#### Modules in internal RAM

`INTERNAL` places a module as a standalone image places the same code:

- `IRAM_ATTR` code (`.module_fast`, `ext/module_fast.ld`), data and bss in internal RAM;
- the rest of its code and its read-only data in PSRAM, where a standalone image has flash.

Loading it:

- `CONFIG_LLEXT_REGION_HEAPS` lets one load take each region from a heap of its own, and
  `LLEXT_MEM_TEXT_ALT` gives llext the second code region.
- That region comes from `module_heap` (`src/apps.c`, below bank 0, see
  [Internal RAM: bank 0 and the area](#internal-ram-bank-0-and-the-area)) and runs at the
  instruction bus alias of its data bus address (`SOC_I_D_OFFSET`): the same trick as PSRAM,
  without a cache to sync.
- `HIGH_BSS` puts bss in the high region ([Code placement](../../dev/code-placement.md)): `sdr`'s DAC
  state.
- What llext only reads while loading stays in PSRAM.

#### Linking internal modules

- `INTERNAL` modules link with `--no-relax`.
- `fastcheck.py` fails the build if a blob's fast code reaches other sections PC-relative. The <!-- term-ok -->
  linker leaves no relocation for that, so it would point elsewhere once the two regions are loaded
  apart.
- The PLT stays at the start of the cold code, where the linker's own script puts it next to
  `.got.plt`. llext writes each import straight into the caller's literal (`R_XTENSA_JMP_SLOT`), so
  the PLT's lazy-binding stubs should never run
  ([The PLT in internal RAM](../multiapp-internals-chips-bugs.md#the-plt-in-internal-ram)).

#### The radio as modules

| Module | Holds |
| --- | --- |
| `phy` | `libphy`, `librftest`, the HAL's PHY glue, the radio arbiter (`esp_sdr_arb.c`, S3) |
| `sdr` | `lib/esp_sdr`, brought up by `multiapp_module_up()` in `ext/sdr_up.c` |
| `ieee154` | `lib/ieee802154` |
| `wifi` | the Wi-Fi driver and its blobs, REQUIRES `phy` ([the driver](../multiapp-internals-swapping.md#the-stock-wi-fi-driver-as-a-module)) |
| `espnow` | `espnow.o` of `libespnow.a`, a Zephyr-side API and the `espnow` shell, REQUIRES `wifi`, all in PSRAM ([ESP-NOW](../multiapp-internals-swapping.md#esp-now-as-a-module)) |

- The loader has none of them and no Wi-Fi driver (`CONFIG_ESP_SDR_PHY_ONLY`,
  `CONFIG_ESP_SDR_AS_EXTENSION`).
- A boot loads what its app names, and a boot without an app brings no radio up.
- On the S3 the arbiter (`CONFIG_ESP_SDR_ARB=y` in `socs/esp32s3_procpu.conf`) sits in `phy`,
  so one copy serves `sdr` and `wifi`, whichever loads. `phy` links with `--wrap` of
  `esp_phy_enable()` and `esp_phy_disable()`, so the arbiter's `__real_` calls are `phy`'s own;
  `wifi` links with the same wraps, and its calls reach `phy`'s exported `__wrap_` pair.
- The library does not call `phy`'s code the other way: `phy` loads first and cannot import from
  `sdr` or `wifi`. The SDR registers its side of a claim and a release
  (`esp_sdr_arb_set_ops()`, from `esp_sdr_init()`), and `wifi` its channel
  (`esp_sdr_arb_wifi_attach()`, from its `multiapp_module_up()`).
- The arbiter is S3 only; on the S31 `phy` and `sdr` are one module with its own wrap list.
- The sources come from each library's `sources.cmake`, so standalone apps and modules build the
  same files.

#### Devices in a module

`DEVICES` marks a module that defines devices. Its `DEVICE_DEFINE()` cannot join the loader's
sections, so:

- `ext/module_devices.ld` keeps its init entries in the kernel's order, and the loader runs them after
  the module's constructors (`do_device_init()`).
- The prelude sends `device_get_binding()` to `multiapp_device_get_binding()`, which also searches
  the loaded modules.
- The table's bounds reach the loader through an object (`ext/module_devices.c`), because llext
  exports only functions and objects, not the untyped symbols of a linker script.
- A `DEVICES` module whose table is missing or empty refuses to load.

#### Blobs in a module

`multiapp_blob()`, `LIBS` and `VERSION_SCRIPT` bring Espressif's libraries into a module:

- They are not built for a shared object. Their pointer tables in `.rodata*` need dynamic
  relocations, which the linker refuses in a read-only section, so a copy of the archive gets them
  writable.
- llext then merges sections by flags into regions, and writable data in front of `.got.loc` would
  make the data region enclose it: `ext/module_blobs.ld` moves it behind `.got`.
- The archives also hold test code calling functions the loader does not have. A version script names
  the exports and `--gc-sections` drops the rest.
- `ext/phy.ver` leaves 36 KB of code against 84 KB, and 132 bytes of bss against 42 KB. With
  `wifi` sharing the module it also exports the blobs' set, 17 names more (`phy_change_channel`,
  `noise_check_loop`, `register_chipv7_phy_init_param`, `esp_phy_modem_init` and others), the
  wrapped pair and the arbiter's API. A name missing there fails the loader's link (`exports.py`
  exports an import no module defines), and `tests/host/test_exports.py` checks the list.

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
  256 words it needs; EP4's 128 are one 512-byte packet, the least a bulk IN endpoint has. The
  table was `<16 128 400 16 16 16 16>`, which left MSC no bulk endpoint next to the stream (history).
- `tests/host/test_multiapp_drive.py` does this arithmetic from the devicetree's FIFO tables
  and the apps' masks, and also shows that `vrt_49_2` has no room for the drive.

osmosdr's vendor class is built in the loader. Its calls into the app go through forwarders in
`src/osmosdr.c` that look the app's functions up by name, so the boot's app is loaded before USB
starts.
