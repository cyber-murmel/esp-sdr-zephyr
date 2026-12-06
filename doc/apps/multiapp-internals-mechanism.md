# multiapp internals: constraints and mechanism

<!-- nav-start -->
Previous: [multiapp internals](multiapp-internals.md) · Up: [multiapp internals](multiapp-internals.md) · Next: [multiapp internals: hot-swapping, apps as files and drivers](multiapp-internals-swapping.md)
<!-- nav-end -->

How a multiapp boot loads, runs and unloads extensions. Read it before you change the loader, a module or the USB profiles. It assumes [multiapp internals](multiapp-internals.md) and the [multiapp README](../../apps/multiapp/README.rst).

Status: current design on the ESP32-S3; the ESP32-S31 differences are marked. Bench results are graded and link to the [measurements](multiapp-internals-measurements.md) log; history is labeled.

```{include} _multiapp-internals-mechanism/01-constraints.md
```

```{include} _multiapp-internals-mechanism/02-internal-ram-bank-0-and-the-area.md
```

<!-- nav-start -->
Previous: [multiapp internals](multiapp-internals.md) · Up: [multiapp internals](multiapp-internals.md) · Next: [multiapp internals: hot-swapping, apps as files and drivers](multiapp-internals-swapping.md)
<!-- nav-end -->
