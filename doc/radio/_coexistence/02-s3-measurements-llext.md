## Results on the S3

The runs used a Wi-Fi station or ESP-NOW peer next to the SDR. The [coexistence log](../../dev/coexistence-measurements.md) holds the setup and every run. Grades are those of the [Glossary](../../glossary.md): {term}`measured` (M).

| Question | Result | Grade | Log |
|---|---|---|---|
| Does `esp_phy_disable()` power the RF down? | Yes: with the PHY off, 207 of 300 captures read near 0 dBFS (a dead receiver), awake 0 of 300 | M | [RF off](../../dev/coexistence-measurements.md#what-the-rf-does-while-the-phy-is-off-2026-11-23) |
| Do captures cost a Wi-Fi link? | No: 0 of 300 pings lost with passive or forced captures | M | [Captures next to a Wi-Fi link](../../dev/coexistence-measurements.md#what-captures-cost-a-wi-fi-link-t1-t2-2026-11-23) |
| Do ESP-NOW wake time slots work? | Yes: 397 of 500 frames ACKed (500 of 500 awake) | M | [ESP-NOW wake time slot](../../dev/coexistence-measurements.md#esp-now-with-a-wake-time-slot-t4-2026-11-23) |
| How much radio time can the SDR take? | 88.4 % with no traffic, Wi-Fi unharmed | M | [Wi-Fi under SDR time slots](../../dev/coexistence-measurements.md#wi-fi-under-sdr-time-slots-t5-2026-11-24) |
| Does Wi-Fi survive SDR time slots with traffic? | Yes: 0 of 300 pings lost, 459 preemptions, none timed out | M | [Wi-Fi under SDR time slots](../../dev/coexistence-measurements.md#wi-fi-under-sdr-time-slots-t5-2026-11-24) |
| Does unloading modules in place leak? | No: 100 cycles with every heap unchanged | M | [In-place module soak](../../dev/coexistence-measurements.md#in-place-module-soak-t6-2026-11-24) |

Three findings shape the design:

- With the PHY powered down the receiver sees garbage, so an SDR time slot needs its own PHY enable. The arbiter provides it.
- The blob's wake is periodic and runs in task context, and a running S3 ring masks the MAC interrupt. So the arbiter schedules SDR time slots that end a margin before the predicted wake (mode B). The PHY enable call is the backstop: it preempts the SDR if the prediction was wrong.
- At the duty of the capture runs forcing did not break Wi-Fi. That does not show that it is safe at a higher duty or with TX in the time slot.

## Runtime loading (llext)

Zephyr loads relocatable extensions (llext) at run time. The multiapp image uses them to swap the radio stacks. Whether a chip can do it depends on PSRAM, not on the loader.

- The llext loader is not Xtensa-only. Relocatable-object extensions are generic in Zephyr, and they already run on the S31 in this tree ([multiapp internals](../../apps/multiapp-internals.md), S31 section).
- Only `LLEXT_EXEC_ALIAS` is Xtensa-only. It is the S3's PSRAM instruction alias.
- Without PSRAM the limit is RAM for code, not the loader. The radio stacks stay resident on the C6 and on the C5-Zero.
- Executing extensions in place from flash would need a new loader built on the hal's `esp_mmu_map()` plus llext's pre-located mode or `LLEXT_RODATA_NO_RELOC`. None exists.

:::{dropdown} Module graph
The modules and what each requires:

```
host:    kernel, net stack, net_if stub, loader, esp_timer, regi2c lock, IRQ reservation,
         cal store
phy      libphy + librftest + HAL glue + ARBITER (esp_sdr_arb.c); exports = SDR set + Wi-Fi blob
         set + arbiter API (built)
 |-- sdr        lib/esp_sdr                          REQUIRES phy
 |    `-- ieee154  lib/ieee802154                    REQUIRES sdr
 `-- wifi       pp, net80211, core, manatick.o, esp_adapter.c, wifi_init.c, Zephyr esp_wifi_drv.c,
      |         supplicant (as built: not split into wifi_core and wifi_net)       REQUIRES phy
      `-- espnow    espnow.o + API (include/esp_sdr/espnow.h) + shell, PSRAM only    REQUIRES wifi
```

- The phy, wifi and espnow split must stay portable to the RISC-V `ld -r` recipe, not S3-only. <!-- term-ok -->
- Splitting `wifi_core` from the supplicant is optional but cheap to try. No blob imports a supplicant symbol at link time, because it registers through `esp_wifi_register_wpa_cb_internal()`. An ESP-NOW-only boot then skips most of the 540 KB.
- Dropping libphy from the `wifi` module needed `phy.ver` to export the blobs' set (`phy_change_channel`, `noise_check_loop`, `register_chipv7_phy_init_param` and more). That is done. `--gc-sections` then keeps more of libphy in `phy`.
- On the S31 the `sdr` module holds the `--wrap` wrappers for two ROM PHY calls. They must move into the `phy` module.
:::

:::{dropdown} What an unload needs
Zephyr has `llext_unload()`, and multiapp calls it (see [Unloading](../../apps/multiapp-internals-mechanism.md#unloading)). The list is what the unload had to cover.

1. **Quiesce through the API:** `esp_now_deinit()`, `esp_wifi_stop()`, `esp_wifi_deinit()` (the driver must gain this call), `esp_supplicant_deinit()`. For the SDR: stop ring and engine, then release the arbiter claim.
2. **Zephyr objects the module created:** threads, `k_timer`, work items, `net_mgmt` callbacks, its `DEVICES` entries, the `net_if` takeover and proxy shell roots.
3. **Host pointers into the module:** ISRs (`esp_intr_free`), esp_timer callbacks, arbiter hooks and PHY or coexistence callbacks. An entry left behind jumps into freed PSRAM.
4. **Memory:** the Wi-Fi heap is private (`--wrap` of `k_malloc`, `ext/wifi_glue.c`), so unload drops it whole. Its PSRAM buffers come from the shared heap today and need a private arena.
5. **Reload is a bonus.** A fresh load gives fresh blob `.data` and `.bss`, which is cleaner than ESP-IDF's in-place re-init.
6. **`phy`** unloads only with no client left. Reloading recalibrates, so use the stored calibration.
:::

:::{dropdown} RAM pressure on the S3
A Wi-Fi boot held 29532 of the 31640 bytes of `module_heap`. In the shared-`phy` build `wifi` shrank by the private PHY (7 KB of IRAM code, data and bss). `phy` grew by the arbiter and the blobs' extra set, so a boot with `wifi` and `phy` needs about 33.4 KB.

With `sdr` as well (the `coex` app) the sum of internal code, data and bss is about 43.0 KB. That sum leaves out `sdr`'s high-region bss. The parts are `wifi` 22.7, `phy` 10.7 and `sdr` 9.6 KB, against the 35.8 KB `module_heap` has now. The gap below bank 0 does not allow more: the XIAO's was about 1.2 KB at 38.4 KB of heap.

`coex` therefore takes SRAM bank 2 as a second module heap (`BANK2`). The `sdr` module does not fit `module_heap` and loads into the bank. The SDR's rings in that boot run on banks 0 and 1 only (`spare_bank_app`, unit 2048 samples), with no snapshots. See [multiapp internals](../../apps/multiapp-internals.md), "Bank 2 as a module heap".

`osmosdr` and Wi-Fi both want the "area" (24064 of 24128 bytes taken by `osmosdr` and `micropython`). Together they need the driver's heap in PSRAM or a bigger area.
:::
