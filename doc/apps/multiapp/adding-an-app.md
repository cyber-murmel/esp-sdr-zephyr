# Adding an app

<!-- nav-start -->
Previous: [MicroPython and the Wi-Fi driver module](micropython-and-wifi.md) · Up: [multiapp reference](index.md) · Next: [multiapp internals](../multiapp-internals.md)
<!-- nav-end -->

One CMake line adds an extension, a kernel or a module to the multiapp image. This page shows each line, the options it takes and what breaks when one is wrong. It is part of the reference of [multiapp](../../../apps/multiapp/README.rst); the others are [Hot-swapping a stage and apps as files](hot-swap-and-files.md) and [MicroPython and the Wi-Fi driver module](micropython-and-wifi.md).

## Before you start

- A multiapp build tree ([Building and flashing](../../../apps/multiapp/README.rst)).
- The app's sources. An extension needs the app's other Kconfig options in the loader.

## Adding an app

### Extensions

One line in `CMakeLists.txt`:

```cmake
multiapp_extension(rfprobe STACK 2048 SOURCES ${bench_dir}/rfprobe/src/main.c)
```

- The build puts `include/multiapp/ext.h` in front of every source: shell commands,
  `SYS_INIT`, log modules, memory slabs and net_buf pools become things an extension can do.
- It exports from the loader exactly what the extensions import (`exports.py`).
- `APP <dir>` gives the extension its app's own `CONFIG_APP_*` values (`appconfig.py`).
- `USB` names the classes it needs.
- `AREA` puts its internal RAM buffers (`ESP_SDR_HIGH_BUF_DEFINE()`) in the area.

### Kernels

A replacement for one stage of an app, loaded into it while it runs ([Hot-swapping a stage](hot-swap-and-files.md#hot-swapping-a-stage)):

```cmake
multiapp_kernel(sink_scan16 STAGE ring_sink APP rfprobe INTERNAL
  INCLUDES ${bench_dir}/rfprobe/src SOURCES ${bench_dir}/rfprobe/kernels/sink_scan16.c)
```

- `APP` is the name of the `multiapp_extension()`.
- `INTERNAL` puts its IRAM code in `module_heap`.
- The file is `llext/files/<name>.llext`, build target `<name>_kernel`.

### Modules

A module is code other extensions call, with no `main()`, loaded before them:

```cmake
multiapp_module(hellofast INTERNAL SOURCES ${CMAKE_CURRENT_LIST_DIR}/ext/hellofast.c)
multiapp_module(hellolib REQUIRES hellofast SOURCES ${CMAKE_CURRENT_LIST_DIR}/ext/hellolib.c)
multiapp_extension(hello REQUIRES hellolib SOURCES ${CMAKE_CURRENT_LIST_DIR}/ext/hello.c)
```

| Option | Effect |
| --- | --- |
| `INTERNAL` | places it as a standalone image would (see below) |
| `HIGH_BSS` | puts its bss in the high region (`CONFIG_MULTIAPP_MODULE_HIGH_HEAP_SIZE`) |
| `DEVICES` | says it defines Zephyr devices (see below) |
| `KCONFIG` | gives a module Kconfig values the loader lacks (see below) |

- `INTERNAL` puts the module's `IRAM_ATTR` code, data and bss in internal RAM (`CONFIG_MULTIAPP_MODULE_HEAP_SIZE`), and the rest of its code and its read-only data in PSRAM.
- With `DEVICES` the loader initializes the devices as it loads the module, and an app finds them with `device_get_binding()`.
- `KCONFIG` runs a second Kconfig pass with that fragment on top of the loader's, and the module compiles with the differences (`extconfig.py`).
- The radio is modules too, `phy`, `sdr` and `ieee154`, loaded only by the boots whose app
  names them ([multiapp internals](../multiapp-internals.md)).

## Check

`multiapp info` shows each module's place and addresses and how much of those heaps is used.

## Troubleshooting

- **Problem:** the loader's link fails. **Symptom:** a function the app needs is missing. **Fix:** add the app's other Kconfig options to the loader.
- **Problem:** a symbol differs between module and loader. **Symptom:** the build fails when it is not listed in `KCONFIG_OWN` or `KCONFIG_DROP`, so module and loader cannot disagree unnoticed. **Fix:** list it in one of them, or make the two agree.
- **Problem:** a module does not load. **Symptom:** the app does not start, and the boot comes up as a boot without an app, with the drive. **Fix:** correct the module so it loads. The drive stays up for copying a new file.

## Further reading

- **Use it:** [Hot-swapping a stage and apps as files](hot-swap-and-files.md): load a kernel and copy app files.
- **Use it:** [multiapp README](../../../apps/multiapp/README.rst): build, flash and the shell commands.
- **Go deeper:** [Constraints and mechanism](../multiapp-internals-mechanism.md): how the loader places modules and unloads them.

<!-- nav-start -->
Previous: [MicroPython and the Wi-Fi driver module](micropython-and-wifi.md) · Up: [multiapp reference](index.md) · Next: [multiapp internals](../multiapp-internals.md)
<!-- nav-end -->
