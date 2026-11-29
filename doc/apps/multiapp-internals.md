# multiapp internals

<!-- nav-start -->
Previous: [Adding an app](multiapp/adding-an-app.md) · Up: [Applications](index.md) · Next: [multiapp internals: constraints and mechanism](multiapp-internals-mechanism.md)
<!-- nav-end -->

The design and measurement log of [multiapp](../../apps/multiapp/README.rst), one firmware that
runs the others. Its README has the usage: building and flashing, the shell commands, adding an
app, the S31 board. This page follows it in [Applications](index.md).

Status:

- All six apps (`capture`, `rfprobe`, `wpan`, `stream`, `osmosdr`, `link`) run as llext extensions
  from PSRAM, built from their unchanged sources, one app per boot, on the image of
  `apps/multiapp/` ("the host").
- The radio is extensions as well: the PHY, `lib/esp_sdr` and `lib/ieee802154` are modules a boot
  loads only if its app needs them ([The radio as modules](multiapp-internals-mechanism.md#the-radio-as-modules)).
- So is the stock Wi-Fi driver, which the small `wifitest` app uses
  ([The stock Wi-Fi driver as a module](multiapp-internals-swapping.md#the-stock-wi-fi-driver-as-a-module)).
- MicroPython is an app too: on the XIAO with its display, LVGL, knob, SD card and two USB drives,
  on the Communicator with its display and keyboard, on boards without a display headless
  ([MicroPython as an app](multiapp-internals-micropython.md#micropython-as-an-app)).
- The host loads each one from its `<name>.llext` file on a FAT volume in flash, which the PC sees
  as a USB drive in boots without an app; built-in copies are the fallback
  ([Apps as files](multiapp-internals-swapping.md#apps-as-files)).
- It needs Zephyr changes that are on the fork `west.yml` pins ([Zephyr changes](multiapp-internals-chips-bugs.md#zephyr-changes)).
- On the ESP32-S31 the extensions are RISC-V relocatable objects and the board boots into
  `osmosdr_hs` ([ESP32-S31: RISC-V extensions](multiapp-internals-chips-bugs.md#esp32-s31-risc-v-extensions)).

The pages: [constraints and mechanism](multiapp-internals-mechanism.md), [hot-swapping, apps as files and drivers](multiapp-internals-swapping.md), [MicroPython and the memory budget](multiapp-internals-micropython.md), [measurements](multiapp-internals-measurements.md), [other chips, bugs, Zephyr changes and risks](multiapp-internals-chips-bugs.md).

```{toctree}
:maxdepth: 1
:hidden:

multiapp-internals-mechanism
multiapp-internals-swapping
multiapp-internals-micropython
multiapp-internals-measurements
multiapp-internals-chips-bugs
```

<!-- nav-start -->
Previous: [Adding an app](multiapp/adding-an-app.md) · Up: [Applications](index.md) · Next: [multiapp internals: constraints and mechanism](multiapp-internals-mechanism.md)
<!-- nav-end -->
