# multiapp internals: radio in modules, measurements

<!-- nav-start -->
Previous: [multiapp internals: measurements](multiapp-internals-measurements.md) · Up: [multiapp internals: measurements](multiapp-internals-measurements.md) · Next: [multiapp internals: MicroPython, measurements](multiapp-internals-micropython-measurements.md)
<!-- nav-end -->

Bench logs of multiapp's radio as loadable modules on an ESP32-S3 board (N16R8), and of the older design with the radio in the loader on the XIAO. Read it for the throughput, loss and boot-time figures behind [multiapp internals](multiapp-internals.md). Every value is {term}`measured` (M) unless it says otherwise.

## Summary

Only the unload soak records its date. The entries run from the current design to the older one.

| Quantity | Value | Board | Entry |
| --- | --- | --- | --- |
| `vrt_49_2` over NCM, bytes on the host's interface | 780, 796, 788 kB/s (M); standalone 788 kB/s | ESP32-S3 (N16R8) | [Radio in modules](#radio-in-modules) |
| `wpan` C6 to S3, 800 frames | 799, 798, 799 received (M) | ESP32-S3 (N16R8) | [Radio in modules](#radio-in-modules) |
| `osmosdr` `test-in` | 893 kB/s (M) | ESP32-S3 (N16R8) | [osmosdr](#osmosdr-in-modules) |
| Kernel start to the app's `main()` | 177 ms (`capture`) to 238 ms (`link`), 386 ms (`wifitest`) (M) | ESP32-S3 (N16R8) | [App switches and boot time](#app-switches-and-boot-time) |
| Join, ping, scan on a WPA2 access point | works; 100 of 100 pings to the gateway (M) | ESP32-S3 (N16R8) | [wifitest](#wifitest) |
| Unload soak, 100 cycles of `wifitest` and `rfprobe` | 100 of 100 passed, no reboot, about 6 s a cycle (M) | DevKitC (ESP32-S3) | [Unload soak on the DevKitC, 2026-11-24](#unload-soak-on-the-devkitc-2026-11-24) |
| `vrt_49_2` over NCM, radio in the loader | 947 kB/s (M); standalone 968 kB/s | XIAO ESP32S3 | [Radio in the loader, older design](#radio-in-the-loader-older-design) |
| `osmosdr` `test-in`, radio in the loader | 1154 kB/s (M), a different port | XIAO ESP32S3 | [Radio in the loader, older design](#radio-in-the-loader-older-design) |

## Radio in modules

**Setup.** An ESP32-S3 board (N16R8) behind a USB hub, which limits bulk transfers to about 890 kB/s, on the production image. The right column is the same app built standalone with the Wi-Fi driver, on the same bench. The XIAO has built this loader, not run it; its runs are in [the display log](multiapp-internals-display-measurements.md#xiao-with-display) and in [Radio in the loader, older design](#radio-in-the-loader-older-design).

| Test | Modules | Standalone with driver |
| --- | --- | --- |
| `vrt_49_2` over NCM (bytes on the host's interface) | 780, 796, 788 kB/s | 788 kB/s |
| `wpan` C6 to S3, 800 frames on channels 11, 15, 20, 25 | 799, 798, 799 | 799 |
| `wpan` S3 to C6, 800 frames | 794, 799, 800 | 799 |
| `wpan` S3 sends, ACK requested, 200 frames | 197, 196, 197 | 196 |
| `wpan` C6 sends, S3 ACKs, 1600 frames on channels 15, 20 | 1599, 1599 | not on this script |
| `link` QAM decode, qpsk to 4096qam | 10567 to 14657 us | 10414 to 14279 us |
| `link` QAM build, qpsk to 4096qam | 5661 to 9361 us | 5423 to 8883 us |

- The plain frames lost were on channels 20 and 25, which are busy here.
- With or without modules, a batch of 50 frames asking for an ACK usually misses one, as a missing ACK or a transmit error (-5). That has not been looked into.

### osmosdr in modules

`esdr_usb`, each test from a fresh boot:

- `test-in` 893 kB/s.
- Receive at 250 kS/s 8 bit and 125 kS/s 16 bit with 0 gaps and 0 overflows.
- 1.26 M samples transmitted with none dropped.
- 250 kS/s 16 bit overflows as it does with the driver: it exceeds this link.
- Ring 10.7 to 11.3 cycles per pair, and 11.3 to 12.3 at 32x, varying from run to run with or without modules.

### capture and rfprobe

- `capture`'s survey: 0 failed.
- `rfprobe`: tune, gain, tone and receive work.
- `probe temp` returns -ENOTSUP, because the loader has no temperature sensor driver.

### wifitest

The Wi-Fi module on its own PHY, on a WPA2 access point on channel 6 at -44 dBm:

- It joins and gets IPv4 by DHCP and IPv6 by router advertisement.
- The board's pings to the gateway: 100 of 100, the replies sampled taking 4 to 11 ms.
- A host's pings to the board: 160 of 160, at 56 and 1000 bytes, up to about 240 ms round trip (not looked into; Wi-Fi power save is a likely cause).
- Leaving and rejoining works, and so does a reboot with the link up (reset reason 12).
- 10 scans in a row found 13 to 16 access points.
- Updating the image and the volume with the link up and pings running: both confirmed, reset reason 12, 119 of 120 pings answered over about the first 6 s of each.
- `sample.esp_sdr.multiapp.wifi.hil` passes; it scans, since joining needs credentials.

After an abrupt reset the access point still has the board associated:

- The first join fails with status 1 in 1.2 s, and the next one works (4 of 4).
- After `wifi disconnect` the first join works (3 of 3).
- An app should try again. Not compared with a standalone image.

### App switches and boot time

- 56 app switches on the image with Wi-Fi scanning, 28 more on the final one, each into the requested app, all with reset reason 12 (a software reset).
- DFU with the ring running.
- The liveness watchdog fires with its feeder suspended, and the next boot falls back to the drive.
- A drive boot loads no module and starts no radio thread.
- From the kernel's start to the app's `main()`, with its modules loaded and the PHY calibrated: 177 ms (`capture`) to 238 ms (`link`), 386 ms for `wifitest`.
- `link bench`'s float loop and power sum are 1.4 and 1.9 times slower than standalone. This is the shell on CPU 0 ([Radio in the loader, older design](#radio-in-the-loader-older-design)).

## Unload soak on the DevKitC, 2026-11-24

**Setup.** The DevKitC, driven by `tmp/coex/t6soak.py` over the CDC-ACM shell, 100 cycles. Each cycle runs `multiapp run wifitest`, join, `multiapp run rfprobe`, `probe rx 1024`, the matrix and `multiapp info`. The design is in [The soak](multiapp-internals-mechanism.md#the-soak).

- 100 of 100 cycles passed, no reboot, every join on the first try, about 6 s a cycle (M).
- Every heap (kernel, `module_heap`, the high region, PSRAM code and data) ended at the same free and largest block it had after the first cycle (M).
- The MAC row sat on CPU 0 line 0 while Wi-Fi ran, and the Wi-Fi sources were parked after each unload (M).
- Switches into and out of `coex` (a `BANK2` flip) also stay in place, and the bank-2 heap is back to the same use (M).
- A ring right after such a switch had its windows 91 % of the time, with no failure (M).

## Radio in the loader, older design

**Setup.** The XIAO, with the radio in the loader. The display log compares its own figures with this entry's 1154 kB/s.

### wpan

Against the C6 (`interop.py`, 100 frames of 100 bytes), on channels 11, 15, 20 and 25:

- 100 of 100 frames each way.
- 50 of 50 ACKs.

### vrt_49_2

- 947 kB/s of VITA 49.2 over NCM (standalone 968 kB/s).
- `vrt_tx.py` passes as standalone.

### osmosdr in the loader

`esdr_usb`:

- `test-in` 1154 kB/s.
- Receive at 250 kS/s (8 and 16 bit) without overflow or gaps.
- 1.25 M samples transmitted with none dropped.
- Ring at 13.3 of 15 cycles per pair.

### link

- QAM build and decode within 1 to 4 % of standalone.
- FFT and RS the same.
- OFDM test frame 5583 us (standalone 5589).
- `link bench`'s float loop and power sum are 1.4 and 2.1 times slower: the shell runs them on CPU 0 here, CPU 1 standalone (not isolated).
- PSRAM reads miss the cache once, then match internal RAM.
- Not tested: a link between two boards.

### App switches and DFU

- 48 app switches, each into the requested app.
- All six apps run from their files with the same results.
- DFU while the ring runs.

### The volume

- `west dfu --storage` reads back byte for byte (DFU upload), and fsck.vfat is clean.
- Copying through the drive runs at about 63 kB/s (every 4 KiB page erased and rewritten). Files read back identical after a remount and run after ejecting.
- `west dfu --esptool --storage` writes MCUboot, image and volume in 27 s.
- A loader built with one Kconfig value changed refuses the old files.
- The desk check `sample.esp_sdr.multiapp.hil` passes ([Testing](../dev/testing.md)).

## See also

- [Measurements summary](multiapp-internals-measurements.md): all three logs in one table.
- [multiapp internals](multiapp-internals.md): the design these runs check.
- [Testing](../dev/testing.md): the desk checks named above.

<!-- nav-start -->
Previous: [multiapp internals: measurements](multiapp-internals-measurements.md) · Up: [multiapp internals: measurements](multiapp-internals-measurements.md) · Next: [multiapp internals: MicroPython, measurements](multiapp-internals-micropython-measurements.md)
<!-- nav-end -->
