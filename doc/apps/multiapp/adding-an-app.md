# Adding an app

<!-- nav-start -->
Previous: [MicroPython and the Wi-Fi driver module](micropython-and-wifi.md) · Up: [multiapp reference](index.md) · Next: [multiapp internals](../multiapp-internals.md)
<!-- nav-end -->

Part of the reference of [multiapp](../../../apps/multiapp/README.rst); the other pages are [Hot-swapping a stage and apps as files](hot-swap-and-files.md), [MicroPython and the Wi-Fi driver module](micropython-and-wifi.md).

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
- The loader needs the app's other Kconfig options; a missing function fails the loader's link.

### Kernels

A replacement for one stage of an app, loaded into it while it runs ([Hot-swapping a stage](hot-swap-and-files.md#hot-swapping-a-stage)):

```cmake
multiapp_kernel(sink_scan16 STAGE ring_sink APP rfprobe INTERNAL
  INCLUDES ${bench_dir}/rfprobe/src SOURCES ${bench_dir}/rfprobe/kernels/sink_scan16.c)
```

- `APP` is the name of the `multiapp_extension()`, `INTERNAL` puts its IRAM code in
  `module_heap`. The file is `llext/files/<name>.llext`, build target `<name>_kernel`.

### Modules

A module is code other extensions call, with no `main()`, loaded before them:

```cmake
multiapp_module(hellofast INTERNAL SOURCES ${CMAKE_CURRENT_LIST_DIR}/ext/hellofast.c)
multiapp_module(hellolib REQUIRES hellofast SOURCES ${CMAKE_CURRENT_LIST_DIR}/ext/hellolib.c)
multiapp_extension(hello REQUIRES hellolib SOURCES ${CMAKE_CURRENT_LIST_DIR}/ext/hello.c)
```

| Option | Effect |
| --- | --- |
| `INTERNAL` | places it as a standalone image would: its `IRAM_ATTR` code, data and bss in internal RAM (`CONFIG_MULTIAPP_MODULE_HEAP_SIZE`), the rest of its code and its read-only data in PSRAM |
| `HIGH_BSS` | puts its bss in the high region (`CONFIG_MULTIAPP_MODULE_HIGH_HEAP_SIZE`) |
| `DEVICES` | says it defines Zephyr devices, which the loader initializes as it loads the module and an app finds with `device_get_binding()` |
| `KCONFIG` | gives a module Kconfig values the loader lacks: a second Kconfig pass with that fragment on top of the loader's, whose differences it compiles with (`extconfig.py`) |

- A symbol that differs and is not listed in `KCONFIG_OWN` or `KCONFIG_DROP` fails the build,
  so module and loader cannot disagree unnoticed.
- `multiapp info` shows each module's place and addresses and how much of those heaps is used.
- A module that does not load keeps the app from starting: the boot comes up as a boot without an
  app, with the drive.
- The radio is modules too, `phy`, `sdr` and `ieee154`, loaded only by the boots whose app
  names them ([multiapp internals](../multiapp-internals.md)).

<!-- nav-start -->
Previous: [MicroPython and the Wi-Fi driver module](micropython-and-wifi.md) · Up: [multiapp reference](index.md) · Next: [multiapp internals](../multiapp-internals.md)
<!-- nav-end -->
