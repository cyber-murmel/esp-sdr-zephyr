# multiapp internals

<!-- nav-start -->
Previous: [Adding an app](multiapp/adding-an-app.md) · Up: [Apps](index.md) · Next: [multiapp internals: constraints and mechanism](multiapp-internals-mechanism.md)
<!-- nav-end -->

How the [multiapp](../../apps/multiapp/README.rst) loader runs the other apps as extensions from PSRAM, and the evidence behind it. Read it to change the loader or to see why a limit exists. The README has the usage; this page routes you to the notes.

Status: all six apps (`capture`, `rfprobe`, `wpan`, `vrt_49_2`, `osmosdr`, `link`) and MicroPython run as llext extensions, one app per boot, built from their unchanged sources. On the ESP32-S31 the extensions are RISC-V relocatable objects.

## Pages

- [Constraints and mechanism](multiapp-internals-mechanism.md): why extensions run from PSRAM, how modules, USB profiles and the unload work.
- [Hot-swapping, apps as files and drivers](multiapp-internals-swapping.md): stage swaps, the FAT volume and the Wi-Fi driver as a module.
- [MicroPython and the memory budget](multiapp-internals-micropython.md): the MicroPython extension, then RAM, PSRAM and stack use.
- [Measurements](multiapp-internals-measurements.md): dated bench results, graded.
- [Other chips, bugs, Zephyr changes and risks](multiapp-internals-chips-bugs.md): the S31 extensions, the Zephyr fork changes and the bug stories.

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
Previous: [Adding an app](multiapp/adding-an-app.md) · Up: [Apps](index.md) · Next: [multiapp internals: constraints and mechanism](multiapp-internals-mechanism.md)
<!-- nav-end -->
