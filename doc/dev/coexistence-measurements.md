# Coexistence measurements

<!-- nav-start -->
Previous: [Gain, filter and impairment bench](gain-measurements.md) · Up: [Reference](index.md) · Next: [Channelizer bench and design note](channelizer-measurements.md)
<!-- nav-end -->

Status: current. This log holds the dated bench runs behind [Coexistence](../radio/coexistence.md): the PHY power-down, link cost, ESP-NOW time slots, Wi-Fi under SDR time slots and the module soak. The summary comes first, then one entry per run. Grades are defined in the [Glossary](../glossary.md).

## Summary

| Result | Value | Grade | Entry |
|---|---|---|---|
| PHY off between wakes, modem sleep `MIN` | on 4.0 / 9.4 / 76.5 ms, off 25.9 / 92.9 / 98.5 ms (min / mean / max) | M | [T3](#when-the-blob-powers-the-phy-down-t3-2026-11-23) |
| Captures near 0 dBFS, Wi-Fi asleep or awake | 207 of 300 or 0 of 300 | M | [RF off](#what-the-rf-does-while-the-phy-is-off-2026-11-23) |
| Pings lost during 250 captures | 0 of 300, passive or forced | M | [T1 and T2](#what-captures-cost-a-wi-fi-link-t1-t2-2026-11-23) |
| ESP-NOW frames ACKed with a wake time slot | 397 of 500 (500 of 500 awake) | M | [T4](#esp-now-with-a-wake-time-slot-t4-2026-11-23) |
| SDR duty with Wi-Fi in modem sleep, no traffic | 88.4 % | M | [T5](#wi-fi-under-sdr-time-slots-t5-2026-11-24) |
| Pings lost under SDR time slots | 0 of 300 | M | [T5](#wi-fi-under-sdr-time-slots-t5-2026-11-24) |
| In-place module cycles with unchanged heaps | 100 | M | [T6](#in-place-module-soak-t6-2026-11-24) |

## Bench

ESP32-S3 DevKitC N16R8 as the device under test (DUT), a XIAO ESP32S3 as the ESP-NOW peer, an access point on channel 11 with beacon interval 100 TU and DTIM 1, DUT RSSI -55 to -62 dBm. The runs T1 to T4 were taken on 2026-11-23 with the former coexbench app. It was removed, and `coex cap`, `coex log` and the PHY event log were not ported to the multiapp `coex` extension (`apps/multiapp/ext/coex.c`). T5 and T6 ran on 2026-11-24 on the same bench.

## When the blob powers the PHY down, T3, 2026-11-23

The adapter's `esp_phy_enable()` and `esp_phy_disable()` are linker-wrapped and time-stamped.

| Power save | Period | On time min / mean / max | Off time min / mean / max |
|---|---|---|---|
| `MIN` modem, DTIM 1 | 102.4 ms | 4.0 / 9.4 / 76.5 ms | 25.9 / 92.9 / 98.5 ms |
| `MAX` modem, listen interval 3 | 307.2 ms | 4.0 / 6.8 / 17.4 ms | 287 / 300 / 303 ms |

- Every call comes from the `wifi` thread on CPU 0, in task context, never in an ISR.
- No channel call (`phy_change_channel`, `chip_v7_set_chan`, `set_chanfreq`) happens on wake. The arbiter has to restore the channel itself after an SDR time slot.
- The long on-time outliers (76.5 ms in `MIN`) are the rare cases where the station stays awake. The arbiter must not count on every time slot being long.

## What the RF does while the PHY is off, 2026-11-23

Passive captures at a random phase in `MIN` modem sleep:

| State | Captures near 0 dBFS (garbage) |
|---|---|
| Wi-Fi asleep (PHY off) | 207 of 300 |
| Awake (no power save) | 0 of 300 above -3 dBFS (max -3.5) |

So `esp_phy_disable()` really powers the RF down. An SDR time slot needs its own PHY enable, which the arbiter provides.

## What captures cost a Wi-Fi link, T1 T2, 2026-11-23

No power save. The host pings the DUT at 5 Hz for 60 s (300 pings). The DUT takes 250 captures of 4096 samples at 40 MS/s, one every 200 ms.

| Case | Lost | RTT avg / max | Capture power (median, p90, max) |
|---|---|---|---|
| Idle | 0 / 300 | 5.9 / 28.9 ms | none |
| Passive captures | 0 / 300 | 6.3 / 28.1 ms | -24.1, -16.6, -9.1 dBFS |
| Forced captures | 0 / 300 | 6.4 / 23.9 ms | -24.8, -17.8, -0.5 dBFS |

- Passive captures are live: they see the Wi-Fi traffic.
- At this duty, forcing did not break Wi-Fi. That does not show that it is safe at a higher duty or with TX in the time slot.
- The `AGC_FORCE_REG` index field is not a live AGC readout: it read 54 in every passive capture and 40 in every forced one.

## ESP-NOW with a wake time slot, T4, 2026-11-23

The XIAO sends 500 unicast frames of 100 bytes, one every 20 ms, to the DUT.

| DUT state | ACKed by the MAC | Received | Awake per ~103 ms |
|---|---|---|---|
| Awake | 500 / 500 | 500 | all |
| `MIN` modem, `esp_now_set_wake_window(10)`, wake interval 100 ms | 397 / 500 | 412 | 16.6 ms mean on, 89.8 ms mean off |

- Wake time slots work while the DUT is associated to the access point.
- Delivery is far above the roughly 15 % awake fraction. Hypothesis, not measured: the sender's MAC retries span the sleep gap.
- The time slot's on time ranged from 10.4 to 130 ms and the off time from 74.7 to 92.2 ms.

## Wi-Fi under SDR time slots, T5, 2026-11-24

The same bench as T1 to T4, station in `MIN` modem sleep, `coex sdr` taking snapshots at 2412 MHz in every time slot, so each handback has to put channel 11 back.

| Case | SDR duty | Time slots | Preemptions | Wi-Fi side |
|---|---|---|---|---|
| No traffic, 30 s | 88.4 % | 290 of 91.4 ms | 0 | period learned 102.404 ms, interval error -28 to +54 us |
| host pings at 5 Hz, 60 s | 49.8 % (first predictor) | 924 of 30.6 ms | 459, none timed out, wait max 3.6 ms | 0 of 300 lost before, during and after; RTT mean 77, 87 and 83 ms (modem sleep) |
| ESP-NOW 10 ms / 100 ms time slot, peer sends 500 at 20 ms | 83.3 % | 136 of 85.7 ms | 0 | 395 of 500 ACKed, 403 received; without the SDR 397 and 408 |

- After 924 time slots away on 2412 MHz the station was still associated on channel 11 at the same RSSI (-54 dBm). The restore (gain back to the AGC, filter codes, TX forcing off, `set_chanfreq()` to Wi-Fi's channel) is enough. The PHY power cycle option was not needed.
- Traffic wakes the station between beacons (frames to fetch, replies to send), so with pings the SDR's time slots are shorter and Wi-Fi preempts more. The backstop covered every case.
- **The spurious wake.** When the SDR gives the PHY up while Wi-Fi sleeps, the blob powers it up again about 330 us later for about 350 us. Whether the SDR's power calls set `phy_wifi_enable_set()` makes no difference. The first predictor took these as beacon wakes, so every other time slot was cut short by the real wake (the 49.8 % row). The predictor now learns only from wakes of at least `ESP_SDR_ARB_MIN_WAKE_US`, and the pairs are counted as short wakes.
- The restore's retune takes about 3.5 ms, so the release starts at the deadline and the PHY is Wi-Fi's again a little after it. A miss counts a release later than the predicted wake: none in any run above.

## Shared phy and the espnow module, 2026-11-24

Both ran on the DevKitC, the second with the XIAO.

- Shared `phy` on the S3: `wifitest` pinged 300 of 300, the coex ring duty was 87 % idle, and pings were 150 of 150 during windows.
- `espnow` module: coex had 408 of 500 ACKed, and `espnowtest` 300 of 300 each way.

## In-place module soak, T6, 2026-11-24

DevKitC, script `tmp/coex/t6soak.py`: 100 in-place cycles of `wifitest`, join, `rfprobe` and `probe rx 1024`, with no reboot. Every heap's free and largest block was unchanged from the first cycle to the last. The Wi-Fi sources were parked after each unload, and the FROM_CPU rows unchanged.

## Evidence behind the design

- The former coexbench app was the bench for these measurements. Its ported commands are in `apps/multiapp/ext/coex.c`.
- Other sources: `apps/multiapp/wifi.cmake`, `ext/phy.ver`, [multiapp internals](../apps/multiapp-internals.md).
- `lib/esp_sdr/src/esp_sdr.c` `radio_up()`, [Transceiver](../radio/transceiver.md) for the front-end forcing and the regi2c locking, [Tuning](../radio/tuning.md) for the retune time, [Snapshots](../samples/snapshots.md) for the 139 ms glitch.
- Blob symbol tables: libespnow imports and sizes. The blobs import 11 (C6), 14 (S3) and 18 (C5) libphy symbols directly. No blob imports a supplicant symbol. libcoexist has `coex_schm_*`.
- C6 `libnet80211` `wifi_rf_phy_disable()` calls the PHY off through `g_osi_funcs_p`, and `libpp` `pm.o` calls enable and disable on sleep and wake.
- The hal fork's `esp_phy_enable/disable` use per-modem bit flags, not counts (`phy_init.c`, `phy_common.c`). Wi-Fi's disable powers the RF down under an SDR that called enable too, which is why the arbiter counts the clients itself.

## Further reading

Use [Coexistence](../radio/coexistence.md) for the design these runs support, and [Tuning bench](tuning-measurements.md) for the retune time.

<!-- nav-start -->
Previous: [Gain, filter and impairment bench](gain-measurements.md) · Up: [Reference](index.md) · Next: [Channelizer bench and design note](channelizer-measurements.md)
<!-- nav-end -->
