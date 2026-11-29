## Measurements on the S3

Bench: ESP32-S3 DevKitC N16R8 as the device under test (DUT), a XIAO ESP32S3 as the ESP-NOW peer,
an access point on channel 11 with beacon interval 100 TU and DTIM 1, DUT RSSI -55 to -62 dBm.
The measurements were taken with the former coexbench app (removed; `coex cap`, `coex log` and the
PHY event log were not ported to the multiapp `coex` extension) (2026-11-23).

### When the blob powers the PHY down (T3)

The adapter's `esp_phy_enable()` and `esp_phy_disable()` are linker-wrapped and time-stamped.

| Power save | Period | On time min / mean / max | Off time min / mean / max |
|---|---|---|---|
| `MIN` modem, DTIM 1 | 102.4 ms | 4.0 / 9.4 / 76.5 ms | 25.9 / 92.9 / 98.5 ms |
| `MAX` modem, listen interval 3 | 307.2 ms | 4.0 / 6.8 / 17.4 ms | 287 / 300 / 303 ms |

- Every call comes from the `wifi` thread on CPU 0, in task context, never in an ISR.
- No channel call (`phy_change_channel`, `chip_v7_set_chan`, `set_chanfreq`) happens on wake. The
  arbiter has to restore the channel itself after an SDR time slot.
- The long on-time outliers (76.5 ms in `MIN`) are the rare cases where the station stays awake.
  The arbiter must not count on every time slot being long.

### What the RF does while the PHY is off

Passive captures at a random phase in `MIN` modem sleep:

| State | Captures near 0 dBFS (garbage) |
|---|---|
| Wi-Fi asleep (PHY off) | 207 of 300 |
| Awake (no power save) | 0 of 300 above -3 dBFS (max -3.5) |

So `esp_phy_disable()` really powers the RF down. An SDR time slot needs its own PHY enable, which
the arbiter provides.

### What captures cost a Wi-Fi link (T1, T2)

No power save. The host pings the DUT at 5 Hz for 60 s (300 pings). The DUT takes 250 captures of
4096 samples at 40 MS/s, one every 200 ms.

| Case | Lost | RTT avg / max | Capture power (median, p90, max) |
|---|---|---|---|
| Idle | 0 / 300 | 5.9 / 28.9 ms | none |
| Passive captures | 0 / 300 | 6.3 / 28.1 ms | -24.1, -16.6, -9.1 dBFS |
| Forced captures | 0 / 300 | 6.4 / 23.9 ms | -24.8, -17.8, -0.5 dBFS |

- Passive captures are live: they see the Wi-Fi traffic.
- At this duty, forcing did not break Wi-Fi. That does not show that it is safe at a higher duty
  or with TX in the time slot.
- The `AGC_FORCE_REG` index field is not a live AGC readout: it read 54 in every passive capture
  and 40 in every forced one.

### ESP-NOW with a wake time slot (T4)

The XIAO sends 500 unicast frames of 100 bytes, one every 20 ms, to the DUT.

| DUT state | ACKed by the MAC | Received | Awake per ~103 ms |
|---|---|---|---|
| Awake | 500 / 500 | 500 | all |
| `MIN` modem, `esp_now_set_wake_window(10)`, wake interval 100 ms | 397 / 500 | 412 | 16.6 ms mean on, 89.8 ms mean off |

- Wake time slots work while the DUT is associated to the access point.
- Delivery is far above the roughly 15 % awake fraction. Hypothesis, not measured: the sender's
  MAC retries span the sleep gap.
- The time slot's on time ranged from 10.4 to 130 ms and the off time from 74.7 to 92.2 ms.

### Consequence for the arbiter

A running S3 ring masks the MAC interrupt, and the wake is periodic and in task context. So the
arbiter does not wait for a wake to preempt. It schedules SDR time slots that end a margin before the
predicted wake (mode B above). The `_phy_enable` call is the backstop: it preempts the SDR if the
prediction was wrong.

## llext: what stays resident, what loads

### The loader per chip

- The llext loader is not Xtensa-only. Relocatable-object extensions are generic in Zephyr
  (`subsys/llext/Kconfig` defaults `LLEXT_TYPE_ELF_RELOCATABLE` on RISC-V, with
  `arch/riscv/core/elf.c`) and already run on the S31 in this tree
  ([multiapp internals](../../apps/multiapp-internals.md), S31 section).
- Only `LLEXT_EXEC_ALIAS` is Xtensa-only. It is the S3's PSRAM instruction alias.
- Without PSRAM the limit is RAM for code, not the loader. Executing extensions in place from
  flash would need a new loader built on the hal's `esp_mmu_map()` plus llext's pre-located mode
  or `LLEXT_RODATA_NO_RELOC`. None exists, so the radio stacks stay resident on the C6 and on the
  C5-Zero.

### Module graph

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
- Splitting `wifi_core` from the supplicant is optional but cheap to try. No blob imports a
  supplicant symbol at link time: it registers through `esp_wifi_register_wpa_cb_internal()`. An
  ESP-NOW-only boot then skips most of the 540 KB.
- Dropping libphy from the `wifi` module needed `phy.ver` to export the blobs' set
  (`phy_change_channel`, `noise_check_loop`, `register_chipv7_phy_init_param` and more): done,
  step 3 (below). `--gc-sections` then keeps more of libphy in `phy`.
- On the S31 the `sdr` module holds the `--wrap` wrappers for two ROM PHY calls. They must move
  into the `phy` module.

### What unload needs

Zephyr has `llext_unload()`. multiapp calls it since step 5 (as built, below; the list is what it had
to cover, the build is [Unloading](../../apps/multiapp-internals-mechanism.md#unloading)).

1. **Quiesce through the API:** `esp_now_deinit()`, `esp_wifi_stop()`, `esp_wifi_deinit()` (the
   driver must gain this call), `esp_supplicant_deinit()`. For the SDR: stop ring and engine,
   then release the arbiter claim.
2. **Zephyr objects the module created:** threads, `k_timer`, work items, `net_mgmt` callbacks,
   its `DEVICES` entries, the `net_if` takeover and proxy shell roots.
3. **Host pointers into the module:** ISRs (`esp_intr_free`), esp_timer callbacks, arbiter hooks
   and PHY or coexistence callbacks. An entry left behind jumps into freed PSRAM.
4. **Memory:** the Wi-Fi heap is private (`--wrap` of `k_malloc`, `ext/wifi_glue.c`), so unload
   drops it whole. Its PSRAM buffers come from the shared heap today and need a private arena.
5. **Reload is a bonus.** A fresh load gives fresh blob `.data` and `.bss`, which is cleaner than
   ESP-IDF's in-place re-init.
6. **`phy`** unloads only with no client left. Reloading recalibrates; use the stored calibration.

### RAM pressure on the S3

A Wi-Fi boot held 29532 of the 31640 bytes of `module_heap`. As built (step 3), `wifi` shrank by
the private PHY (7 KB of IRAM code, data and bss) and `phy` grew by the arbiter and the blobs' extra
set, so a boot with `wifi` and `phy` needs about 33.4 KB. With `sdr` as well (the `coex` app) the sum
of internal code, data and bss (everything but `sdr`'s high-region bss) is about 43.0 KB: `wifi` 22.7,
`phy` 10.7, `sdr` 9.6, against the 35.8 KB `module_heap` has now. The gap below bank 0 does not
allow more (the XIAO's was about 1.2 KB at 38.4 KB of heap). `coex` therefore takes SRAM bank 2
as a second module heap (`BANK2`): `sdr` does not fit `module_heap` and loads into the bank, and the
SDR's rings in that boot run on banks 0 and 1 only (`spare_bank_app`, unit 2048 samples), with no
snapshots. See [multiapp internals](../../apps/multiapp-internals.md), "Bank 2 as a module heap".
`osmosdr` and Wi-Fi both want the "area" (24064 of 24128 bytes taken by `osmosdr` and
`micropython`), so the two together need the driver's heap in PSRAM or a bigger area.
