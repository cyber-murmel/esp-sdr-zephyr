The {term}`app type` is set by what the app's main use needs; the type of every app is in
[Apps](../../apps/index.md#apps-per-chip). "Headline" is the figure the app or its path is best
known for.

::::{tab-set}

:::{tab-item} Standalone

A {term}`standalone` app needs no host.

| Chip | Apps | Headline performance |
|---|---|---|
| ESP32 (MCH2022) | [capture](../../../samples/capture/README.rst), [micropython](../../../apps/micropython/README.rst) | snapshots at 80, 40 or 16 MS/s (S) [Snapshots](../../samples/snapshots.md#lengths-and-rates); MicroPython figures not measured |
| ESP32-S3 | [capture](../../../samples/capture/README.rst), [rfprobe](../../../tests/bench/rfprobe/README.rst), [link](../../../apps/link/README.rst), [wpan](../../../tests/bench/wpan/README.rst), [micropython](../../../apps/micropython/README.rst) | Scan 80 MS/s snapshots, 0.97 MS/s average (D) [details](#cmp-app-standalone-esp32-s3) |
| ESP32-C5 | [capture](../../../samples/capture/README.rst), [rfprobe](../../../tests/bench/rfprobe/README.rst), [micropython](../../../apps/micropython/README.rst) | snapshots at 80 to 4 MS/s, 16380 samples in 208 to 4098 us (M) [Snapshots](../../samples/snapshots.md#esp32-c5) |
| ESP32-C6 | [capture](../../../samples/capture/README.rst), [rfprobe](../../../tests/bench/rfprobe/README.rst), [wpan](../../../tests/bench/wpan/README.rst), [zstack](../../../apps/zstack/README.rst) | snapshots at 80 MS/s only (S) [Snapshots](../../samples/snapshots.md#esp32-c6); `wpan` and `zstack` figures not measured |
| ESP32-S31 | [capture](../../../samples/capture/README.rst), [rfprobe](../../../tests/bench/rfprobe/README.rst), [micropython](../../../apps/micropython/README.rst) (VIEWE) | snapshots at 80 to 4 MS/s; VIEWE display stream 8.4 to 9.8 MS/s (D) [Sample rates per board](../../samples/rates.md#derived-values) |
| ESP32-C6 behind P4 (WHY2025) | [micropython](../../../apps/micropython/README.rst) on the P4 | not measured |

**Details**

(cmp-app-standalone-esp32-s3)=
**ESP32-S3**

- Headline performance: Scan takes 80 MS/s snapshots, 0.97 MS/s average, or 0.81 MS/s with the display (D) [Sample rates per board](../../samples/rates.md#derived-values). `link` runs at the native 80 MS/s, throughput not measured. The 802.15.4 PHY takes about 40 of 60 cycles a sample (M) [IEEE 802.15.4](../../modem/ieee802154.md).

:::

:::{tab-item} Host-assisted

A {term}`host-assisted` app demodulates or decodes on the chip and the host completes it.

| Chip | Apps | Headline performance |
|---|---|---|
| ESP32 (MCH2022) | N/A | N/A |
| ESP32-S3 | [chancap](../../../apps/chancap/README.rst), [ubertooth](../../../apps/ubertooth/README.rst) | chancap: 8 channels of 2 MHz at 2 MS/s in real time on average (S) [details](#cmp-app-host-assisted-esp32-s3) |
| ESP32-C5 | N/A | N/A |
| ESP32-C6 | N/A | N/A |
| ESP32-S31 | N/A | N/A |
| ESP32-C6 behind P4 (WHY2025) | [pcap](../../../apps/pcap/README.rst) | 40-channel filterbank at 77 to 83 cycles a sample at 360 MHz (M) [details](#cmp-app-host-assisted-esp32-c6-behind-p4-why2025) |

**Details**

(cmp-app-host-assisted-esp32-s3)=
**ESP32-S3**

- Headline performance: chancap handles 8 channels of 2 MHz at 2 MS/s in real time on average (S) [chancap](../../../apps/chancap/README.rst). It sends about 250 kS/s of 16-bit captures over USB full speed. The ubertooth demodulator takes 53 of 60 cycles a sample on a 4 MS/s ring (M) [GFSK and Bluetooth LE](../../modem/gfsk.md).

(cmp-app-host-assisted-esp32-c6-behind-p4-why2025)=
**ESP32-C6 behind P4, WHY2025**

- Headline performance: the 40-channel filterbank takes 77 to 83 cycles a sample at 360 MHz (M) [Channelizer](../../modem/channelizer.md). The P4 bridge took the C6's whole link, 3.9 M samples/s kept, with 12 to 27 % of the P4's CPU to spare.

:::

:::{tab-item} Radio interface

A {term}`radio interface` moves raw sample streams to or from the host, with at most decimation
or interpolation. The apps are [vrt_49_2 on the ESP32-S3](../../../apps/vrt_49_2/doc/s3.rst),
[osmosdr](../../../apps/osmosdr/README.rst), [osmosdr serial](../../../apps/osmosdr/doc/serial.rst),
[osmosdr on the P4](../../../apps/osmosdr/doc/p4.rst), [osmosdr on the S31](../../../apps/osmosdr/doc/s31.rst)
and [vrt_49_2 on the S31](../../../apps/vrt_49_2/README.rst). Links to the host are in
[Host transports](../../samples/transports.md).

| Chip | Interface | Max receive rate and format | Max transmit rate and format |
|---|---|---|---|
| ESP32 (MCH2022) | UART through the RP2040 | framed 5 Mbaud 178.9 kS/s at 2 MS/s (M); CS8 (S) [details](#cmp-app-radio-interface-esp32-mch2022-uart-through-the-rp2040) | N/A: no transmit |
| ESP32 (MCH2022) | USB full speed bulk through the FPGA and the RP2040 | 449.6 kS/s at 2 MS/s, some 900 kB/s (M); CS8 (S) [details](#cmp-app-radio-interface-esp32-mch2022-usb-full-speed-bulk-through-the-fpga-and-the-rp2040) | N/A |
| ESP32 (MCH2022) | USB high speed, USB network, USB-Serial-JTAG, SDIO, Gigabit Ethernet | N/A | N/A |
| ESP32 (MCH2022) | Wi-Fi | not measured | N/A |
| ESP32-S3 | USB full speed bulk (osmosdr) | 250 kS/s of 16 bit for 60 s (M) [details](#cmp-app-radio-interface-esp32-s3-usb-full-speed-bulk-with-osmosdr) | 250 kS/s for 66 s without an underrun (M) [details](#cmp-app-radio-interface-esp32-s3-usb-full-speed-bulk-with-osmosdr); format not measured |
| ESP32-S3 | USB network, CDC-NCM (vrt_49_2) | raw snapshots 0.204 MS/s, not gapless (M) [details](#cmp-app-radio-interface-esp32-s3-usb-network-cdc-ncm-with-vrt-49-2) | 8-bit 400 kS/s, 100 % on air (M); format 8-bit items |
| ESP32-S3 | Wi-Fi | not measured | not measured |
| ESP32-S3 | USB high speed, USB-Serial-JTAG, UART, SDIO, Gigabit Ethernet | N/A: the apps own the full speed OTG port; no Ethernet [Sample rates per board](../../samples/rates.md) | N/A |
| ESP32-C5 | USB-Serial-JTAG | 250 kS/s of 8-bit I/Q for 60 s without an index jump (M) [Host transports](../../samples/transports.md#usb-serial-jtag) | 125 kS/s is reliable (M); 250 kS/s conflicts, about 239 kS/s delivered; CS8 (S) [details](#cmp-app-radio-interface-esp32-c5-usb-serial-jtag) |
| ESP32-C5 | Wi-Fi | not measured | not measured |
| ESP32-C5 | USB high speed, USB full speed, USB network, UART, SDIO, Gigabit Ethernet | N/A: no app, no Ethernet | N/A |
| ESP32-C6 | USB-Serial-JTAG | 250 kS/s of 8-bit I/Q, 125 kS/s of 16 bit (S) [Host transports](../../samples/transports.md#usb-serial-jtag) | 125 kS/s reliable (M); CS8 (S) [details](#cmp-app-radio-interface-esp32-c6-usb-serial-jtag) |
| ESP32-C6 | UART (WHY2025 badge, to the P4) | the same rates as USB-Serial-JTAG at 5 Mbaud (S) [Host transports](../../samples/transports.md#uart) | the same; CS8 (S) [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) |
| ESP32-C6 | SDIO (WHY2025 badge, to the P4) | 11.6 MB/s raw (M); 2 MS/s paced; 8-bit items above 250 kS/s [details](#cmp-app-radio-interface-esp32-c6-sdio-why2025-badge-to-the-p4) | 250 kS/s (M) [osmosdr on the P4](../../../apps/osmosdr/doc/p4.rst); format not measured |
| ESP32-C6 | Wi-Fi | not measured | not measured |
| ESP32-C6 | USB high speed, USB full speed, USB network, Gigabit Ethernet | N/A: its only USB port is USB-Serial-JTAG; no Ethernet | N/A |
| ESP32-C6 behind P4 (WHY2025) | USB high speed bulk through the P4 (osmosdr on the P4) | 2 MS/s gapless in 5 s runs at 4.0 MB/s, 8-bit items (M) [details](#cmp-app-radio-interface-esp32-c6-behind-p4-why2025-usb-high-speed-bulk-through-the-p4-osmosdr-bridge) | 250 kS/s forwarded to the C6 (S); SDIO from the P4 to the C6 250 kS/s (M); format not measured |
| ESP32-S31 | USB high speed bulk (osmosdr) | 20 MS/s for 300 s at 40.157 MB/s, 8+8 (M) [details](#cmp-app-radio-interface-esp32-s31-usb-high-speed-bulk-osmosdr-hs) | N/A: osmosdr is receive only [osmosdr](../../../apps/osmosdr/doc/s31.rst) |
| ESP32-S31 | Gigabit Ethernet (vrt_49_2) | 20 and 40 MS/s of 8+8, 80 MS/s of 4+4 (M) [details](#cmp-app-radio-interface-esp32-s31-gigabit-ethernet-vrt-49-2) | 20 MS/s clean, 40 MS/s marginal (M); iq8 (8+8) [details](#cmp-app-radio-interface-esp32-s31-gigabit-ethernet-vrt-49-2) |
| ESP32-S31 | Wi-Fi | not measured | not measured |
| ESP32-S31 | USB full speed, USB network, USB-Serial-JTAG, UART, SDIO | N/A: no app | N/A |

**Details**

(cmp-app-radio-interface-esp32-s3-usb-full-speed-bulk-with-osmosdr)=
**ESP32-S3: USB full speed bulk with osmosdr**

- Max receive rate and format: 500 kS/s of 8 or 4-bit I/Q gapless in 5 s runs (M) [osmosdr](../../../apps/osmosdr/README.rst).
- Max receive rate and format: 250 kS/s of 16 bit for 60 s (M). The capacity is 1.16 MB/s in (S) [Host transports](../../samples/transports.md#osmosdr-vendor-bulk).
- Max transmit rate and format: 250 kS/s for 66 s without an underrun (M). The capacity is 1.18 MB/s out (S).

(cmp-app-radio-interface-esp32-s3-usb-network-cdc-ncm-with-vrt-49-2)=
**ESP32-S3: USB network, CDC-NCM with vrt_49_2**

- Max receive rate and format: raw snapshots of 0.204 MS/s, not gapless (M) [vrt_49_2 on the ESP32-S3](../../../apps/vrt_49_2/doc/s3.rst).
- Max receive rate and format: 0.24, 0.32 and 0.48 MS/s at 16, 12 and 8 bit (S). About 1 MB/s (S).

(cmp-app-radio-interface-esp32-mch2022-uart-through-the-rp2040)=
**ESP32, MCH2022 badge: UART through the RP2040**

- Max receive rate and format: plain 2 Mbaud 89.1 kS/s, framed 5 Mbaud 178.9 kS/s at 2 MS/s (M) [MCH2022 badge](../../apps/mch2022.md). CS8 (S) [osmosdr serial](../../../apps/osmosdr/doc/serial.rst).

(cmp-app-radio-interface-esp32-mch2022-usb-full-speed-bulk-through-the-fpga-and-the-rp2040)=
**ESP32, MCH2022 badge: USB full speed bulk through the FPGA and the RP2040**

- Max receive rate and format: 449.6 kS/s at 2 MS/s, some 900 kB/s, USB's limit (M) [MCH2022 badge](../../apps/mch2022.md). With the link bitstream about 700 kB/s of osmosdr serial's blocks, which disagrees with that (M). CS8 (S) [osmosdr serial](../../../apps/osmosdr/doc/serial.rst).

(cmp-app-radio-interface-esp32-c5-usb-serial-jtag)=
**ESP32-C5: USB-Serial-JTAG**

- Max transmit rate and format: 125 kS/s is reliable (M) [Host transports](../../samples/transports.md#host-fed-transmit).
- Max transmit rate and format: 250 kS/s conflicts. It keeps up in [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) and starves with about 239 kS/s delivered in the C5 bench. CS8 (S) [osmosdr serial](../../../apps/osmosdr/doc/serial.rst).

(cmp-app-radio-interface-esp32-c6-usb-serial-jtag)=
**ESP32-C6: USB-Serial-JTAG**

- Max transmit rate and format: 125 kS/s is reliable, and about 10 % arrives late at 250 kS/s (M) [Host transports](../../samples/transports.md#host-fed-transmit). CS8 (S) [osmosdr serial](../../../apps/osmosdr/doc/serial.rst).

(cmp-app-radio-interface-esp32-c6-sdio-why2025-badge-to-the-p4)=
**ESP32-C6: SDIO to the P4 on the WHY2025 badge**

- Max receive rate and format: 11.6 MB/s raw, about 13 MB/s within a transfer (M) [Host transports](../../samples/transports.md#sdio).
- Max receive rate and format: 2 MS/s paced, and 2.5 MS/s leaves 3 % late.
- Max receive rate and format: 8-bit items above 250 kS/s.

(cmp-app-radio-interface-esp32-c6-behind-p4-why2025-usb-high-speed-bulk-through-the-p4-osmosdr-bridge)=
**ESP32-C6 behind P4, WHY2025: USB high speed bulk through the P4**

- Max receive rate and format: 2 MS/s gapless in 5 s runs at 4.0 MB/s, with 8-bit items above 250 kS/s (M) [osmosdr on the P4](../../../apps/osmosdr/doc/p4.rst). The C6 is gapless at 3.9 M pairs/s.
- Max receive rate and format: the P4 channelizer dropped nothing at 8 MB/s kept, 68 to 73 cycles a pair (M) [pcap internals](../../apps/pcap-internals.md), [Channelizer](../../modem/channelizer.md).

(cmp-app-radio-interface-esp32-s31-usb-high-speed-bulk-osmosdr-hs)=
**ESP32-S31: USB high speed bulk with osmosdr**

- Max receive rate and format: 20 MS/s for 300 s at 40.157 MB/s, 8+8 (M) [osmosdr](../../../apps/osmosdr/doc/s31.rst). The 8+8 format is derived from 40.157 MB/s at 20 MS/s (D).
- Max receive rate and format: a 128-word FIFO stopped the link at 16.384 MB/s. Every IN token in a refill got a NAK, so that setup failed (M) [Host transports](../../samples/transports.md#tx-fifo-sizing).

(cmp-app-radio-interface-esp32-s31-gigabit-ethernet-vrt-49-2)=
**ESP32-S31: Gigabit Ethernet with vrt_49_2**

- Max receive rate and format: 20 and 40 MS/s of 8+8 for 30 s, 0 lost (M) [vrt_49_2](../../../apps/vrt_49_2/README.rst).
- Max receive rate and format: 80 MS/s of 4+4 on the two-core image for 10 min, 0 lost (M). The one-core image loses 21 % at 80 MS/s and 31 % at 40 MS/s (M).
- Max transmit rate and format: 20 MS/s is clean and 40 MS/s marginal, over the test margin (M) [margin entry](../../dev/rate-measurements.md#transmit-over-ethernet-margin). The format is iq8, 8+8 [Transmit stream library](../../dev/txs.md).

:::

::::
