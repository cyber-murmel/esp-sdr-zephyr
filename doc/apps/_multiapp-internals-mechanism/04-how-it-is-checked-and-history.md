## How it is checked

### The soak

`tmp/coex/t6soak.py` (scratch) drives the CDC-ACM shell: N cycles of `multiapp run wifitest`,
join, `multiapp run rfprobe`, `probe rx 1024`, the matrix and `multiapp info`. A reboot shows as
the uptime going down. It prints the cycles that passed, reboots and the drift of each heap's free
and largest block.

On the DevKitC, 100 of 100 cycles passed with no reboot, and every heap ended at the free and
largest block it had after the first cycle (M). The setup, the date and the figures are in the
[unload soak entry](../multiapp-internals-modules-measurements.md#unload-soak-on-the-devkitc-2026-11-24)
of the measurements log.

### Host tests

These run without a board:

- `tests/host/test_exports.py`: the export lists and the area-owner check.
- `tests/host/test_multiapp_drive.py`: the FIFO arithmetic of the USB profiles.
- `tests/host/test_multiapp_unload.py`: a constructor macro without a destructor fails.
- `tests/host/test_multiapp_forwarders.py`: the osmosdr forwarders.

## History

### Bug story: `coex` worker stack in the area

- **Problem:** `ESP_SDR_STACK_DEFINE()` follows `ESP_SDR_PLACE_STACK`, the high region on the S3,
  which in an extension is `ESP_SDR_HIGH_STACK_DEFINE()`: a loader object in the area at offset 0.
- **Symptom:** `coex`'s worker stack (3 KB, painted 0xaa when the thread started) overlaid the
  Wi-Fi module's heap.
- **Fix:** the stack is pinned to PSRAM (`place.h`). `wifitest` has no such object.
- **Check:** the area-owner check in [The area](../multiapp-internals-mechanism.md#the-area) fails the build for such an object in an extension that
  does not own the area.

### The ESP32-S31 USB FIFO table

The S31's `g-tx-fifo-size` was `<16 128 400 16 16 16 16>`, which left MSC no bulk endpoint next to
the stream. The current table is under [USB profiles](#usb-profiles).
