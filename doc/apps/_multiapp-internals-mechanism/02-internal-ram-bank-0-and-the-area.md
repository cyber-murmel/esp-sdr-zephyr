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

##### Bug story: `coex` worker stack in the area

- **Problem:** `ESP_SDR_STACK_DEFINE()` follows `ESP_SDR_PLACE_STACK`, the high region on the S3,
  which in an extension is `ESP_SDR_HIGH_STACK_DEFINE()`: a loader object in the area at offset 0.
- **Symptom:** `coex`'s worker stack (3 KB, painted 0xaa when the thread started) overlaid the
  Wi-Fi module's heap.
- **Fix:** the stack is pinned to PSRAM (`place.h`). `wifitest` has no such object.
- **Check:** the area-owner check above fails the build for such an object in an extension that
  does not own the area.

- `multiapp run` reboots when the USB profile or the area's owner changes.

### Unloading

Replacing the running app without a reboot (`CONFIG_MULTIAPP_UNLOAD`, on by default on the
ESP32-S3 and the ESP32-S31). The code is in `src/apps.c`.

Evidence (bench numbers in [The soak](#the-soak); other switch results in the [measurements](../multiapp-internals-measurements.md) log):

- S3: soaked on the board (`tmp/coex/t6soak.py`).
- S31: the in-place switches ran on the CoreBoard in the hot-swap round (2026-11-26: 100 cycles
  rfprobe and hello, `capture`, 20 restarts of `osmosdr`, no reboot, flat heaps) (M). They were not
  run again after the network host ([The ESP32-S31, in place](#the-esp32-s31-in-place)).

#### When it applies

`multiapp_request()` switches in place when all hold, and reboots otherwise:

- the next app has the same USB profile as the boot (the classes the loader registered at boot stay);
- neither the running app nor the next one is a `console` app (the shell gave up the port for good);
- the loaded app has not brought disks of its own for the drive (`MULTIAPP_USB_OWN_DISKS`,
  MicroPython; it is a console app too). The host's drive stays up through a switch, and the host may
  hold it: the device's own reads of the next app's file take the volume from it first
  ([The drive](../multiapp-internals-swapping.md#the-drive));
- the app stops (below) and every step of the unload succeeds. An error after the app ended leaves
  what was loaded and reboots into the next app; the boot then has no state to clean.

The area has one owner per boot, and the owner leaves with its extension (`area_owner`, `area_app`
follow the loaded app: osmosdr's buffers and the Wi-Fi heap take turns). Bank 2 as a second module
heap (`BANK2`, `coex`) changes what the SDR module learns when it loads, so a switch that adds or
drops `BANK2` unloads every module and re-initializes the heap first (it logs what a leak left in
it). Still a reboot: console apps (`micropython`), a changed USB profile (osmosdr with its vendor
class, vrt_49_2 with NCM, against the rest), and any app whose `main()` does not return and that has
no stop hook (`capture` has one, between two steps of its survey: `rfprobe` is the app of the soak).

#### The order

1. **The app.** Its optional `multiapp_app_stop()` (found by name, as `app_usb_dfu_prepare()`; the
   `wifitest` and `coex` apps have one: net_mgmt callback, the `coex` run's thread) asks `main()` and
   the app's threads to end. The loader joins `app_thread` for `CONFIG_MULTIAPP_STOP_TIMEOUT_MS`; an app
   still running then keeps running and the request reboots. `multiapp_app_stop()` returning an error
   does the same.
2. **The app's extension** (`ext_unload()`): use count checked first (`llext_unload()` counts down
   even when it returns early, so a module that is still imported from must not reach it),
   `llext_teardown()` (the destructors, below), a sweep of threads that live in its regions (the
   thread, its stack or its entry in a region: aborted, logged as a warning, since such a thread may
   hold a loader lock), its shell roots, then `llext_unload()` (which flushes the deferred log first).
   The USB message hook the app set is dropped, and the loaded app, its info and its devices are
   forgotten.
3. **The modules**, newest first, as far as the next boot's order differs. The next boot's list is
   what `load_modules()` would load (each module after those it requires). The loaded modules are
   a stack: those of the common prefix stay, everything after the first difference goes. So `coex`
   (phy, wifi, sdr, espnow) to `wifitest` (phy, wifi) drops espnow and sdr; `wifitest` to `rfprobe` (phy, <!-- term-ok -->
   sdr) drops wifi and keeps phy; `rfprobe` to `wpan` keeps phy and sdr. The prefix rule also makes <!-- term-ok -->
   the SDR reload after Wi-Fi attaches or detaches, which it needs: an SDR that initialized without
   Wi-Fi holds the radio for good, one that initialized beside it claims per window. Per module,
   `multiapp_module_down()` runs first (below), then `ext_unload()`, then the area owner is cleared,
   and its entry leaves the table (the devices it defined are forgotten there:
   `multiapp_device_get_binding()` no longer finds them).
4. **The next app** loads as at boot (`multiapp_start()`): the missing modules, then the app, its
   constructors and `main()` in `app_thread`. The RTC request record names it, so `multiapp crash`
   and a crash loop see what died.

#### Destructors

`include/multiapp/ext.h` and `ext/wifi_prelude.h` turn registrations into constructors; each has its
destructor in the same macro, which `llext_teardown()` runs (the extension's `.fini_array`):

| Constructor | Destructor |
| --- | --- |
| `SHELL_CMD_REGISTER` root | `multiapp_shell_unregister()` |
| `SETTINGS_STATIC_HANDLER_DEFINE` | `settings_deregister()` (new in the fork) |
| `K_THREAD_DEFINE` | join for 100 ms, then abort |
| `NET_MGMT_REGISTER_EVENT_HANDLER` (wifi) | `net_mgmt_del_event_callback()` | <!-- term-ok -->
| `SYS_INIT`, slabs | none: no inverse, the module's down hook is it |

`tests/host/test_multiapp_unload.py` fails a constructor macro without a destructor or a
`no destructor:` reason.

#### What `multiapp_module_down()` does

Symmetric to `multiapp_module_up()`, exported by name. A nonzero return keeps the module loaded
(the request then reboots).

- **wifi** (`ext/wifi_glue.c`): `esp32_wifi_shutdown()` of the driver ([Zephyr changes](../multiapp-internals-chips-bugs.md#zephyr-changes)) <!-- term-ok -->
  disconnects, cancels the driver's work, takes the interface down, `esp_wifi_stop()` and waits for
  the stopped event, `esp_wifi_deinit()` (which deinitializes the supplicant, coexistence and ends
  the blob's tasks), removes the driver's `net_mgmt` callback and ends the event thread cleanly
  (sentinel, `k_thread_join()`; never aborted, it may hold net locks). Then a flush of the system
  work queue (the blob's task cleanup is a work item of the module), the hal's
  `esp_wifi_adapter_release_isrs()`, `multiapp_wifi_unbind()` (interface down, IPv4 addresses and
  gateway removed, the loader's idle device back, `NO_AUTO_START`), `esp_sdr_arb_wifi_detach()`. It
  prints what the private heap still holds (a leak) and any clock reference left.
- **sdr** (`ext/sdr_up.c`): `esp_sdr_release_radio()` stops a ring run (`esp_sdr_ring_stop()`, waits)
  and a snapshot, ends the DAC's player and filler threads (`esp_sdr_tx_dac_release()`: quit flag,
  semaphores, `k_thread_join()`), releases the arbiter's claim (standing or window: the PHY powers
  down unless Wi-Fi holds it) and clears the arbiter's hooks into the library (`set_ops(NULL)`,
  stop hook).
- **espnow** (`ext/espnow.c`): callbacks off, `esp_now_deinit()`, the receive queue and callback
  forgotten.
- **phy** (`ext/phy_down.c`): `esp_sdr_arb_shutdown()`: refuses (`-EBUSY`) if a client holds the PHY,
  else powers it down and drops the hooks. The PHY's PLL timer goes with the last `esp_phy_disable()`.
  It unloads only when no module of the next boot needs it; it reloads with the stored calibration.

#### Interrupts of the blob (hal fork)

The S3 adapter records what the blob installs: `set_intr_wrapper()` the (CPU, source, line) routes,
`set_isr_wrapper()` the line and the CPU that enabled it. `esp_wifi_adapter_release_isrs()` routes
every recorded source to the invalid line (6) on both CPUs, disables each line on the CPU that
enabled it (a thread pinned to the other CPU does it when that is not the caller's: the enable bits
are per CPU) and connects the spurious handler back. `clear_intr_wrapper()`, empty in the vendor's
adapter, does the same for one source. Wi-Fi is on CPU 0 in a multiapp boot (`ext/wifi.conf`), but
nothing here assumes it. The soak reads the matrix rows of the Wi-Fi sources (`0x600C2000 + 4 *
source` for core 0, `0x600C2800` for CPU 1) and the FROM_CPU rows, which must not change.

#### Memory and the heaps

- `module_heap`, `module_high_heap` and the bank-2 heap are `k_heap`s that llext's region heaps free
  into. The modules unload newest first so that the first-fit free list merges back; `multiapp info`
  prints, per heap, free, **largest free block**, used and peak (`heap NAME: free F largest L used U
  peak P`, found by trying allocations since a heap's statistics have no such number): module_heap,
  module_high_heap, bank2_heap in a `BANK2` boot, `psram_code`, `psram_data`, `kernel`. Fragmentation
  shows in `largest` first. It also prints `uptime` and the area's owner.
- The Wi-Fi heap is the area, one `k_heap` the module initializes at load: a leak is invisible after a
  reload, so module_down prints what is still allocated.
- Blob buffers in PSRAM come from the shared heap (`CONFIG_ESP_WIFI_HEAP_SPIRAM`) today, wrapped to
  the private heap in the Wi-Fi module; the soak's `psram_*` and kernel lines show if any leaks into
  the loader's.

#### The ESP32-S31, in place

The same code, with these differences (run on the CoreBoard in the hot-swap round, 2026-11-26, not again since the network host):

- **USB profiles.** `hello`, `capture` and `rfprobe` have no class of their own besides the drive
  (profile 0x4) and switch among themselves in place; `capture` ends through its `multiapp_app_stop()` (a flag looked
  at between two survey steps and a semaphore for the pause), as its `main()` never returns.
  `osmosdr` has the vendor class (profile 0x6): to and from it, a reboot.
- **`osmosdr`** (the S31 extension: `apps/osmosdr/src/hs/main.c`, `apps/osmosdr/src/usb_start.c`,
  `lib/esdr/src/esdr_cal.c` and `esdr_req.c`; the stop code is in `main.c`, in the multiapp build only, under
  `#if defined(MULTIAPP_NAME)`): `multiapp_app_stop()` sets a quit flag, ends a ring run
  (`stream_replan()`) and wakes `main()`, which leaves its loop. The library's ring interrupt is
  taken and freed per run, so no ISR or thread of the app is left. The flag is read after the
  generation (`multiapp_app_stop()` sets the flag first) and by the ring's sink, so that a stop
  landing between the two cannot be lost. Before `main()` returns it cancels the IN batches still
  queued and waits for their completions, which would otherwise reach the next app's handler. Its
  destructor, which the loader runs when nothing calls into the app any more, cancels the work items
  and every transfer the vendor class holds (the class stays in the loader, open on the host). A
  restarted app arms the OUT reads itself, as the host sends no new link event.
- **The vendor class forwarders** (`src/osmosdr.c`) keep the app's handlers (found by name) until
  it unloads: `app_cutoff()` makes `multiapp_app_fn()` return nothing (`loaded_info` cleared),
  clears the USB message hook, then `multiapp_osmosdr_drop()` forgets the handlers, waits for the
  USB thread to leave the ones it is in, and forgets again (a forwarder counts itself in before it
  reads the cache, so one that starts after the first forget finds nothing). `-EBUSY` after a
  second puts the app back as it was, loaded, and reboots; the same cutoff runs when an app's
  constructors fail. `tests/host/test_multiapp_forwarders.py` runs the forwarders on the host.
- **`sdr`** (the one radio module, `ext/sdr_up.c`): `esp_sdr_release_radio()` has an S31 version in
  `lib/esp_sdr/src/esp_sdr.c`. It ends a ring run that is still going, takes `esp_sdr_lock` with a
  one second timeout (a lock a dead thread holds is `-EBUSY`: the loop transmit and the paced streams must
  be stopped by the thread that started them), stops a DAC loop and a tone, marks the library not
  ready and undoes `radio_up()`: `phy_wifi_enable_set(0)`, `esp_phy_disable()` (the PHY's RF off),
  the loader's modem clock reference, the power domain (a no-op on this chip). There is no arbiter,
  and no thread or interrupt of the library outside a run. What it does not undo: the dump engine's
  forced clocks and the TCM clock force (`dump_regs()`), which a reload sets up again, and the ROM
  PHY's own state. The module unloads only if the next boot's list leaves it out (no app does
  today) or through `multiapp_module_unload("sdr")`; a reload runs the PHY's full calibration again.
- `multiapp info` has a `psram_ext` line (the one llext heap in PSRAM) where the S3 has
  `psram_code` and `psram_data`.

#### The per-extension API, and the kernel swap

`src/apps.h` exposes `multiapp_module_load(name)` (a module with the modules it `REQUIRES`, its
constructors, its devices and `multiapp_module_up()`) and `multiapp_module_unload(name)` (its down
hook, use count, destructors, thread sweep, shell roots, regions; `-EBUSY` while another extension
imports from it). They work on any module, not only the newest. The one-kernel swap for a DSP stage (a function pointer replaced in a running app, no reboot) is
built on this path: [Hot-swapping a stage](../multiapp-internals-swapping.md#hot-swapping-a-stage). A kernel is not a module (it has
no place in `multiapp_embedded[]`, no name the build knows), but it loads and unloads through
the same `ext_unload()` (use count, destructors, thread sweep, shell roots, regions).

#### The soak

`tmp/coex/t6soak.py` (scratch) drives the CDC-ACM shell: N cycles of `multiapp run wifitest`,
join, `multiapp run rfprobe`, `probe rx 1024`, the matrix and `multiapp info`. A reboot shows as
the uptime going down. It prints the cycles that passed, reboots and the drift of each heap's free
and largest block.

Run on the DevKitC (2026-11-24, 100 cycles; M; this is the home of these numbers, the switches of the other rounds are in the [measurements](../multiapp-internals-measurements.md) log): 100 of 100 passed, no reboot, every join on the first
try, about 6 s a cycle. Every heap (kernel, `module_heap`, the high region, PSRAM code and data)
ended at the same free and largest block it had after the first cycle. The MAC row sat on CPU 0
line 0 while Wi-Fi ran, and the Wi-Fi sources were parked after each unload. Switches into and out
of `coex` (a `BANK2` flip) also stay in place, the bank-2 heap is back to the same use, and a ring
right after the switch had its windows (91 % of the time, no failure).
