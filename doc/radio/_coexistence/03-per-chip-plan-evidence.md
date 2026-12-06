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

The build plan has eight steps. The bench, the arbiter, the shared `phy`, the `espnow` module and the in-place unload are done or built on the S3; the open items are listed in the plan. The C6 resident variant, the C5 and the S31 and P4 are open. Each step and its open items are in the [Coexistence plan](../../dev/coexistence-plan.md).
