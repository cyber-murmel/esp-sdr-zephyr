# MicroPython and the Wi-Fi driver module

<!-- nav-start -->
Previous: [Hot-swapping a stage and apps as files](hot-swap-and-files.md) · Up: [multiapp reference](index.md) · Next: [Adding an app](adding-an-app.md)
<!-- nav-end -->

How MicroPython runs as a multiapp app, and how the stock Wi-Fi driver, the coex app and ESP-NOW load as modules, each with its shell session. Read it to start one and to know what each needs on the volume. Part of the reference of [multiapp](../../../apps/multiapp/README.rst); the others are [Hot-swapping a stage and apps as files](hot-swap-and-files.md) and [Adding an app](adding-an-app.md).

## MicroPython

MicroPython is the app `micropython`, built by `micropython.cmake`, with no built-in copy. It
takes the CDC-ACM port from the shell for the boot, so the port is its REPL, and the loader's
commands go through `esdr.shell()`:

```console
uart:~$ multiapp run micropython
>>> import esdr
>>> print(esdr.shell("multiapp info"))
>>> esdr.shell("multiapp run wpan")
```

- `machine.reset()` also leaves it, for a boot without an app or, with the autostart, a new
  start.
- `west dfu` works from the REPL as from the shell.
- `/FLASH:` is the FAT volume, so a script there sits next to the apps' files, and `west dfu
  --storage` replaces the whole volume, scripts included.
- The Python heap is the PSRAM the boot leaves free, about 4.7 MB.

### MicroPython on the S31

- On the ESP32-S31-Function-CoreBoard-1 the same sources build as a RISC-V extension (no display, no USB disks of its
  own, no Xtensa assembly), with the loader's drive and the radio module `sdr`. Its thread has a 32 KB stack in PSRAM (its flash accesses run on a worker), the Python heap is about 14 MB of PSRAM the boot leaves free.
  The loader owns the FAT volume, so MicroPython mounts no `/FLASH:` there; `esdr.shell()` runs the loader's shell commands.
- `multiapp run micropython` gives the REPL to the CDC-ACM port. With an SSH key added (`ssh key add`), a plain
  `ssh <host>` is the REPL (Ctrl-C and Ctrl-D work), `ssh <host> shell` is the Zephyr shell, and when the session ends the REPL is
  on the port again.
- `import esdr` is built (snapshots through the radio module; no ring stream, no Pcap engine, no PIE FFT). The REPL, `esdr.shell()` and
  the calibration requests run on a board (HIL suite); the radio snapshots of `esdr` have not run on this loader.

### Boards

- It reads the same board fragment as the standalone app (`apps/micropython/boards`).
- On the XIAO it has the display, LVGL, the knob and the SD card, all of them in its file: the
  launcher comes up on the panel as in the standalone app.
- `/SD:` is the card, and the host sees two drives, the volume and the card, of which a boot
  without an app offers only the volume. MicroPython registers the proxies of both
  (`usb_disks.c`) and the loader's own proxy for the volume stays out of that boot.
- A restart comes up without an app, with the panel dark: `multiapp run micropython` starts it,
  or `CONFIG_MULTIAPP_AUTOSTART` at every boot, which the Communicator sets (the XIAO starts `osmosdr`).
- On the Communicator it has the display and the keyboard, and no SD card.
- A board without a display builds it headless, with `manifest_headless.py`.
- SD writes have not been checked on this image for want of a working card
  ([multiapp internals](../multiapp-internals.md)).

## Wi-Fi driver module

The stock Wi-Fi driver is the module `wifi`, built by `wifi.cmake`, and has no built-in copy
(`FILE_ONLY`), so its file must be on the volume. The app `wifitest` uses it:

```console
uart:~$ multiapp run wifitest
uart:~$ wifi scan
uart:~$ wifi connect <ssid> [psk]
uart:~$ wifi status
uart:~$ net ping <address>
```

- `wifi connect` returns once DHCP has an address.
- After an abrupt reset the access point may still have the board associated, and the first
  attempt fails: try again.
- The module's PHY is the `phy` module's, shared with `sdr` through the radio arbiter
  (`esp_sdr_arb.c`, in `phy`), so a Wi-Fi boot loads `phy` too.
- `wifi` needs the area for its heap: an app with `AREA`, and `ieee154`, cannot load with
  it (a CMake error).

### Wi-Fi and the SDR: coex

`coex` is `wifitest`'s commands plus the SDR in the windows of Wi-Fi's sleep
([Coexistence](../../radio/coexistence.md)). It needs `wifi` and `sdr`, which together
want about 43 KB of internal RAM: `sdr` loads into bank 2 (`BANK2`), so the ring runs on
banks 0 and 1 and there are no snapshots ([multiapp internals](../multiapp-internals.md)). `wifi` has no
built-in copy, so `wifi.llext` must be on the volume.

```console
uart:~$ multiapp run coex
uart:~$ wifi connect <ssid> <psk>     # typed here, never stored
uart:~$ coex ps min                   # none | min | max modem sleep
uart:~$ coex sdr 30 ring 2437         # <seconds> [ring] [MHz] [bg]
uart:~$ coex sdr result               # after "bg", which returns at once
uart:~$ coex arb                      # the arbiter's counters, "coex arb clear"
uart:~$ coex chan
uart:~$ net ping <gateway>
```

- `coex sdr` runs the window loop on CPU 1: claim, a ring to the deadline, release. It prints the windows, the SDR's duty, the ring runs that ended at
  the window against failures, and the gaps the sink counted inside runs.
- Without power save (`coex ps none`) Wi-Fi never sleeps and every claim times out with
  `-EBUSY`.
- The other boots are unchanged: without `wifi`, `esp_sdr_init()` keeps a standing claim, so
  `osmosdr`, `wpan`, `capture` and the rest need no claims.

### ESP-NOW: espnow

The module `espnow` (`espnow.o` of the Wi-Fi blobs, an API in `include/esp_sdr/espnow.h` and
the `espnow` shell, the commands of the former coexbench app) needs `wifi`, and is in PSRAM
only. It has no built-in copy, so `espnow.llext` must be on the volume. `coex` loads it, and
`espnowtest` loads it alone, without joining an access point:

```console
uart:~$ multiapp run espnowtest       # or coex
uart:~$ espnow init                   # station mode if needed; prints the own MAC
uart:~$ espnow peer <aa:bb:cc:dd:ee:ff>
uart:~$ espnow send 100 20 32         # <count> <interval_ms> [bytes]
uart:~$ espnow stats [clear]
uart:~$ espnow rx 4                   # the last frames received
uart:~$ espnow window 20 100          # awake 20 ms of every 100 ms, for receiving under power save
```

- Both boards must be on the same channel; the peer is on the current one.
- In `coex`, receiving needs the wake window while `coex ps` is `min` or `max`, and the
  SDR's ring windows then fall between the wake windows.

<!-- nav-start -->
Previous: [Hot-swapping a stage and apps as files](hot-swap-and-files.md) · Up: [multiapp reference](index.md) · Next: [Adding an app](adding-an-app.md)
<!-- nav-end -->
