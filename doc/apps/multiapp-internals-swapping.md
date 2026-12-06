# multiapp internals: hot-swapping, apps as files and drivers

<!-- nav-start -->
Previous: [multiapp internals: constraints and mechanism](multiapp-internals-mechanism.md) · Up: [multiapp internals](multiapp-internals.md) · Next: [multiapp internals: MicroPython and the memory budget](multiapp-internals-micropython.md)
<!-- nav-end -->

How a running multiapp finds its apps on a FAT volume, carries the stock Wi-Fi driver as a module and swaps one DSP stage. Read it before you change the drive, the Wi-Fi module or the stage API. It assumes the [mechanism](multiapp-internals-mechanism.md) page.

Status: current design first, then checks, then History. Numbers are graded; the [measurements](multiapp-internals-measurements.md) log holds the setups.

```{include} _multiapp-internals-swapping/01-apps-as-files.md
```

```{include} _multiapp-internals-swapping/02-the-stock-wi-fi-driver-as-a-module.md
```

```{include} _multiapp-internals-swapping/03-hot-swapping-a-stage.md
```

```{include} _multiapp-internals-swapping/04-how-it-is-checked-and-history.md
```

<!-- nav-start -->
Previous: [multiapp internals: constraints and mechanism](multiapp-internals-mechanism.md) · Up: [multiapp internals](multiapp-internals.md) · Next: [multiapp internals: MicroPython and the memory budget](multiapp-internals-micropython.md)
<!-- nav-end -->
