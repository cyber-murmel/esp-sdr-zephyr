## Zephyr changes

Commits on the fork's `zsdr` branch, which `west.yml` pins, on top of the SMP port. They are candidates for upstream Zephyr:

- exec alias;
- llext repackage dependency;
- NCM/ECM unregister before init;
- Xtensa GLOB_DAT addend;
- alignment padding;
- PSRAM atomics (two commits);
- shared object region alignment.

### For modules

- The modules add `CONFIG_LLEXT_REGION_HEAPS` with `LLEXT_MEM_TEXT_ALT` (`subsys/llext`).
- `CONFIG_ESP32_WIFI_NET_ALLOC_SPIRAM` moves to `soc/espressif/common/Kconfig.spiram`, because it also serves the network stack without Wi-Fi.

### For unloading

- `drivers/wifi/esp32`: `esp32_wifi_shutdown()` (public header `zephyr/drivers/wifi/esp_wifi/esp_wifi.h`), the driver's stop path: disconnect, work cancelled, interface down, `esp_wifi_stop()` and a wait for the stopped event, `esp_wifi_deinit()`, a shutdown flag after which `esp_event_post()` fails, a sentinel to the event queue and `k_thread_join()` of the event task.
- The driver's IPv4 `net_mgmt` callback is added at init and removed there, not a static handler. The vendor's driver had no stop path; the function is upstreamable as it stands (a driver that cannot start again, which is the point of a loadable extension).
- `settings_deregister()`, the inverse of `settings_register()`.
- On the hal fork, the S3 adapter's interrupt bookkeeping and release ([Interrupts of the blob](../multiapp-internals-mechanism.md#interrupts-of-the-blob-hal-fork)).

### For the display

- `arch/xtensa/core/elf.c` takes a pointer one past the end of a section ([A pointer past a section](#a-pointer-past-a-section)).
- LVGL's source lists move to `modules/lvgl/sources.cmake`, in the same order, so that an app can build LVGL its own way.

### On the MicroPython fork

The port's source lists move to `ports/zephyr/sources.cmake`, for `micropython.cmake` to use.

### For the ESP32-S31

Two more, both in the pinned `zsdr` with the S31's support itself:

- `CONFIG_LLEXT_REGION_HEAPS` depends on `CONFIG_LLEXT_HEAP_DYNAMIC` alone (the exec alias is Xtensa's), part of the region heaps commit.
- `arch/riscv/core/elf.c` checks `R_RISCV_JAL` against the J type's +-1 MiB instead of the 2 GiB of an `auipc` pair, which let a jump between regions too far apart through.

## Risks

- Extension code cannot run while flash is written (cache off): interrupt handlers and code that runs then stay in the loader.
- Unloading passed the 100-cycle soak ([The soak](../multiapp-internals-mechanism.md#the-soak)), but: a thread of an app that no hook ended is aborted, which can leave a loader lock held; a module whose down hook refuses reboots; the blobs' PSRAM buffers are not in a private arena, so a leak there shows only as the shared heap shrinking.
- The local Zephyr commits above, until upstream.
- link throughput between two boards is untested.
- A hal update can change what the Wi-Fi driver needs. A renamed source fails the build and a missing symbol fails the loader's link, but `wifi.cmake`'s list and definitions are ours to keep in step.
- The host's write cache: files copied onto the drive reach the flash only when the host writes them out, which ejecting guarantees. `multiapp run` reminds of it in a drive boot.

### USB that stops answering

- **Problem.** USB has stopped answering twice on the board, and this has not been explained.
- **Symptom, first time.** A `wpan` boot idle after a shell session: no shell output and failed control requests for at least 6 minutes, with no reset from the liveness watchdog.
- **Symptom, second time.** A drive boot with no app or radio, after 12 idle hours. A standalone `rfprobe` has shown the same symptom. The chip answered normally over its UART, but its USB failed to enumerate even in ROM mode, with none of this image running, until a later replug.
- **Conclusion.** So the USB path or the chip's USB pins are involved, not only the image.
- **Recovery.** A reset through the board's UART bridge recovered it after that. The cause is open.
