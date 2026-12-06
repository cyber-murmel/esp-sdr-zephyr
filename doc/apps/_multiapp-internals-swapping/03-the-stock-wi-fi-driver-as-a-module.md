## The stock Wi-Fi driver as a module

The module is built by `wifi.cmake`. The loader is built without the driver, so neither fork
changes.

### What it builds

- What a build with `CONFIG_WIFI_ESP32` adds to one without: the driver, the hal's glue, 108
  supplicant files and the blobs.
- The supplicant uses its internal crypto, so there is no mbedTLS (`ext/wifi_shim`).
- The PHY is the `phy` module's (`REQUIRES phy`), shared with the SDR. The module has no `libphy`
  or `phy_init.c` of its own; `phy.ver` exports what it imports, and `esp_phy_enable()` and
  `esp_phy_disable()` go to the arbiter (`WRAP`). Its `multiapp_module_up()` tells the arbiter
  that Wi-Fi is in this boot (`esp_sdr_arb_wifi_attach()`).
- A Wi-Fi boot therefore loads `phy` first, and `sdr` too when its app asks. `wifi` also cannot
  load with an `AREA` app or `ieee154`: its heap is the area (a CMake error).

### The PHY, the arbiter and PLL tracking

- The arbiter owns the real PHY power calls. Wi-Fi's enable and disable are two clients of it
  beside the SDR's claim ([Coexistence](../../radio/coexistence.md)).
- The hal's PLL tracking (`phy_common.c`, a timer every second and a call at each enable) is on
  only where `CONFIG_ESP_WIFI_ENABLED` is set. Wi-Fi had it in its private copy of the file; the
  shared `phy` is compiled with it too, which would also track while the SDR holds the PHY (its
  windows, its standing claim) and open gaps in the ring.
- So `phy` links with `--wrap=phy_param_track_tot` and the arbiter lets that call through only
  while Wi-Fi holds the PHY and the SDR does not (`win.wifi_on && !win.claimed`, read without a
  lock because the timer holds the PHY lock the arbiter's real calls take). The timer runs as it
  did before; its callback does nothing in boots without Wi-Fi and under an SDR claim.
- The SDR alone: `esp_sdr_init()` finds no Wi-Fi attached and takes a standing claim with no
  deadline, so `osmosdr`, `wpan`, `capture` and the others need no claims. With Wi-Fi attached it
  takes none and an app claims per window (`coex`). A standing claim held when Wi-Fi attaches
  (`sdr` loaded first) is released; an app that needs both should require `wifi` before `sdr`.

### ESP-NOW as a module

- `libespnow.a` has two objects. `manatick.o` (the `mt_` layer, `g_mt`, `mt_get_peer_info`,
  `g_espnow_user_oui`) is read by `libnet80211`, so it stays in `wifi`; `espnow.o` (the `esp_now_`
  API) is the `espnow` module's, which loads after `wifi` and cannot be imported from. `multiapp_blob()`
  makes both copies with `ar d` (`NAME`, `DROP`): `wifi` without `espnow.o`, `espnow` without
  `manatick.o`. `manatick.o` needs nothing from `espnow.o`.
- `espnow.o` imports 9 functions, 2 objects (`g_wifi_menuconfig`, `g_wifi_nvs`) and the 20 `mt_`
  functions from `wifi`, and `g_osi_funcs_p` and `memcpy` from the loader. `wifi.ver` exports them,
  and `esp_wifi_get_mode()`, `esp_wifi_set_mode()`, `esp_wifi_get_mac()` and
  `esp_wifi_connectionless_module_set_wake_interval()` for the module's own code
  (`tests/host/test_exports.py`).
- `ext/espnow.c` is the module's code: `include/esp_sdr/espnow.h` (init in station mode if the
  driver left none, peers, `esp_sdr_espnow_send()` with a counted send status, receive into a
  `k_msgq` or a callback, wake window, statistics) and the `espnow` shell (`init`, `peer`, `send`,
  `stats`, `window`, `chan`, `rx`), the commands of the former `coexbench` app, plus `rx`. `espnow.ver` exports that API and
  `esp_now_*`; a root command needs a `PROXY(espnow)` in `src/apps.c`.
- Nothing is in internal RAM (not `INTERNAL`, no `IRAM` sections in `espnow.o`): 6806 bytes of code,
  1261 of blob data and 2380 of bss, a 19 KB file (M, from the build), so `coex`'s boot, whose `module_heap` the `phy` and
  `wifi` modules fill and whose bank 2 holds `sdr`, takes it without the internal RAM changing.
  The file has no built-in copy (`FILE_ONLY`).
- The apps: `coex` requires it, and `espnowtest` (`ext/espnowtest.c`, no code of its own) boots
  `phy`, `wifi` and `espnow` without joining an access point.
- History: `wifi` itself grew when `espnow.o` was split off: it exports what `espnow.o` calls, so the linker keeps more of `manatick.o` and
  `net80211` (code 256669 to 268465 bytes, read-only 43746 to 46578, all PSRAM), and its internal
  bytes by 116 (data 3592 to 3596, bss 15432 to 15544; code 2529 as before). Its internal total is
  22.8 KB, `phy` 10.7 KB, so `wifi` and `phy` still take 33.6 of `module_heap`'s 35.8 KB.

### The coex app

- `ext/coex.c` and `ext/wifitest.c` (the `wifi` commands, the AP password only from the shell) on
  `REQUIRES wifi sdr espnow`, no `AREA`: ESP-NOW under the ring windows.
- `coex ps`, `coex listen`, `coex chan`, `coex sdr` and `coex arb` are the former `coexbench` app's;
  `coex sdr` now runs on CPU 1 with ring windows (`ESP_SDR_RING_WINDOW` ends, sink gaps counted),
  not bursts (`burst` returns `-ENOTSUP`). `coex cap` was not ported. The driver
  calls it makes (`esp_wifi_set_ps()` and a few more) are exported by `wifi.ver`. The PHY event
  log (`coex log`) was not ported (it needs `--wrap` of Wi-Fi blob symbols).
- Its ring sink runs from PSRAM (`place.h`), as osmosdr's.

### Its Kconfig

- A second Kconfig pass runs on the loader's fragments with `ext/wifi.conf` on top.
- `extconfig.py` writes the difference as a header each source includes after `autoconf.h`.
- It fails the build if a symbol that is not the module's own differs, because that could change
  what loader and module agree on, such as a kernel struct.

### Placement

- It is placed as an image with the driver and its IRAM options off (`ext/module_wifi.ld`).
- `.wifi*iram` and the blobs' read-only data go to PSRAM, where such an image has flash.
- Only `.iram1`, `.dram1`, data and bss go to internal RAM.
- The read-only data needs dynamic relocations, so its input sections are writable. A
  `(READONLY)` output section tells llext to load it with the rest of the read-only data.

### Its memory

- The driver's `k_malloc()` and thread stacks come from a private heap in the area, through
  `--wrap` (`ext/wifi_glue.c`), since no other module uses the area in such a boot.
- The blobs' own buffers are in PSRAM (`CONFIG_ESP_WIFI_HEAP_SPIRAM`).
- The loader's kernel heap stays small.

### Its interface

- A `net_if` must be in a loader section, so the loader defines one (`src/wifi_netif.c`), down, on a
  device that does nothing.
- As the module loads, its private device takes over `iface->if_dev->dev`, and the stack reaches
  the driver through that pointer on every call.
- The driver's own name for its interface is pointed at the loader's (`ext/wifi_prelude.h`), and a
  `NET_IF_DECLARE()` left in it fails the build.
- `wifi_mgmt.c` stays in the loader, along with IPv4 and DHCPv4.

### Its core

The blob wants its task and interrupt on one core, and CPU 1 is the SDR's in a `coex` boot (its
worker and the ring): a Wi-Fi task pinned there starved with a blob lock held, and `coex sdr`
hung. So the module pins its task to CPU 0 (`ext/wifi.conf`) as a standalone image does, with USB.
A loader without the driver reserves the WMAC interrupt on CPU 1 (`esp_cpu_intr.c` tests
`CONFIG_ESP32_WIFI_TASK_PINNED_TO_CORE_0`), so the loader defines that name for the build
(`zephyr_compile_definitions()` in `CMakeLists.txt`; nothing else in the tree reads it but the
driver) and interrupt 0 is reserved on CPU 0 in every boot, not on CPU 1. The S31 does not use
this.

### No built-in copy

The module is `FILE_ONLY`: it runs from its file or not at all, and the boot then falls back to the
drive. The file is only stat-ed at each boot, not read.
