# Coexistence plan

<!-- nav-start -->
Previous: [S31 PHY-less Ethernet links](s31-link.md) · Up: [Reference](index.md) · Next: [ZigBit reference](zigbit.md)
<!-- nav-end -->

Status: steps 1 to 5 are done or built on the ESP32-S3, steps 6 to 8 are open. This page holds the eight steps that bring SDR time slots, Wi-Fi and ESP-NOW to each chip, and the detail of steps 2 to 6. Read it to see what is left. The design is in [Coexistence](../radio/coexistence.md).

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

## Steps in detail

2. **Arbiter in the host:** client counting over `esp_phy_enable/disable`. It restores channel, offset, the 0x67 codes, AGC and front-end forcing. It has an SDR claim and preempt API, and scheduled time slots with the `_phy_enable` backstop. <!-- hex-ok -->
3. **Shared `phy`:** `wifi` has no libphy, and `phy.ver` is widened. The arbiter is in `phy`. PLL tracking is filtered to Wi-Fi's own holds. `module_heap` is 35840 bytes, which `wifi` and `phy` fill, and `sdr` loads into bank 2 (see the "RAM pressure on the S3" block under [Runtime loading](../radio/coexistence.md#runtime-loading-llext)). The `coex` app runs ring windows only.
4. **`espnow` module:** it holds `espnow.o` of libespnow, a Zephyr-side API and the `espnow` shell, in PSRAM. `manatick.o` stays in `wifi` because net80211 reads it. `coex` requires it, and `espnowtest` boots ESP-NOW without an access point.
5. **Driver deinit and unload:**
   - The driver gains `esp32_wifi_shutdown()`: disconnect, stop, `esp_wifi_deinit()`, event thread ended, callback removed. `wifi`'s `multiapp_module_down()` calls it, then the hal's interrupt release, `multiapp_wifi_unbind()` and `esp_sdr_arb_wifi_detach()`.
   - `sdr` stops its ring and DAC threads and releases the arbiter (`esp_sdr_release_radio()`). `espnow` calls `esp_now_deinit()`. `phy` shuts the arbiter down and unloads only with no client left.
   - `multiapp run` switches apps in place when the USB profile matches and no console app is involved. It unloads the modules the next boot's list does not share (as a stack: the first difference and everything after it). Otherwise it reboots.
   - Not done: the blobs' PSRAM buffers are not in a private arena. A leak there shows in `multiapp info` as `psram_*` or `kernel` shrinking, and the soak is the check.
6. **C6 resident variant:** Wi-Fi heap over the gapless region, deinit before gapless.

## Further reading

Use [Coexistence](../radio/coexistence.md) for the design, and [Coexistence measurements](coexistence-measurements.md) for the bench runs behind steps 1 to 5.

<!-- nav-start -->
Previous: [S31 PHY-less Ethernet links](s31-link.md) · Up: [Reference](index.md) · Next: [ZigBit reference](zigbit.md)
<!-- nav-end -->
