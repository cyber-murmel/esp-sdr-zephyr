## How an app is loaded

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
