## Apps as files

### The volume

- A FAT volume in the upper 4 MB of the flash holds `<name>.llext` (`src/drive.c`). The board's
  4 MB partition table leaves that part out (partition `fat` at 0x400000, flash disk `FLASH`).
- The loader mounts it read-only at boot, before USB starts and before an app runs, and compares
  every file with the built-in copy (`multiapp list`: the boot's scan, not what the host copied
  since).
- It reads the boot's app whole into a PSRAM buffer (`CONFIG_MULTIAPP_FILE_MAX_KB`); llext then
  loads it from there. An in-place switch reads the next app's file the same way, under a read
  claim ([Writers and readers of the volume](#writers-and-readers-of-the-volume)).
- The FATFS object (564 bytes), the flash disk's cache and the drive's SCSI buffer are in internal
  RAM but not in bank 0, so the volume can be read while an app's ring runs. History: the object was in
  bank 0 until 2026-11-26. Moving it and the proxy's state took the S3's gap between the image and
  bank 0 from 4360 to 3672 bytes (M).
- Reads go in 256-byte chunks through the FATFS window, so the flash driver never gets a PSRAM
  buffer.

### The trailer

- `apptrail.py` puts a trailer on every file: ELF size, CRC-32, the stack the app's `main()` needs
  and a 16-byte build id.
- The build id (`buildid.py`) is a hash of `autoconf.h`, the devicetree, the extensions' imports,
  the headers both sides compile against and the compiler.
- The loader checks the trailer before llext reads the file. A truncated, damaged or foreign file
  (built for another loader) is refused and the built-in copy runs.
- `CONFIG_MULTIAPP_EMBEDDED` (default y) keeps the built-in copies. They hold 340 KB of the image;
  the [multiapp](../../../apps/multiapp/README.rst) README gives them as 165 KB of flash.
- Without them, a boot whose file is refused comes up without an app.
- `multiapp info` says where the app came from.

### Crash loops

- A boot that dies on the way to its app is skipped once, to end a crash loop.
- A file refused cleanly is not: it is tried again at the next boot, so a correct volume takes
  effect at once.
- "Died before running" means the boot record (`request.step`) is below "running" at the next boot.
  It says "running" when `main()` returns, and, for an app whose `main()` never returns (osmosdr,
  the autostart of the S31), `CONFIG_MULTIAPP_RUNNING_AFTER_MS` (3000) after `main()` started
  (`src/runguard.c`, a delayed work; for a console app, after USB is up). The mark is made only if the
  app is still the one that started: unloading it cancels the work, starting the next re-arms it,
  and the mark itself checks that an app is loaded and the record is still at "main". An app that
  dies in its first seconds stays a suspect and its autostart is skipped once, as before. 0 turns
  the timer off.

### The drive

- Every boot whose profile has MSC registers it on the volume next to the shell and DFU
  ([USB profiles](../multiapp-internals-mechanism.md#usb-profiles): every boot but `vrt_49_2`'s), so the host can copy files, kernels
  and apps, while an app runs, and a boot without an app has it too.
- `multiapp run` from a boot without an app starts the app in place when the profiles match (the
  drive is in both), so it no longer reboots for the sake of the drive; a reboot (another profile,
  a console app) asks the user to unmount the drive first.
- `west dfu --storage` writes the whole volume to the DFU target `fat`. `mkfat.py` builds that
  image: deterministic FAT12, 4 KiB clusters on the erase page, long names. The target is not
  routed through the claim below: unmount the drive first, and expect the device to reboot after.
- `west dfu --esptool` and the shell command `usj` are in the
  [multiapp](../../../apps/multiapp/README.rst) README.

### The calibration partition

- On the ESP32-S31 the crystal calibration (`esp_sdr/cal`, `lib/esp_sdr/src/esp_sdr_calstore.c`) is a
  Zephyr settings record on ZMS in `cal_partition`, so that nothing of the device writes the FAT
  volume. The table's 124 KiB of free flash between Espressif's `storage` (to 0x7e0000) and the
  coredump (0x7ff000) hold it: 16 KiB at 0x7e0000. MCUboot's slots and the FAT start (0x800000) did
  not move; MCUboot's overlay includes the same table. `tests/host/test_multiapp_drive.py` checks
  that nothing overlaps.
- ZMS, not NVS: both sit on the ESP32 flash driver (4096-byte erase pages, the page layout, a
  4-byte write block), and ZMS is the newer. A blank partition is formatted at the first mount,
  in whichever thread first uses settings (the module's constructor, at load, before USB); no old
  record is migrated.
- The records written to the FAT file `/FLASH:/settings` before this are not read any more;
  re-run the calibration.
- Standalone apps and the other boards keep their backends (a settings file in `/FLASH:` or on the
  storage partition, `lib/app_common/calstore.conf`); only this loader changed, and the library code is the
  same in every build.
- SET_CAL runs on the USB thread (stack 4096 bytes) and writes the partition there: a flash
  program of a few dozen bytes, and an erase when ZMS starts a new sector. GET_CAL reads it.

### Writers and readers of the volume

The host may have the volume as a USB drive, and two writers on one FAT corrupt it, so the device does
not write it: the calibration has its partition, and the host only reads (apps and kernels). A
writer for something else (the network stack's file transfers, say) has `multiapp_drive_write_begin()`.
The two sides take turns (`src/drive_proxy.c`, `src/drive.c`); MicroPython's `src/usb_disks.c` is the
precedent for the hiding.

- **The LUN is a proxy disk.** `HFLASH` (a MicroPython boot points the LUN at its own `UFLASH`
  instead, `MULTIAPP_USB_OWN_DISKS`) forwards to `FLASH`. The proxy asks one state object, with a spin
  lock and no thread or timer of its own, before every status and every disk access: visible;
  *draining* (a claim waits for the command in flight, accesses go on); *claimed* (a read makes the
  host's accesses wait, a write refuses them); *hold* (a write is over and the medium stays away).
- **A read claim** (`multiapp_drive_read_begin(timeout)`, `_read_end()`; an app's file at each start,
  a kernel file for `multiapp stage load`) does not hide the medium. It waits until no host disk
  access runs and 100 ms have passed since the last, then holds the host's next accesses off (the MSC
  thread waits inside the access, up to 10 s) and mounts the volume afresh (`fs_mount()`: the boot
  sector and the FAT are read again, nothing stays mounted between reads). After the read the host's
  command goes on where it was. So a copy is delayed, never cut, even if the host stalls in the middle
  of a command for more than 100 ms. What the device may then read is a half-written FAT or file: the
  trailer's size and CRC check catches the file, FatFs a bad FAT, and the reader tries once more
  after 200 ms (`DRIVE_RETRY_MS`; `multiapp stage load` and the app loader, only with the drive on the
  bus). A host that copies without a pause longer than 100 ms starves the read, which gives up with
  `-EBUSY` after 2 s, the host unharmed.
- **A write claim** (`multiapp_drive_write_begin(timeout)`, `_write_end()`) hides the medium from the
  start of its wait (NOT READY, medium not present: Zephyr's MSC has no unit attention, and that is
  what makes the host drop what it cached and read again). A host command that stalls past the 100 ms is
  cut: its next accesses fail. At its end the volume is synced and the medium stays away at least 3 s
  from when it first went (udisks polls every 2 s), a burst of writes counting as one gap, and, while
  a ring runs, until it stops: the radio module tells the host (`multiapp_drive_busy_hook()`, set in
  `multiapp_module_up()`, taken back in `multiapp_module_down()`, which waits for a call of it to
  end), so that the host's rescan, which a stream paid ten gaps for, does not land in a stream.
- **Threads.** One `k_mutex` orders the device's users and nests in one thread; a write inside a read
  is refused (`-EDEADLK`). The USB thread never claims (`-EDEADLK` and a log line, whatever the
  build): its callbacks carry the host's data, so a claim that sleeps there waits for a command that
  cannot go on, and it would hold up control transfers for the wait. The callers have internal
  stacks, as the flash driver turns the cache off while it reads or writes: the shell's (static) for
  `multiapp stage load`, the loader's `main()` and the thread that loads an in-place switch (the shell's)
  for the app's file. On the S31 the app's own thread has an internal stack too (`app_stack` is
  below 0x2f040000); the proxy's accesses run in the MSC thread's (static, 1152 bytes). No thread
  waits in PSRAM on flash.
- **The host's flow:** copy the files, `sync`, `udisksctl unmount -b /dev/sdX`, then on the shell
  `multiapp stage load ...` or `multiapp run ...`. Not `eject`: Zephyr's MSC handles START STOP UNIT
  with eject by reporting no medium until the next enumeration, whatever the device does. A device
  read does not need the unmount (the host's accesses wait), but a host that has the drive mounted
  caches what it read: the unmount makes what the device reads match what the host wrote.
- **Flash and the cache.** A host access is a flash read or write, and the flash driver turns the
  cache off on both chips: 0.7 ms per 4 KiB read on the S3 (the ring's late restarts show it), an
  erase of a 4 KiB page tens of ms. A copy while a stream runs is maintenance, not free: on the
  S31 CoreBoard a 100 KB copy plus `sync` during a 20 MS/s osmosdr stream cost 4 gaps, 7.6 M
  samples (0.38 s), all within one second (M). The drive stays visible while streaming on purpose:
  copy between streams. With the drive enumerated and idle, 300 s at 20 MS/s had 0 gaps (M), and a
  device read of a kernel file while the host had the drive mounted left it mounted and visible.
- **The scan is not live.** `multiapp list` prints what the boot's scan found; `multiapp info` says
  where the loaded app's file came from.
