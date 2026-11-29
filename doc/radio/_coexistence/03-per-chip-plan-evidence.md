## Per chip

| Chip | Concurrent (A) | Time-shared (B) | Swap (C) | llext | Recommendation |
|---|---|---|---|---|---|
| ESP32-S3 | Plausible for snapshots and the 16 MS/s ring on the Wi-Fi channel; Wi-Fi on CPU 1 | Yes: arbiter in `esp_adapter.c`; STA modem sleep or ESP-NOW time slots | Yes | Yes; multiapp loads `phy`, `sdr`, `ieee154` and `wifi` | Main target. Build B here first. |
| ESP32-C5 | Already co-resident: the SDR needs the started driver | Yes, same arbiter; one LO | Yes | The chip supports PSRAM (`psram0` in `esp32c5_common.dtsi`; Zephyr's `esp32c5_devkitc` has 4 MB). The C5-Zero (C5HF4) has none. | Zero: keep resident, add the arbiter and ESP-NOW (+11 KB). A board with PSRAM could take the S31 recipe. |
| ESP32-C6 | Paced and trig: yes. Gapless: no. | Paced and trig: yes. Gapless: no. | Gapless: the only option | 512 KB HP SRAM, no PSRAM: RAM for code is the limit | Resident Wi-Fi, heap over the gapless ring region so it exists only while gapless is off. MCUboot image switch stays the heavy fallback. |
| ESP32-S31 | Unknown: no Zephyr Wi-Fi driver | Same design once a driver exists | Yes | Yes, RISC-V `ld -r` modules in PSRAM, already used by multiapp | The missing piece is blobs plus driver glue, not llext (below). Split `phy` from `sdr` first. |
| ESP32-P4 | n/a | n/a | n/a | 768 KB HP SRAM and PSRAM, SMP; could run multiapp by the S31 recipe | No radio. Its Wi-Fi comes from the C6. |

- **S31 Wi-Fi:** the hal has `components/esp_wifi/esp32s31/esp_adapter.c`, but its blobs directory
  holds only libphy (no net80211, pp or coexist), and the Zephyr Wi-Fi driver does not list the
  S31.
- **P4 with a C6:** the P4 takes Wi-Fi from the C6 through esp_hosted, and our C6 SDR image replaces
  that image (`apps/c6_bootstrap`). Coexistence there means a C6 image that carries both on the
  SDIO link: the SDR stream on one channel, 802.3 frames on another.

## Plan

1. **Bench** (done for T3, T1 and T2, T4 on the S3, see above). Open: T3 at DTIM 3 in `MIN` modem,
   and the same on a second access point.
2. **Arbiter in the host** (built, standalone S3: mode B above): client counting over
   `esp_phy_enable/disable`; restore of channel, offset, 0x67 codes, AGC and front-end forcing; an
   SDR claim and preempt API; scheduled time slots with the `_phy_enable` backstop. T5 done: Wi-Fi
   unharmed, 88 % to the SDR with no traffic. Open: a UDP rate test, and the cause of the spurious
   wake after a release.
3. **Shared `phy` on the S3** (done, run on the DevKitC 2026-11-24: `wifitest` pings 300 of 300, coex ring duty 87 % idle, pings 150 of 150 during windows): `wifi` has no libphy and requires
   `phy`; `phy.ver` is widened; the arbiter is in `phy`; PLL tracking is filtered to Wi-Fi's own
   holds; `module_heap` is 35840 bytes. `wifi` and `phy` fill it, `sdr` loads into bank 2
   ([RAM pressure](#ram-pressure-on-the-s3)). The `coex` app is the bench (ring windows only).
4. **`espnow` module** (done, run on the DevKitC and the XIAO 2026-11-24: coex 408 of 500 ACKed, `espnowtest` 300 of 300 each way): `espnow.o` of libespnow, a Zephyr-side API
   and the `espnow` shell, in PSRAM; `manatick.o` stays in `wifi` because net80211 reads it. `coex`
   requires it, and `espnowtest` boots ESP-NOW without an access point. Not done: the split of
   `wifi_core` and `wifi_net`.
5. **Driver deinit and llext unload** (done on the S3, `tmp/coex/t6soak.py`):
   - the driver gains `esp32_wifi_shutdown()` (disconnect, stop, `esp_wifi_deinit()`, event thread
     ended, callback removed), which `wifi`'s `multiapp_module_down()` calls, then the hal's interrupt
     release, `multiapp_wifi_unbind()` and `esp_sdr_arb_wifi_detach()`;
   - `sdr` stops its ring and DAC threads and releases the arbiter (`esp_sdr_release_radio()`), `espnow`
     calls `esp_now_deinit()`, `phy` shuts the arbiter down and unloads only with no client left;
   - `multiapp run` switches apps in place when the USB profile matches and no console app is involved,
     unloading the modules the next boot's list does not share (as a stack: the first difference and
     everything after it), else reboots;
   - not done, so a reboot: the blobs' PSRAM buffers are not in a private arena (a leak there shows in
     `multiapp info` as `psram_*` or `kernel` shrinking), and the soak is the check.
   - T6 passed (DevKitC, 2026-11-24): 100 in-place cycles of `wifitest`, join, `rfprobe`,
     `probe rx 1024`, no reboot, every heap's free and largest block unchanged from the first cycle
     to the last, the Wi-Fi sources parked after each unload, the FROM_CPU rows unchanged.
6. **C6 resident variant:** Wi-Fi heap over the gapless region, deinit before gapless; measure
   gapless after deinit and the rejoin time.
7. **C5:** add the arbiter and ESP-NOW to the resident build.
8. **S31 and P4:** after the S31 has Wi-Fi blobs and driver glue.

## Evidence

- the former coexbench app (the bench for these measurements; its ported commands are in
  `apps/multiapp/ext/coex.c`), `apps/multiapp/wifi.cmake`, `ext/phy.ver`,
  [multiapp internals](../../apps/multiapp-internals.md).
- `lib/esp_sdr/src/esp_sdr.c` `radio_up()`, [Transceiver](../transceiver.md) (front-end forcing,
  regi2c locking), [Tuning](../tuning.md) (retune time), [Snapshots](../../samples/snapshots.md) (the 139 ms
  glitch).
- Blob symbol tables: libespnow imports and sizes; the blobs import 11 (C6), 14 (S3) and 18 (C5)
  libphy symbols directly; no supplicant imports; libcoexist `coex_schm_*`.
- C6 `libnet80211` `wifi_rf_phy_disable()` calls the PHY off through `g_osi_funcs_p`; `libpp`
  `pm.o` calls enable and disable on sleep and wake.
- The hal fork's `esp_phy_enable/disable` use per-modem bit flags, not counts (`phy_init.c`,
  `phy_common.c`): Wi-Fi's disable powers the RF down under an SDR that called enable too, which
  is why the arbiter counts the clients itself.
