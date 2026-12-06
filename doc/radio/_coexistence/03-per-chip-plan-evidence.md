## Per chip

| Chip | A: concurrent | B: time-shared | C: swap | Recommendation |
|---|---|---|---|---|
| ESP32-S3 | Plausible, Wi-Fi on CPU 1 | Yes, built | Yes | Main target. Build B here first. |
| ESP32-C5 | Already co-resident: the SDR needs the started driver | Yes, same arbiter | Yes | Zero: stay resident, add arbiter and ESP-NOW. |
| ESP32-C6 | Paced and trig only | Paced and trig only | Gapless: the only way | Resident Wi-Fi, heap over the gapless ring, so it exists only while gapless is off. |
| ESP32-S31 | Unknown, no driver | Same design once a driver exists | Yes | Missing piece: blobs and driver glue. |
| ESP32-P4 | n/a | n/a | n/a | No radio. Its Wi-Fi comes from the C6. |

Runtime loading (llext) per chip:

- **ESP32-S3:** yes. Multiapp loads the PHY, SDR, 802.15.4 and Wi-Fi modules.
- **ESP32-C5:** the chip supports PSRAM and Zephyr's `esp32c5_devkitc` has 4 MB. The C5-Zero has none.
- **ESP32-C6:** 512 KB HP SRAM and no PSRAM, so RAM for code is the limit.
- **ESP32-S31:** yes, RISC-V `ld -r` modules in PSRAM, already used by multiapp.
- **ESP32-P4:** 768 KB HP SRAM and PSRAM, SMP. It could run multiapp by the S31 recipe.

:::{dropdown} Per chip notes
- **S3:** mode A is plausible for snapshots and the 16 MS/s ring on the Wi-Fi channel, with Wi-Fi on CPU 1. Mode B runs through the arbiter in `esp_adapter.c`, with the station in modem sleep or ESP-NOW time slots.
- **C5:** modes A and B share one LO.
- **C6:** modes A and B work for paced and trig, not for gapless. Gapless needs the swap.
- **C5-Zero:** keep the stacks resident and add the arbiter and ESP-NOW (+11 KB). A board with PSRAM could take the S31 recipe.
- **C6:** the MCUboot image switch stays the heavy fallback.
- **S31 Wi-Fi:** the hal has `components/esp_wifi/esp32s31/esp_adapter.c`, but its blobs directory holds only libphy. It has no net80211, pp or coexist. The Zephyr Wi-Fi driver does not list the S31. Split `phy` from `sdr` first.
- **P4 with a C6:** the P4 takes Wi-Fi from the C6 through esp_hosted, and our C6 SDR image replaces that image (`apps/c6_bootstrap`). Coexistence there means a C6 image that carries both on the SDIO link. The SDR stream takes one channel and 802.3 frames another.
:::

## Plan

| Step | Status | What it covers |
|---|---|---|
| 1. Bench | Done on the S3 | When the blob powers the PHY down, what captures cost a Wi-Fi link, ESP-NOW wake time slots. Open: the PHY-down run at DTIM 3 in `MIN` modem, and on a second access point. |
| 2. Arbiter in the host | Built | Client counting, restore, claim API, time slots. Open: UDP rate test, spurious wake. |
| 3. Shared `phy` on the S3 | Done | `wifi` requires `phy`, and the `coex` app is the bench. |
| 4. `espnow` module | Done | A Zephyr-side API and shell. Not done: the `wifi_core` and `wifi_net` split. |
| 5. Driver deinit and llext unload | Done on the S3 | In-place switching. Open: a private arena for the blobs' PSRAM. |
| 6. C6 resident variant | Open | Deinit before gapless. Measure gapless and the rejoin time. |
| 7. C5 | Open | Arbiter and ESP-NOW in the resident build. |
| 8. S31 and P4 | Open | After the S31 has Wi-Fi blobs and driver glue. |

:::{dropdown} Plan steps in detail
2. **Arbiter in the host:** client counting over `esp_phy_enable/disable`. It restores channel, offset, the 0x67 codes, AGC and front-end forcing. It has an SDR claim and preempt API, and scheduled time slots with the `_phy_enable` backstop. <!-- hex-ok -->
3. **Shared `phy`:** `wifi` has no libphy, and `phy.ver` is widened. The arbiter is in `phy`. PLL tracking is filtered to Wi-Fi's own holds. `module_heap` is 35840 bytes, which `wifi` and `phy` fill, and `sdr` loads into bank 2 (see "RAM pressure on the S3" above). The `coex` app runs ring windows only.
4. **`espnow` module:** it holds `espnow.o` of libespnow, a Zephyr-side API and the `espnow` shell, in PSRAM. `manatick.o` stays in `wifi` because net80211 reads it. `coex` requires it, and `espnowtest` boots ESP-NOW without an access point.
5. **Driver deinit and unload:**
   - The driver gains `esp32_wifi_shutdown()`: disconnect, stop, `esp_wifi_deinit()`, event thread ended, callback removed. `wifi`'s `multiapp_module_down()` calls it, then the hal's interrupt release, `multiapp_wifi_unbind()` and `esp_sdr_arb_wifi_detach()`.
   - `sdr` stops its ring and DAC threads and releases the arbiter (`esp_sdr_release_radio()`). `espnow` calls `esp_now_deinit()`. `phy` shuts the arbiter down and unloads only with no client left.
   - `multiapp run` switches apps in place when the USB profile matches and no console app is involved. It unloads the modules the next boot's list does not share (as a stack: the first difference and everything after it). Otherwise it reboots.
   - Not done: the blobs' PSRAM buffers are not in a private arena. A leak there shows in `multiapp info` as `psram_*` or `kernel` shrinking, and the soak is the check.
6. **C6 resident variant:** Wi-Fi heap over the gapless region, deinit before gapless.
:::
