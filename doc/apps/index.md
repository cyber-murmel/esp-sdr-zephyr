# Apps

<!-- nav-start -->
Previous: [Error correction](../modem/fec.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Web flasher](flasher.md)
<!-- nav-end -->

Part 4 puts the earlier parts to work: the radio, its sample paths and the modems of
[Modulation and coding](../modem/index.md) become apps you build, flash and drive from a host.
Each app is a Zephyr application in `apps/<name>`; several also run inside
[multiapp](../../apps/multiapp/README.rst) on the ESP32-S3 and the ESP32-S31.

Every app page follows one layout: Overview, Hardware, Building and flashing, Usage, Output
format, Measurements, Limitations and See also, each where the app has content for it.

Three apps have a page with their design and measurement log, right after the app:
[multiapp internals](multiapp-internals.md), [ubertooth internals](ubertooth-internals.md) and
[pcap internals](pcap-internals.md). [WHY2025 badge](why2025.md) follows micropython and takes a
badge with its stock image to MicroPython from the release images and back.
[MCH2022 badge](mch2022.md) follows mch2022_coproc and covers the badge's RP2040 firmware and its <!-- term-ok -->
FPGA accelerator.

The `samples/` directory holds [code samples](#code-samples), small programs to read and copy, and
`tests/bench/` holds bench apps; neither is a release app. This page lists the apps and holds what they share: building, DFU updates, USB access, the shell
conventions and debugging.

## Apps by group

One line per app, in the reading order of this part.

### Bench apps

The Wi-Fi, ESP-NOW and SDR coexistence bench is the multiapp `coex` extension; results in [Coexistence](../radio/coexistence.md).
These apps are built under `tests/bench/` ([Testing: bench apps](../dev/testing-bench.md)), not released.
`wpan` (under Protocols) and `c6_selftest` (a boot check of the P4 board's C6, no README, so no row) belong
to them too.

| App | What it does |
| --- | --- |
| [rfprobe](../../tests/bench/rfprobe/README.rst) | Bench probe: tuning, tones, registers |
| [rxbench](../../tests/bench/rxbench/README.rst) | How fast UDP reaches the ESP32-S31 CoreBoard's gigabit Ethernet through the MAC driver's receive hook, past the network stack |
| [ptp_chain](../../tests/bench/ptp_chain/README.rst) | The offset between the IEEE 1588 hardware clocks of two ESP32-S31 CoreBoards on a direct gigabit link, from MAC timestamps |

### Streaming

| App | What it does |
| --- | --- |
| [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst) | VITA 49.2 RX and TX over USB (CDC-NCM) |
| [osmosdr](../../apps/osmosdr/README.rst) | HackRF-style USB SDR for GNU Radio and gqrx |
| [osmosdr serial](../../apps/osmosdr/doc/serial.rst) | The same over USB-Serial-JTAG, UART or SDIO; on the WHY2025 badge's C6 gapless 80 MS/s receive |
| [osmosdr on the P4](../../apps/osmosdr/doc/p4.rst) | The WHY2025 badge's P4 as a USB high-speed osmosdr device, its C6 running `osmosdr-serial` behind it |
| [osmosdr (ESP32-S31)](../../apps/osmosdr/doc/s31.rst) | The ESP32-S31 as a USB high-speed osmosdr device, its own radio up to 20 MS/s |
| [vrt_49_2](../../apps/vrt_49_2/README.rst) | The ESP32-S31 CoreBoard as one half duplex VITA 49.2 radio on gigabit Ethernet: gapless receive up to 40 MS/s and the DAC streamed from the host (`vrt_tx`, SoapySDR) in one image, one at a time, one subscriber on UDP 4992; a switch takes milliseconds; protocol in [Transmit stream](../dev/txs.md) |
| [chancap](../../apps/chancap/README.rst) | One capture per packet per channel of a grid, as VITA 49.2 over USB |
| [lora](../../apps/lora/README.rst) | The T3-S3's SX1280 as a reference 2.4 GHz LoRa transmitter, recorded by a second S3 (ESP32-S3-DevKitC, or the T3-S3's own) through the gapless ring; host tool `lora_cap.py` |

### Code samples

Each directory in `samples/` shows one API in a few hundred lines, written to be copied. Samples
do not ship in releases (the [Web flasher](flasher.md) does not list them); twister builds them in CI
(`sample.yaml`), and you build one yourself as its README says.

| Sample | Shows | Chips | Starts |
| --- | --- | --- | --- |
| [capture](../../samples/capture/README.rst) | The snapshot API: a fixed survey of Wi-Fi channels, rates and filters | ESP32-S3, C6, C5, S31, ESP32 | At boot; prints numbers and a text spectrum on the console |
| [tx_tone](../../samples/tx_tone/README.rst) | The transmit API (`esp_sdr_tx.h`): a steady tone into a load | ESP32-S3, S31 | At boot, only with `CONFIG_TX_TONE_ENABLE=y` |
| [usb_bulk_iq](../../samples/usb_bulk_iq/README.rst) | The gapless receive ring over a vendor USB bulk endpoint | ESP32-S3 | At boot; `tools/iq_read.py` reads the stream |
| `samples/fpga_demo` | The MCH2022 badge's FPGA: the link, graphics, the DSP chain, the badge's radio; no README, see [MCH2022 badge](mch2022.md) | ESP32 (MCH2022) | A shell on the console |

### Protocols

| App | What it does |
| --- | --- |
| [link](../../apps/link/README.rst) | QAM or OFDM packet link |
| [wpan](../../tests/bench/wpan/README.rst) | 802.15.4 test shell (bench app, `tests/bench/wpan`) |
| [zstack](../../apps/zstack/README.rst) | Zigbee coordinator with the Z-Stack ZNP serial protocol |
| [ubertooth](../../apps/ubertooth/README.rst) | Ubertooth One image for the upstream host tools; design in [ubertooth internals](ubertooth-internals.md) |
| [pcap](../../apps/pcap/README.rst) | The WHY2025 badge's P4 decodes its C6's bursts into pcapng for Wireshark; design in [pcap internals](pcap-internals.md) |

### Platform

| App | What it does |
| --- | --- |
| [multiapp](../../apps/multiapp/README.rst) | One image that runs the others; design in [multiapp internals](multiapp-internals.md) |
| [micropython](../../apps/micropython/README.rst) | MicroPython REPL on USB, toward GNU Radio flowgraphs |
| [mch2022_coproc](../../apps/mch2022_coproc/README.rst) | Firmware for the MCH2022 badge's RP2040: all the stock one does, with its UARTs on DMA and a bulk link to the ESP32; design in [MCH2022 badge](mch2022.md) <!-- term-ok --> |
| `apps/c6_bootstrap` | The ESP32-P4-Function-EV-Board's P4 installs an ESP32-C6 image through the C6's esp-hosted-mcu firmware (its OTA requests over SDIO); no README <!-- term-ok --> |

`lib/app_common` is not an app: it holds what the apps share, USB with DFU, watchdogs, crash records
and the `usj` shell command.

## Apps per chip

`yes` means the app builds and runs on that chip; `yes, m` means it also runs as an extension
inside multiapp there. A board name says where the chip sits. What each chip can do with samples
is in [Samples in and out](../samples/index.md).

| App | App type | ESP32-S3 | ESP32-C6 | ESP32-C5 | ESP32 | ESP32-S31 | ESP32-P4 | RP2040 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| capture | {term}`standalone` | yes, m | yes | yes | MCH2022 | yes, m | | |
| rfprobe | {term}`standalone` | yes, m | yes | yes | | yes, m | | |
| tx_tone | {term}`standalone` | yes | | | | yes | | |
| rxbench | N/A | | | | | yes | | |
| ptp_chain | N/A | | | | | yes | | |
| vrt_49_2 | {term}`radio interface` | yes, m | | | | | | |
| osmosdr | {term}`radio interface` | yes, m | | | | | | |
| osmosdr serial | {term}`radio interface` | | yes, also WHY2025 | yes | MCH2022 | | | |
| osmosdr (ESP32-P4) | {term}`radio interface` | | | | | | WHY2025 | |
| osmosdr (ESP32-S31) | {term}`radio interface` | | | | | yes, m | | |
| vrt_49_2 (ESP32-S31) | {term}`radio interface` | | | | | yes | | |
| chancap | {term}`host-assisted` | yes | | | | | | |
| usb_bulk_iq | {term}`radio interface` | yes | | | | | | |
| link | {term}`standalone` | yes, m | | | | | | |
| wpan | {term}`standalone` | yes, m | yes | | | | | |
| zstack | {term}`standalone` | | yes | | | | | |
| ubertooth | {term}`host-assisted` | yes | | | | | | |
| pcap | {term}`host-assisted` | | | | | | WHY2025 | |
| multiapp | N/A | yes | | | | yes | | |
| micropython | {term}`standalone` | yes, m | | yes | MCH2022 | VIEWE | WHY2025 | |
| mch2022_coproc | N/A | | | | | | | MCH2022 |
| fpga_demo | N/A | | | | MCH2022 | | | |
| c6_bootstrap | N/A | | | | | | EV board | |

- The app type ({term}`standalone`, {term}`host-assisted` or {term}`radio interface`) is set by what the
  app's main use needs; see [Operating modes](../samples/modes.md). N/A: the app is no radio app.
  `pcap` can also log without a host.
- The WHY2025 badge's C6 builds `osmosdr-serial` with its gapless 80 MS/s receive by default; on
  that badge `pcap` and `osmosdr` on the P4 use it as their radio.
- The ESP32 of the MCH2022 badge takes snapshots only.
- On the ESP32-S31, `micropython` runs on the VIEWE board's display.

## Building and flashing

Released images need no build: the [Web flasher](flasher.md) writes them from the browser.

Each app's page has its build commands. What they have in common:

### Sysbuild and MCUboot

- Every ESP32-S3 app needs `west build --sysbuild` (MCUboot, USB DFU); the samples (`samples/capture`, `samples/tx_tone`, `samples/usb_bulk_iq`) do not.
- Every ESP32-S31 app (the CoreBoard's and the VIEWE board's) is built with `west build --sysbuild` too;
  only `samples/tx_tone` is a plain build; `samples/capture` is sysbuild there (its `sample.yaml`).
- On the ESP32-S31, MCUboot sits at 0x2000 and verifies ED25519. The image is signed with MCUboot's public
  development key (`root-ed25519.pem` in its tree). `-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>` names another key.
- On the ESP32-S31, `west flash` writes MCUboot at 0x2000 and the signed image at 0x20000.
- The release's ESP32-S31 `merged.bin` holds both and goes to 0x0. `apps/multiapp`'s also holds the FAT volume,
  and is padded with 0xFF over 0x7b0000 and 0x7e0000: it erases the crystal calibration, so calibrate again after it.
- `osmosdr` (ESP32-S31) and `rfprobe` keep the calibration in `storage_partition` at 0x7b0000 (0xfb0000 until v0.4.0-rc1).
- Most ESP32-S31 apps share one MCUboot image and `apps/multiapp`'s flash layout
  (`lib/app_common/sysbuild/mcuboot_s31.cmake`, `Kconfig.s31`, `lib/app_common/dts/partitions_s31.dtsi`).
- That layout is Espressif's 8 MB table with two 3840 KiB slots. It adds a 16 KiB `calibration` partition at
  0x7e0000 and the FAT volume at 0x800000.
- Two apps do not include `mcuboot_s31.cmake`, their own `sysbuild.cmake` sets MCUboot up: `apps/multiapp` and
  `apps/micropython`.
- `apps/multiapp` has its own signing key option (`lib/app_common/sysbuild/Kconfig.signing`).
- `apps/micropython` on the VIEWE board uses `sysbuild/mcuboot_p4.overlay` and `lib/app_common/dts/partitions_p4.dtsi`. That is the
  same 8 MB table without the `calibration` partition, so its MCUboot image differs from the others'.
- A software reset of the ESP32-S31 resets the CPUs only (`lib/app_common/src/reboot_s31.c`).
- A plain build of an existing sysbuild directory fails with a cached-source mismatch.
- Kconfig values passed with `-D` stay in the CMake cache: an old override (for example
  `-Dlink_CONFIG_APP_SPS=8`) persists until set again.

### Chip and board configuration

Zephyr applies two layers of an app's configuration:

| Files | Holds | Example |
| --- | --- | --- |
| `socs/<soc>_<cpu cluster>.conf` and `.overlay` | what the app needs on every board with that chip | `socs/esp32s3_procpu.conf` for the XIAO ESP32S3 and the Communicator |
| `boards/<board>.conf` and `.overlay` | what one board adds | |

The ESP32-S3 apps put their shell on a USB CDC-ACM port with
`lib/app_common/dts/s3_cdc_shell.dtsi`.

### Badges

#### Hackaday Communicator

- The badge has a reset button but no boot button.
- When no app answers `usj` any more, ROM download mode needs test pad TP1 (IO0) shorted to
  ground while pressing reset.
- A sysbuild `west flash` over its USB-Serial-JTAG does work for the first install, before an app
  owns OTG.

#### WHY2025 badge's ESP32-C6

- From the stock image to MicroPython with the release images, with backups of both chips and
  the way back: [WHY2025 badge](why2025.md).
- The ESP32-C6 (`why2025_badge/esp32c6/hpcore`) reaches USB-C port J8 only while the ESP32-P4
  drives its GPIO2 high.
- With `apps/micropython` on the P4, `west dfu --c6` hands the port over for a while
  (`esdr.usb_to_c6()`) and flashes the C6.
- Otherwise run a P4 image built with `CONFIG_WHY2025_BADGE_USB_TO_C6=y` and without esp-hosted
  (which resets the C6), then flash the C6 over J8 with `west flash`.
- The badge's other quirks (the P4's flash, the backlights, the LoRa module) are in
  [Chip notes](../dev/chips.md).

```{include} _index/01-dfu-updates.md
```

## USB IDs and host access

- The apps share the USB IDs 2fe3:0005. The sample `samples/usb_bulk_iq` has its own, 2fe3:0006, which `west dfu`
  does not find (the udev rules below match the vendor id, so they cover it).
- `west dfu` finds only 2fe3:0005 (app) and 2fe3:ffff (DFU).
- [ubertooth](../../apps/ubertooth/README.rst) says `dfu.py` also knows its Ubertooth ID 1d50:6002.
- Host udev rules match USB product IDs: a build with a new PID cannot be opened (or
  DFU-detached) until a rule covers it.
- [ubertooth](../../apps/ubertooth/README.rst) presents the Ubertooth's IDs by default; its page
  lists them and their udev rule.
- A shell port serves one process: a host tool holding it (such as a running `link_perf.py run`)
  makes another tool's open of the same board fail.

Without root, the host needs udev rules for the board (USB vendor 2fe3), for example in
`/etc/udev/rules.d/70-esp-sdr.rules`:

```
SUBSYSTEM=="usb", ATTRS{idVendor}=="2fe3", MODE="660", GROUP="plugdev", TAG+="uaccess"
SUBSYSTEM=="tty", ATTRS{idVendor}=="2fe3", MODE="660", GROUP="dialout", TAG+="uaccess"
ATTRS{idVendor}=="2fe3", ENV{ID_MM_DEVICE_IGNORE}="1"
ATTRS{idVendor}=="303a", ATTRS{idProduct}=="1001", ENV{ID_MM_DEVICE_IGNORE}="1"
```

The last line keeps ModemManager off the USB-Serial-JTAG (303a:1001): it probes a new port by
opening it, and a change of DTR and RTS there resets the chip, so an S3 handed over with `usj`
can restart into its app, which takes the port back.

On NixOS the same lines go into `services.udev.extraRules = '' ... '';`.
[vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst) has the network settings for its CDC-NCM link.

```{include} _index/02-shell-conventions.md
```

```{toctree}
:maxdepth: 1
:hidden:

flasher
capture
rfprobe
rfprobe/index
tx_tone
vrt_49_2/s3
osmosdr
osmosdr/index
osmosdr/serial
osmosdr/serial/index
osmosdr/p4
osmosdr/s31
vrt_49_2/index
chancap
chancap/index
lora
usb_bulk_iq
link
wpan
zstack
ubertooth
ubertooth-internals
pcap
pcap/index
pcap-internals
multiapp
multiapp/index
multiapp-internals
micropython
micropython/index
why2025
mch2022_coproc
mch2022
```

<!-- nav-start -->
Previous: [Error correction](../modem/fec.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Web flasher](flasher.md)
<!-- nav-end -->
