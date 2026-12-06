# multiapp internals: constraints and mechanism

<!-- nav-start -->
Previous: [multiapp internals](multiapp-internals.md) · Up: [multiapp internals](multiapp-internals.md) · Next: [multiapp internals: hot-swapping, apps as files and drivers](multiapp-internals-swapping.md)
<!-- nav-end -->

How a multiapp boot loads, runs, swaps and unloads extensions. Read it before you change the loader, a module or the USB profiles. It assumes [multiapp internals](multiapp-internals.md) and the [multiapp README](../../apps/multiapp/README.rst).

Status: current design on the ESP32-S3, S31 differences marked; results are graded and link to the [measurements](multiapp-internals-measurements.md); history is the last section.

```{include} _multiapp-internals-mechanism/01-what-runs-where.md
```

```{include} _multiapp-internals-mechanism/02-how-an-app-is-loaded.md
```

```{include} _multiapp-internals-mechanism/03-how-an-app-is-swapped.md
```

```{include} _multiapp-internals-mechanism/04-how-it-is-checked-and-history.md
```

<!-- nav-start -->
Previous: [multiapp internals](multiapp-internals.md) · Up: [multiapp internals](multiapp-internals.md) · Next: [multiapp internals: hot-swapping, apps as files and drivers](multiapp-internals-swapping.md)
<!-- nav-end -->
