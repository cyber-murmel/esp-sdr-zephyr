# multiapp internals: measurements

<!-- nav-start -->
Previous: [multiapp internals: MicroPython and the memory budget](multiapp-internals-micropython.md) · Up: [multiapp internals](multiapp-internals.md) · Next: [multiapp internals: radio in modules, measurements](multiapp-internals-modules-measurements.md)
<!-- nav-end -->

Summary of the bench logs behind [multiapp internals](multiapp-internals.md): throughput, loss, start time and Python speed of apps run from files. Read it to find the log that holds a figure; the entries, setups and dates are in the three logs. Every value is {term}`measured` (M) unless it says otherwise.

## Summary

| Quantity | Value | Board | Entry |
| --- | --- | --- | --- |
| `vrt_49_2` over NCM, radio as modules | 780, 796, 788 kB/s (M); standalone 788 kB/s | ESP32-S3 (N16R8) | [Radio in modules](multiapp-internals-modules-measurements.md#radio-in-modules) |
| `osmosdr` `test-in` | 893 kB/s (M) | ESP32-S3 (N16R8) | [osmosdr in modules](multiapp-internals-modules-measurements.md#osmosdr-in-modules) |
| Kernel start to `main()` | 177 to 238 ms, 386 ms for `wifitest` (M) | ESP32-S3 (N16R8) | [App switches and boot time](multiapp-internals-modules-measurements.md#app-switches-and-boot-time) |
| REPL answers after `multiapp run` | about 1.5 s (M) | ESP32-S3 (N16R8) | [Start and resets](multiapp-internals-micropython-measurements.md#start-and-resets) |
| Python speed as an app, against standalone | +4 to +13 %, allocate -5 % (D) | ESP32-S3 (N16R8) | [Python speed](multiapp-internals-micropython-measurements.md#python-speed) |
| Receive gaps, 500 kS/s down to 15.6 kS/s | 0 (M) | ESP32-S3 (N16R8) | [Receiving and transmitting](multiapp-internals-micropython-measurements.md#receiving-and-transmitting) |
| Stack sizes | 32 KB Python stack, 2144 B worker (M) | ESP32-S31 CoreBoard | [MicroPython on the S31](multiapp-internals-micropython-measurements.md#micropython-on-the-s31) |
| REPL, `esdr.shell()`, flash guard | no figure: checked by the HIL suite (M) | ESP32-S31 CoreBoard | [MicroPython on the S31](multiapp-internals-micropython-measurements.md#micropython-on-the-s31) |
| REPL answers after the reset | 1.95 s (M); 1.31 s standalone | XIAO ESP32S3 | [Starting it on the XIAO](multiapp-internals-display-measurements.md#starting-it-on-the-xiao) |
| REPL answers after the reset | 2.35 s (M); 1.64 s standalone | Communicator | [Starting it on the Communicator](multiapp-internals-display-measurements.md#starting-it-on-the-communicator) |
| Unload soak, 100 cycles | 100 of 100 passed, no reboot, about 6 s a cycle (M) | DevKitC (ESP32-S3) | [Unload soak on the DevKitC, 2026-11-24](multiapp-internals-modules-measurements.md#unload-soak-on-the-devkitc-2026-11-24) |
| `vrt_49_2` over NCM, radio in the loader (older design) | 947 kB/s (M); standalone 968 kB/s | XIAO ESP32S3 | [Radio in the loader, older design](multiapp-internals-modules-measurements.md#radio-in-the-loader-older-design) |

## The logs

- [Radio in modules, measurements](multiapp-internals-modules-measurements.md): the radio as loadable modules on the ESP32-S3 board, and the older design with the radio in the loader.
- [MicroPython, measurements](multiapp-internals-micropython-measurements.md): MicroPython as an app on the ESP32-S31 and the ESP32-S3 board.
- [Boards with a display, measurements](multiapp-internals-display-measurements.md): the XIAO with its panel and the Communicator.

```{toctree}
:hidden:

multiapp-internals-modules-measurements
multiapp-internals-micropython-measurements
multiapp-internals-display-measurements
```

<!-- nav-start -->
Previous: [multiapp internals: MicroPython and the memory budget](multiapp-internals-micropython.md) · Up: [multiapp internals](multiapp-internals.md) · Next: [multiapp internals: radio in modules, measurements](multiapp-internals-modules-measurements.md)
<!-- nav-end -->
