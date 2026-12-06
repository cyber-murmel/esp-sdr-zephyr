# Hot-swapping a stage and apps as files

<!-- nav-start -->
Previous: [multiapp reference](index.md) · Up: [multiapp reference](index.md) · Next: [MicroPython and the Wi-Fi driver module](micropython-and-wifi.md)
<!-- nav-end -->

How to replace one DSP function of the running app with a kernel, and how apps live as files on a FAT volume in the flash and get there over USB. Read it for the commands and limits. Part of the reference of [multiapp](../../../apps/multiapp/README.rst); the other pages are [MicroPython and the Wi-Fi driver module](micropython-and-wifi.md) and [Adding an app](adding-an-app.md).

## Hot-swapping a stage

A development feature (`CONFIG_MULTIAPP_STAGES`): replace one DSP function of the app that is
running with a small kernel, without a reboot. An app declares a stage
(`include/multiapp/stage.h`: `rfprobe`'s `ring_sink` on the ESP32-S31, `hello`'s
`hello_op` on both chips), a kernel is built by `multiapp_kernel()` and loaded by the shell:

```console
$ python3 apps/multiapp/scripts/kswap.py --port /dev/ttyACM0 --stage ring_sink \
      --build build/<name> --target sink_scan16        # builds the kernel, pushes it, swaps
uart:~$ probe ring 20 1                                # runs the kernel's sink
uart:~$ multiapp stage list                            # which stage runs what, where
uart:~$ multiapp stage load ring_sink sink_scan16      # a file of the volume instead (S31)
uart:~$ multiapp stage revert ring_sink                # the app's own sink again
```

- The swap happens at the app's quiescent point, or at once when the app is idle, and takes
  microseconds; the shell prints the latency, the kernel's size and where it was loaded. If the
  app never gets there in 2 s (`CONFIG_MULTIAPP_STAGE_TIMEOUT_MS`, or the last argument) the
  kernel is unloaded and nothing changed.
- A kernel imports only what the loader exports already or the app defines: the build says
  otherwise. Changing a kernel never changes the loader's build id, so no file goes stale.
- `put`/`data`/`end` upload the file as base64 lines over the shell (UART or CDC-ACM);
  `kswap.py` paces them. `load` reads a file of the volume, on both chips (the host's
  drive is hidden meanwhile, [Copying over USB](#copying-over-usb)).
- `CONFIG_MULTIAPP_KERNELS_IN_VOLUME` also puts the kernels in the FAT image.
- On the ESP32-S3 the 802.15.4 driver's waveform generator `tx_gen` is a stage too, of the
  `ieee154` module (`tests/bench/wpan/kernels`: `tx_gen_ref`, the same algorithm, and `tx_gen_alt`,
  one chip inverted on purpose). Swap with the radio off (`wpan off`); `wpan bench ack` then
  prints how many words differ from the built-in generator (0 for `tx_gen_ref`).
- Details, the protocol and what it guarantees:
  [multiapp internals](../multiapp-internals.md).

## Apps as files

### The volume

- The upper 4 MB of the flash hold a FAT volume with one `<name>.llext` per app
  (`src/drive.c`).
- Every boot reads it before USB starts.
- The boot's app is loaded from its file when the file is good, else from the built-in copy, if
  it has one.
- "Good" is checked before llext sees the file, from a trailer the build appends: size, CRC-32,
  the stack the app needs, and the loader's build id, so only files from the same build load. The
  trailer is described in [multiapp internals](../multiapp-internals.md).
- `CONFIG_MULTIAPP_EMBEDDED=n` drops the built-in copies (165 KB of flash; multiapp internals
  gives a different size); a boot then runs an app only from its file.

### Copying over USB

- The host sees the volume as a USB drive next to the shell in every boot, an app running or not,
  except `vrt_49_2`'s: its NCM network function takes the S3's last IN endpoint, so copy in a boot
  of another app. On the S31 `osmosdr`'s stream and the drive share the controller
  (`g-tx-fifo-size` in the board's overlay).
- Copy files from `build/multiapp/multiapp/llext/files/` (apps) or the build's kernel files onto
  it, `sync`, then `udisksctl unmount -b /dev/sdX`. Do not `eject`: Zephyr's mass storage then
  reports no medium until the next enumeration.
- Then `multiapp run` the app or `multiapp stage load <stage> <file>`. The device mounts the
  volume afresh for the read and reads what the host wrote. The drive stays: the host's accesses wait
  for the read, then go on, so a copy in progress is delayed, not cut. A file the host is still
  copying is read once more after 200 ms if it fails its CRC; a host that copies without a pause
  starves the read, which gives up with `-EBUSY` after 2 s.
- The device never writes the volume: the S31's crystal calibration is in a partition of its own
  (`calibration`, settings on ZMS), so a calibration over USB does not disturb a host that has the
  drive mounted. A device writer that did (`multiapp_drive_write_begin()`) would hide the drive
  for at least 3 s, and while a ring runs until it stops.
- Writes are slow, about 60 kB/s: every 4 KiB flash page is erased and rewritten, and while it
  is, the flash cache is off for both CPUs (a running ring may restart).
- `west dfu --storage` writes the whole volume (`mkfat.py` builds its image); unmount first.

<!-- nav-start -->
Previous: [multiapp reference](index.md) · Up: [multiapp reference](index.md) · Next: [MicroPython and the Wi-Fi driver module](micropython-and-wifi.md)
<!-- nav-end -->
