The {term}`app type` is set by what the app's main use needs; the type of every app is in
[Apps](../../apps/index.md#apps-per-chip). "Headline" is the figure the app or its path is best
known for.

::::{tab-set}

:::{tab-item} Standalone

A {term}`standalone` app needs no host.

| Chip | Apps | Headline performance |
|---|---|---|
| ESP32 (MCH2022) | [capture](../../../apps/capture/README.rst), [micropython](../../../apps/micropython/README.rst) | snapshots at 80, 40 or 16 MS/s (S) [Snapshots](../../samples/snapshots.md#lengths-and-rates); MicroPython figures TBD |
| ESP32-S3 | 6 apps [details](#cmp-app-standalone-esp32-s3) | Scan 80 MS/s snapshots, 0.97 MS/s average (D) [details](#cmp-app-standalone-esp32-s3) |
| ESP32-C5 | [capture](../../../apps/capture/README.rst), [rfprobe](../../../apps/rfprobe/README.rst), [micropython](../../../apps/micropython/README.rst) | snapshots at 80 to 4 MS/s, 16380 samples in 208 to 4098 us (M) [Snapshots](../../samples/snapshots.md#esp32-c5) |
| ESP32-C6 | 4 apps [details](#cmp-app-standalone-esp32-c6) | snapshots at 80 MS/s only (S) [Snapshots](../../samples/snapshots.md#esp32-c6); `wpan` and `zstack` figures TBD |
| ESP32-S31 | [capture](../../../apps/capture/README.rst), [rfprobe](../../../apps/rfprobe/README.rst), [micropython](../../../apps/micropython/README.rst) (VIEWE) | snapshots at 80 to 4 MS/s; VIEWE display stream 8.4 to 9.8 MS/s (D) [Sample rates per board](../../samples/rates.md#derived-values) |
| ESP32-C6 behind P4 (WHY2025) | [micropython](../../../apps/micropython/README.rst) on the P4 | TBD |

**Details**

(cmp-app-standalone-esp32-s3)=
**ESP32-S3**

- Apps: [capture](../../../apps/capture/README.rst), [rfprobe](../../../apps/rfprobe/README.rst), [coexbench](../../../apps/coexbench/README.rst), [link](../../../apps/link/README.rst), [wpan](../../../apps/wpan/README.rst), [micropython](../../../apps/micropython/README.rst)
- Headline performance: Scan 80 MS/s snapshots, 0.97 MS/s average, 0.81 MS/s with the display (D) [Sample rates per board](../../samples/rates.md#derived-values); `link` at the native 80 MS/s, throughput TBD; 802.15.4 PHY about 40 of 60 cycles a sample (M) [IEEE 802.15.4](../../modem/ieee802154.md)

(cmp-app-standalone-esp32-c6)=
**ESP32-C6**

- Apps: [capture](../../../apps/capture/README.rst), [rfprobe](../../../apps/rfprobe/README.rst), [wpan](../../../apps/wpan/README.rst), [zstack](../../../apps/zstack/README.rst)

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

- Headline performance: chancap: 8 channels of 2 MHz at 2 MS/s in real time on average, about 250 kS/s of 16-bit captures over USB full speed (S) [chancap](../../../apps/chancap/README.rst); ubertooth: demodulator 53 of 60 cycles a sample, 4 MS/s ring (M) [GFSK and Bluetooth LE](../../modem/gfsk.md)

(cmp-app-host-assisted-esp32-c6-behind-p4-why2025)=
**ESP32-C6 behind P4 (WHY2025)**

- Headline performance: 40-channel filterbank at 77 to 83 cycles a sample at 360 MHz; the P4 bridge took the C6's whole link, 3.9 M samples/s kept, with 12 to 27 % of the P4's CPU to spare (M) [Channelizer](../../modem/channelizer.md)

:::

:::{tab-item} Radio interface

A {term}`radio interface` moves raw sample streams to or from the host, with at most decimation
or interpolation. The apps are [stream](../../../apps/stream/README.rst),
[osmosdr](../../../apps/osmosdr/README.rst), [osmosdr_serial](../../../apps/osmosdr_serial/README.rst),
[osmosdr_bridge](../../../apps/osmosdr_bridge/README.rst), [osmosdr_hs](../../../apps/osmosdr_hs/README.rst)
and [vrt_49_2](../../../apps/vrt_49_2/README.rst). Links to the host are in
[Host transports](../../samples/transports.md).

| Chip | Interface | Max receive rate and format | Max transmit rate and format |
|---|---|---|---|
| ESP32 (MCH2022) | UART through the RP2040 | framed 5 Mbaud 178.9 kS/s at 2 MS/s (M) [details](#cmp-app-radio-interface-esp32-mch2022-uart-through-the-rp2040) | N/A: no transmit |
| ESP32 (MCH2022) | USB full speed bulk through the FPGA and the RP2040 | 449.6 kS/s at 2 MS/s, some 900 kB/s (M) [details](#cmp-app-radio-interface-esp32-mch2022-usb-full-speed-bulk-through-the-fpga-and-the-rp2040) | N/A |
| ESP32 (MCH2022) | USB high speed, USB network, USB-Serial-JTAG, SDIO, Gigabit Ethernet | N/A | N/A |
| ESP32 (MCH2022) | Wi-Fi | TBD | N/A |
| ESP32-S3 | USB full speed bulk (osmosdr) | 500 kS/s of 8 or 4-bit I/Q gapless in 5 s runs; 250 kS/s of 16 bit for 60 s (M) [osmosdr](../../../apps/osmosdr/README.rst); capacity 1.16 MB/s in (S) | 250 kS/s for 66 s without an underrun (M); capacity 1.18 MB/s out (S) [Host transports](../../samples/transports.md#osmosdr-vendor-bulk); format TBD |
| ESP32-S3 | USB network, CDC-NCM (stream) | raw snapshots 0.204 MS/s, not gapless (M); 0.24, 0.32, 0.48 MS/s at 16, 12, 8 bit (S); about 1 MB/s (S) [stream](../../../apps/stream/README.rst) | 8-bit 400 kS/s, 100 % on air (M); format 8-bit items |
| ESP32-S3 | Wi-Fi | TBD | TBD |
| ESP32-S3 | USB high speed, USB-Serial-JTAG, UART, SDIO, Gigabit Ethernet | N/A: the apps own the full speed OTG port; no Ethernet [Sample rates per board](../../samples/rates.md) | N/A |
| ESP32-C5 | USB-Serial-JTAG | 250 kS/s of 8-bit I/Q for 60 s without an index jump (M) [Host transports](../../samples/transports.md#usb-serial-jtag) | 125 kS/s is reliable (M); 250 kS/s conflicts [details](#cmp-app-radio-interface-esp32-c5-usb-serial-jtag) |
| ESP32-C5 | Wi-Fi | TBD | TBD |
| ESP32-C5 | USB high speed, USB full speed, USB network, UART, SDIO, Gigabit Ethernet | N/A: no app, no Ethernet | N/A |
| ESP32-C6 | USB-Serial-JTAG | 250 kS/s of 8-bit I/Q, 125 kS/s of 16 bit (S) [Host transports](../../samples/transports.md#usb-serial-jtag) | 125 kS/s reliable (M) [details](#cmp-app-radio-interface-esp32-c6-usb-serial-jtag) |
| ESP32-C6 | UART (WHY2025 badge, to the P4) | the same rates as USB-Serial-JTAG at 5 Mbaud (S) [Host transports](../../samples/transports.md#uart) | the same; CS8 (S) [osmosdr_serial](../../../apps/osmosdr_serial/README.rst) |
| ESP32-C6 | SDIO (WHY2025 badge, to the P4) | 11.6 MB/s raw (M); 2 MS/s paced [details](#cmp-app-radio-interface-esp32-c6-sdio-why2025-badge-to-the-p4) | 250 kS/s (M) [osmosdr_bridge](../../../apps/osmosdr_bridge/README.rst); format TBD |
| ESP32-C6 | Wi-Fi | TBD | TBD |
| ESP32-C6 | USB high speed, USB full speed, USB network, Gigabit Ethernet | N/A: its only USB port is USB-Serial-JTAG; no Ethernet | N/A |
| ESP32-C6 behind P4 (WHY2025) | USB high speed bulk through the P4 (osmosdr_bridge) | 2 MS/s gapless at 4.0 MB/s (M) [details](#cmp-app-radio-interface-esp32-c6-behind-p4-why2025-usb-high-speed-bulk-through-the-p4-osmosdr-bridge) | 250 kS/s forwarded to the C6 (S); SDIO from the P4 to the C6 250 kS/s (M); format TBD |
| ESP32-S31 | USB high speed bulk (osmosdr_hs) | 20 MS/s for 300 s at 40.157 MB/s, 8+8 (M) [details](#cmp-app-radio-interface-esp32-s31-usb-high-speed-bulk-osmosdr-hs) | N/A: osmosdr_hs is receive only [osmosdr_hs](../../../apps/osmosdr_hs/README.rst) |
| ESP32-S31 | Gigabit Ethernet (vrt_49_2) | 20 and 40 MS/s of 8+8, 80 MS/s of 4+4 (M) [details](#cmp-app-radio-interface-esp32-s31-gigabit-ethernet-vrt-49-2) | 20 MS/s clean, 40 MS/s marginal (M) [details](#cmp-app-radio-interface-esp32-s31-gigabit-ethernet-vrt-49-2) |
| ESP32-S31 | Wi-Fi | TBD | TBD |
| ESP32-S31 | USB full speed, USB network, USB-Serial-JTAG, UART, SDIO | N/A: no app | N/A |

**Details**

(cmp-app-radio-interface-esp32-mch2022-uart-through-the-rp2040)=
**ESP32 (MCH2022) (UART through the RP2040)**

- Max receive rate and format: plain 2 Mbaud 89.1 kS/s, framed 5 Mbaud 178.9 kS/s at 2 MS/s (M) [MCH2022 badge](../../apps/mch2022.md); CS8 (S) [osmosdr_serial](../../../apps/osmosdr_serial/README.rst)

(cmp-app-radio-interface-esp32-mch2022-usb-full-speed-bulk-through-the-fpga-and-the-rp2040)=
**ESP32 (MCH2022) (USB full speed bulk through the FPGA and the RP2040)**

- Max receive rate and format: 449.6 kS/s at 2 MS/s, some 900 kB/s, USB's limit (M); with the link bitstream about 700 kB/s of osmosdr_serial's blocks, which disagrees with that (M) [MCH2022 badge](../../apps/mch2022.md); CS8 (S) [osmosdr_serial](../../../apps/osmosdr_serial/README.rst)

(cmp-app-radio-interface-esp32-c5-usb-serial-jtag)=
**ESP32-C5 (USB-Serial-JTAG)**

- Max transmit rate and format: 125 kS/s is reliable (M); 250 kS/s conflicts: keeps up in [osmosdr_serial](../../../apps/osmosdr_serial/README.rst), starves with about 239 kS/s delivered in the C5 bench ([Host transports](../../samples/transports.md#host-fed-transmit)); CS8 (S) [osmosdr_serial](../../../apps/osmosdr_serial/README.rst)

(cmp-app-radio-interface-esp32-c6-usb-serial-jtag)=
**ESP32-C6 (USB-Serial-JTAG)**

- Max transmit rate and format: 125 kS/s reliable, about 10 % arrives late at 250 kS/s (M) [Host transports](../../samples/transports.md#host-fed-transmit); CS8 (S) [osmosdr_serial](../../../apps/osmosdr_serial/README.rst)

(cmp-app-radio-interface-esp32-c6-sdio-why2025-badge-to-the-p4)=
**ESP32-C6 (SDIO (WHY2025 badge, to the P4))**

- Max receive rate and format: 11.6 MB/s raw (M), about 13 MB/s within a transfer; 2 MS/s paced, 2.5 MS/s leaves 3 % late; 8-bit items above 250 kS/s [Host transports](../../samples/transports.md#sdio)

(cmp-app-radio-interface-esp32-c6-behind-p4-why2025-usb-high-speed-bulk-through-the-p4-osmosdr-bridge)=
**ESP32-C6 behind P4 (WHY2025) (USB high speed bulk through the P4 (osmosdr_bridge))**

- Max receive rate and format: 2 MS/s gapless in 5 s runs at 4.0 MB/s, 8-bit items above 250 kS/s; C6 gapless 3.9 M pairs/s; the P4 channelizer dropped nothing at 8 MB/s kept, 68 to 73 cycles a pair (M) [osmosdr_bridge](../../../apps/osmosdr_bridge/README.rst), [pcap internals](../../apps/pcap-internals.md), [Channelizer](../../modem/channelizer.md)

(cmp-app-radio-interface-esp32-s31-usb-high-speed-bulk-osmosdr-hs)=
**ESP32-S31 (USB high speed bulk (osmosdr_hs))**

- Max receive rate and format: 20 MS/s for 300 s at 40.157 MB/s, 8+8 (D from 40.157 MB/s at 20 MS/s) (M) [osmosdr_hs](../../../apps/osmosdr_hs/README.rst); a 128-word FIFO stops the link at 16.384 MB/s with a NAK on every IN token during a refill, so that setup failed (M) [Host transports](../../samples/transports.md#tx-fifo-sizing)

(cmp-app-radio-interface-esp32-s31-gigabit-ethernet-vrt-49-2)=
**ESP32-S31 (Gigabit Ethernet (vrt_49_2))**

- Max receive rate and format: 20 and 40 MS/s of 8+8 for 30 s, 0 lost; 80 MS/s of 4+4 on the two-core image for 10 min, 0 lost; the one-core image loses 21 % at 80 MS/s and 31 % at 40 MS/s (M) [vrt_49_2](../../../apps/vrt_49_2/README.rst)
- Max transmit rate and format: 20 MS/s clean, 40 MS/s marginal: `vrt_tx` 30 s had 30 underruns, 7 resyncs and 249,683 late words (M); format iq8 (8+8) [Transmit stream library](../../dev/txs.md)

:::

::::
