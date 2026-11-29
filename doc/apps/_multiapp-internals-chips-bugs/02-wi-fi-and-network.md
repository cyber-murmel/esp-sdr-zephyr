### Wi-Fi and network

#### A zeroed interface

- The driver names its interface through a `NET_IF_DECLARE()` that `NET_DEVICE_DT_INST_DEFINE()`
  fills in.
- With that macro replaced it was a zeroed `net_if` of the module's own, which links and scans:
  scans never use it.
- The first join crashed in `net_if_dormant_off()`.

#### The network receive stack

- The network receive stack overflowed on real traffic. 1024 bytes were enough for `vrt_49_2`, and the
  first router advertisement over Wi-Fi used all of them.
- It lies directly above `net_mgmt`'s stack in PSRAM, which an overflow would corrupt.
- One update failed while such an image was connected, and none has since.
- Now 2560, in PSRAM, peak 1680.

#### One IPv4 slot

`CONFIG_NET_IF_MAX_IPV4_COUNT=1` went to NCM's interface, unused, so DHCP on Wi-Fi never finished.
With `CONFIG_WIFI_STA_AUTO_DHCPV4` the result of a join comes only then.

#### The hal's name mapping

The hal's name mapping ran too early: `zephyr_compat.h` maps Zephyr's Wi-Fi options to ESP-IDF's and
comes first on every compile line, before an extension's own values. `ext/wifi_compat.h` runs it
again.

### SD cards

#### Three cards, no writes

- None of three SD cards could test writes on the XIAO.
- After the two below, a 32 GB card that reads fine in the WHY2025 badge's native SD mode holds MISO
  low whenever it is selected on the XIAO's SPI bus, power cycled or not, so even CMD0 reads 00.
- It is not the slot: another 32 GB card passed writes there in October, and the 4 GB one below
  initialized.
- The card was sent only reset and identify commands. Not explained.

#### Two faulty cards

- One, sold as 64 GB, presents 1.9 GB and sets the high capacity bit, yet is byte addressed. So LBA
  n reads sector n/512, and `/SD:` reports "FS is invalid".
- One, 4 GB, went read-only without saying so: every write is acknowledged, with no error at any
  level, and the old data reads back, in a host's card reader too.
- On it, 4 MiB "written" in 0.6 s were gone after a remount, and Linux said "not properly
  unmounted" at every mount, since the flag never clears.
- Both behave so on the standalone image as well. Before suspecting the driver, read whole sectors
  and write one.

### MicroPython port and display

#### The standalone app on the Communicator

- The standalone app no longer fit the Communicator, by 32 bytes: "DRAM image overlaps the ring
  banks", with code that had come in since (`corr_model` and friends in `lib/esp_sdr`).
- The board's fragment gives up 64 bytes of the kernel heap's 15872, which the loader's
  `extconfig.py` pass is told to ignore.
- That heap's peak cannot be read on the image (no runtime statistics). It boots and runs the whole
  set of tests above, and 13312 once failed to bring USB up, so there is not much more to take from
  it.

#### waterfall on the Communicator

- `waterfall` did not start on the Communicator, as an app or standalone: `ValueError` from
  `framebuf.FrameBuffer` in `gnuradio/qtgui.py`.
- Its rows take 130 of the 142-pixel panel's 124, which left a plot of no height. `spectrum`
  started, with 6 pixels of plot under each label.
- Now `_layout.fit()` puts plots that would get less than 30 pixels beside the rows, using the
  panel's width. Displays with room keep the stack.

#### Wrong colours

- Colours were wrong, and nothing said so. The extension looked for the board's Kconfig fragment
  under a wrong name, because `BOARD_QUALIFIERS` has no leading slash, so `CONFIG_LV_COLOR_16_SWAP`
  was missing.
- The panel worked, in the wrong colours.
- A missing fragment now fails configure.

#### esdr.init() during a capture

`esdr.init()` with a capture running never returns. It waits for the radio's lock, which the
running ring holds, and Ctrl-C cannot reach it: the REPL goes silent. The standalone app has the
same code. Not fixed: stop the capture first.

#### os.rename()

The port's `os.rename()` cannot work. `zephyr_fs_make_path()` returns one shared buffer, so both
names are the second one and it fails with ENOENT. The standalone app does the same. Not fixed.

#### Long prints

Long prints lose their middle. `uart_poll_out()` on CDC-ACM discards what does not fit its TX
buffer unless flow control is on, and the REPL's output goes that way. The standalone app does the
same. Not fixed: with flow control, a print with no host attached could block for good.

### Memory rules

The rules behind these three are in [Code placement](../../dev/code-placement.md).

#### PHY code with the cache off

- The ROM calls PHY code with the cache off. With `phy`'s code in PSRAM, a reboot with the radio up
  ended in a double exception (reset reason 16, not the software reset's 12).
- The fault was an illegal instruction in `ram_chip_i2c_readReg`, on the way down in
  `rtc_clk_cpu_set_to_default_config`.
- This placed blob code in internal RAM, and `test_reset_was_clean` watches for it.

#### Atomics in PSRAM

Atomics in PSRAM are not atomic (`hello atomic`). Local Zephyr fix.

#### Flash access from a PSRAM stack

No flash access from a PSRAM stack: the app's `main()` raced the loader's `app_usb_init()` and ran
MCUboot's image check on its PSRAM stack. Double fault; the board hung after some app switches.

## Zephyr changes

Commits on the fork's `zsdr` branch, which `west.yml` pins, on top of the SMP port. They are
candidates for upstream Zephyr:

- exec alias;
- llext repackage dependency;
- NCM/ECM unregister before init;
- Xtensa GLOB_DAT addend;
- alignment padding;
- PSRAM atomics (two commits);
- shared object region alignment.

### For modules

- The modules add `CONFIG_LLEXT_REGION_HEAPS` with `LLEXT_MEM_TEXT_ALT` (`subsys/llext`).
- `CONFIG_ESP32_WIFI_NET_ALLOC_SPIRAM` moves to `soc/espressif/common/Kconfig.spiram`, because it
  also serves the network stack without Wi-Fi.

### For unloading

- `drivers/wifi/esp32`: `esp32_wifi_shutdown()` (public header `zephyr/drivers/wifi/esp_wifi/esp_wifi.h`),
  the driver's stop path: disconnect, work cancelled, interface down, `esp_wifi_stop()` and a wait for
  the stopped event, `esp_wifi_deinit()`, a shutdown flag after which `esp_event_post()` fails, a
  sentinel to the event queue and `k_thread_join()` of the event task. The driver's IPv4 `net_mgmt`
  callback is added at init and removed there, not a static handler. The vendor's driver had no
  stop path; the function is upstreamable as it stands (a driver that cannot start again, which is
  the point of a loadable extension).
- `settings_deregister()`, the inverse of `settings_register()`.
- On the hal fork, the S3 adapter's interrupt bookkeeping and release
  ([Interrupts of the blob](../multiapp-internals-mechanism.md#interrupts-of-the-blob-hal-fork)).

### For the display

- `arch/xtensa/core/elf.c` takes a pointer one past the end of a section
  ([A pointer past a section](#a-pointer-past-a-section)).
- LVGL's source lists move to `modules/lvgl/sources.cmake`, in the same order, so that an
  app can build LVGL its own way.

### On the MicroPython fork

The port's source lists move to `ports/zephyr/sources.cmake`, for `micropython.cmake` to use.

### For the ESP32-S31

Two more, both in the pinned `zsdr` with the S31's support itself:

- `CONFIG_LLEXT_REGION_HEAPS` depends on `CONFIG_LLEXT_HEAP_DYNAMIC` alone (the exec alias is
  Xtensa's), part of the region heaps commit.
- `arch/riscv/core/elf.c` checks `R_RISCV_JAL` against the J type's +-1 MiB instead of the 2 GiB of
  an `auipc` pair, which let a jump between regions too far apart through.

## Risks

- Extension code cannot run while flash is written (cache off): interrupt handlers and code that
  runs then stay in the loader.
- Unloading passed the 100-cycle soak ([The soak](../multiapp-internals-mechanism.md#the-soak)), but: a thread of an app that no
  hook ended is aborted, which can leave a loader lock held; a module whose down hook refuses
  reboots; the blobs' PSRAM buffers are not in a private arena, so a leak there shows only as the
  shared heap shrinking.
- The local Zephyr commits above, until upstream.
- link throughput between two boards is untested.
- A hal update can change what the Wi-Fi driver needs. A renamed source fails the build and a
  missing symbol fails the loader's link, but `wifi.cmake`'s list and definitions are ours to keep in
  step.
- The host's write cache: files copied onto the drive reach the flash only when the host writes them
  out, which ejecting guarantees. `multiapp run` reminds of it in a drive boot.

### USB that stops answering

- USB has stopped answering twice on the board, and this has not been explained.
- The first time was a `wpan` boot idle after a shell session: no shell output and failed control
  requests for at least 6 minutes, with no reset from the liveness watchdog.
- The second was a drive boot with no app or radio, after 12 idle hours. A standalone `rfprobe` has
  shown the same symptom.
- The second time, the chip answered normally over its UART, but its USB failed to enumerate even
  in ROM mode, with none of this image running, until a later replug.
- So the USB path or the chip's USB pins are involved, not only the image. A reset through the
  board's UART bridge recovered it after that.
