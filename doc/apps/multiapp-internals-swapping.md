# multiapp internals: hot-swapping, apps as files and drivers

<!-- nav-start -->
Previous: [multiapp internals: constraints and mechanism](multiapp-internals-mechanism.md) · Up: [multiapp internals](multiapp-internals.md) · Next: [multiapp internals: MicroPython and the memory budget](multiapp-internals-micropython.md)
<!-- nav-end -->

How a running multiapp swaps one DSP stage, finds its apps on a FAT volume and carries the stock Wi-Fi driver as a module. Read it before you change the stage API, the drive or the Wi-Fi module. It assumes the [mechanism](multiapp-internals-mechanism.md) page.

Status: current design. Bench numbers are graded; where they came from is in the [measurements](multiapp-internals-measurements.md) log.

```{include} _multiapp-internals-swapping/01-hot-swapping-a-stage.md
```

```{include} _multiapp-internals-swapping/02-apps-as-files.md
```

```{include} _multiapp-internals-swapping/03-the-stock-wi-fi-driver-as-a-module.md
```

<!-- nav-start -->
Previous: [multiapp internals: constraints and mechanism](multiapp-internals-mechanism.md) · Up: [multiapp internals](multiapp-internals.md) · Next: [multiapp internals: MicroPython and the memory budget](multiapp-internals-micropython.md)
<!-- nav-end -->
