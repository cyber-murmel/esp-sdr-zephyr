# Host transports

<!-- nav-start -->
Previous: [Sample rates per board](rates.md) · Up: [Samples in and out](index.md) · Next: [Modulation and coding](../modem/index.md)
<!-- nav-end -->

The link to the host sets the rates of every path in this part. A ring that runs gapless on the chip still loses samples if the link cannot carry them. This page lists the links, what each carries and which chip uses which.

It builds on the paths of [Samples in and out](index.md).

## Transports at a glance

Grades: {term}`measured` is M, {term}`derived` is D and {term}`stated` is S. The capacities are in different units (bytes, bits, baud) and some are limits, not runs, so the table keeps them as written and no figure plots them on one axis.

| Link | Chips and boards | Apps | Capacity | Best stream |
|---|---|---|---|---|
| USB full speed, CDC-NCM (VITA 49.2) | ESP32-S3 | [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst) | about 1 MB/s receive (S) | 8 bit, 400 kS/s transmit, 100 % (M) |
| USB full speed, vendor bulk | ESP32-S3 | [osmosdr](../../apps/osmosdr/README.rst) | 1.16 MB/s in, 1.18 MB/s out (M) | 500 kS/s 8 or 4-bit receive, gapless (M) |
| USB-Serial-JTAG | ESP32-C6, ESP32-C5 | [osmosdr serial](../../apps/osmosdr/doc/serial.rst) | about 500 kB/s each way (S) | 250 kS/s 8-bit receive (C5 M, C6 S) |
| UART | WHY2025 badge, C6 to P4 | [osmosdr serial](../../apps/osmosdr/doc/serial.rst) | 5 Mbaud (S) | the same rates as USB-Serial-JTAG |
| SDIO | WHY2025 badge, C6 to P4 | [osmosdr serial](../../apps/osmosdr/doc/serial.rst) | about 13 MB/s within a transfer (M) | 11.6 MB/s raw; 2 MS/s paced receive (M) |
| USB high speed, vendor bulk | ESP32-S31 | [osmosdr](../../apps/osmosdr/doc/s31.rst) | 40.157 MB/s with a 256-word TX FIFO (M) | 20 MS/s (M) |
| Gigabit Ethernet, VITA 49.2 over UDP | ESP32-S31 CoreBoard | [vrt_49_2](../../apps/vrt_49_2/README.rst) | 1 Gb/s link; 40 MS/s of 8-bit I/Q is 640 Mb/s (D) | 80 MS/s of 4+4 bit, 0 lost; 20 MS/s clean; 40 MS/s IPv4 within 0.01 % loss (M) |
| Gigabit Ethernet, transmit | ESP32-S31 CoreBoard | [vrt_49_2](../../apps/vrt_49_2/README.rst) | as above, with credits from the board | 20 MS/s clean, 40 MS/s marginal (M) |
| USB high speed, bridge | WHY2025 badge, P4 for the C6 | [osmosdr on the P4](../../apps/osmosdr/doc/p4.rst), [pcap](../../apps/pcap/README.rst) | SDIO to the C6 (above) | 2 MS/s receive, gapless in 5 s runs (M) |
| RP2040 links | MCH2022 badge, ESP32 chip | [osmosdr serial](../../apps/osmosdr/doc/serial.rst), [mch2022_coproc](../../apps/mch2022_coproc/README.rst) | UART up to 5 Mbaud; fast line 15 Mbaud (S) | 450 kS/s at 2 MS/s through the FPGA (M) |

- The Ethernet receive packets carry 55.6k packets/s at 40 MS/s of 8-bit I/Q (D). The receive path is in [vrt_49_2](../../apps/vrt_49_2/doc/receive.rst).
- The best rate per board over each link is on [Sample rates per board](rates.md).
- 40 MS/s transmit is marginal because it is over the test margin ([margin entry](../dev/rate-measurements.md#transmit-over-ethernet-margin)).
- Through the RP2040 the USB alone carries 928 kB/s, and the fast line gives some 900 kB/s ([MCH2022 badge](../apps/mch2022.md)).

## USB full speed

The ESP32-S3 apps use the S3's OTG port at full speed.

### VITA 49.2 over CDC-NCM

- The USB transport of [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst) is CDC-NCM, an Ethernet-like network device over USB.
- The receive stream and the transmit command and data channel ride over UDP/IPv6 inside that virtual link, on different UDP ports.
- USB full speed limits the receive stream to about 1 MB/s.
- The rates this gives per item width, and the packet format, are in [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst).

### osmosdr vendor bulk

- USB full speed, vendor bulk: 1.16 MB/s in, 1.18 MB/s out (M).
- The vendor requests and the block format are in [osmosdr](../../apps/osmosdr/README.rst).

## Serial links

The ESP32-C6 and ESP32-C5 carry the osmosdr protocol over byte streams.

### USB-Serial-JTAG

- The only USB port of the C6 and the C5 is USB-Serial-JTAG.
- The osmosdr vendor requests travel as frames on the byte stream, with receive blocks and transmit samples in between.
- The app drives the port's FIFOs itself. One direction runs at a time, as on the S3.
- The serial transport is described in `esdr_proto.h`.
- The port carries about 500 kB/s each way: 250 kS/s receive fits as 8-bit items only, 16 bit up to 125 kS/s.

#### FIFO service

Found with the C5's diagnostic-bus ring ([Gapless receive](rings-c5-diag.md#esp32-c5-diagnostic-bus-ring)):

- The decimated samples reach the sink in chunks every 51 us (M).
- The USB-Serial-JTAG FIFO takes one 64-byte packet per visit (M).
- Serving it once per 8 KiB ring block, every 205 us, capped the stream near 310 kB/s and lost a quarter of the samples at 250 kS/s (M).

#### Host-fed transmit

The sources disagree about transmit at 250 kS/s from a host over USB-Serial-JTAG. Neither is dated. The result is {term}`disputed`; 125 kS/s is reliable on both.

| Source | ESP32-C6 at 250 kS/s | ESP32-C5 at 250 kS/s | Reliable rate |
|---|---|---|---|
| [osmosdr serial](../../apps/osmosdr/doc/serial.rst) | about 10 % of the input arrives late and plays as zeros (M) | keeps up (M) | 125 kS/s on the C6 |
| C5 bench ([setup](../dev/rate-measurements.md#c5-bench-setup)) | not measured on this bench; the log's "starves on the C5 too" means the C6 | starves too: USB OUT delivers about 239 kS/s (M) | 125 kS/s on both chips |

### UART

- The WHY2025 badge's C6 can reach its P4 over UART at 5 Mbaud, with RTS for flow control.
- It carries the same rates as USB-Serial-JTAG.
- It is the badge's fallback link: the gapless receiver needs SDIO.
- The Wi-Fi driver brings the radio up. How to build it is in [osmosdr serial](../../apps/osmosdr/doc/serial.rst).

:::{dropdown} UART option
The link is chosen with `esdr,link-uart`.
:::

### SDIO

- `CONFIG_APP_LINK_SDIO`, the WHY2025 badge's default, uses the C6's SDIO slave: function 1, 4 bit, as esp-hosted uses it.
- The host's writes land in 16 buffers of 512 bytes counted by tokens.
- The receive blocks go out by DMA straight from their buffers: 11.6 MB/s raw (M).
- Replies are zero padded to whole words, which the host skips between frames.
- A host that restarts resets the link's state: the radio drops the send queue and starts its counters again.
- Paced receive reaches 2 MS/s over it ([Paced streams](paced.md)).

The link is in `apps/osmosdr/src/serial/link_sdio.c`, on the HAL's LL layer. The register offset is in [Rate measurements](../dev/rate-measurements.md#link-registers).

#### SDIO ceiling

- The SDIO link tops out at about 13 MB/s within a transfer, whatever the bus clock: 20 to 80 MHz all give the same (M).
- At 80 MHz it works with the P4 sampling on input phase 1 or 2.
- SDIO blocks of 512 to 2048 bytes give the same too. Larger ones corrupt data.
- That places the limit in the C6's slave.
- So the C6 sends triggered snapshots rather than a gapless stream ([Snapshots](snapshots.md#triggered-snapshots)).

## Ethernet

The ESP32-S31-Function-CoreBoard's YT8531 links at 1 Gb/s. [vrt_49_2](../../apps/vrt_49_2/README.rst) sends the diag16 ring as VITA 49.2 signal data in unicast UDP.

- Packets fill the MTU, headers come from a template, and the frames go to the MAC in batches without the IP stack.
- Nothing is sent until a host subscribes: a cookie handshake, LAN only, no authentication.

The other direction is the same app, one at a time with one subscriber. UDP goes from the host into the DAC's memory, paced by credits the board sends back, with the library of [Transmit stream library](../dev/txs.md).

## USB high speed

The ESP32-S31 and the ESP32-P4 have a USB 2.0 high-speed OTG port.

### TX FIFO sizing

A stream's bulk IN endpoint needs more than one packet of TX FIFO. On the S31, 128 words failed and 256 words or more work.

- On the S31, with 128 words every IN token during a refill gets a NAK, and the link stops at exactly 16.384 MB/s, 4 packets a microframe (M).
- From 256 words the S31 carries 40.157 MB/s, 20 MS/s plus block headers, gapless (M).
- On the S31, DMA burst length and the turnaround time hardly matter (0, 5 and 9 tried, the driver's value left alone).
- A freshly reset S31 core reads 0 in its TX FIFO size registers: it is in host mode until forced.
- On the P4 three FIFOs of 128 words did not fit. The driver refused them, USB never came up and MCUboot reverted the image.
- The P4's vendor interface and requests are in [pcap internals](../apps/pcap-internals.md).

:::{dropdown} FIFO sizes per chip
| | ESP32-S31 | ESP32-P4 |
|---|---|---|
| FIFO RAM (`GHWCFG3`) | 896 words free in all; power-on FIFO depth 512 words | 896 words, read on the badge |
| Bulk IN FIFO | 128 words in `DIEPTXF1` | bulk capable only with 128 words |
| Working configuration | 256 words or more | `g-tx-fifo-size = <16 128 128 64 64 64 64>` |
| What failed | 128 words | three FIFOs of 128 |

On the P4 the setting gives 16 words for CDC-ACM's notification endpoint and 128 each for the two bulk IN endpoints, 816 words in all with the RX FIFO and EP0's. The S31's turnaround time register is `USBTRDTIM`; a freshly reset core reads 0 in `DIEPTXFn`, and the refill NAKs come from the 128-word FIFO.
:::

### ESP32-S31 port

- The only OTG connector is the USB-A socket J4, with VBUS always driven: read [osmosdr](../../apps/osmosdr/doc/s31.rst) before connecting it to a host.
- Zephyr's DWC2 driver works, buffer DMA from TCM included.

#### A marginal cable

- **Problem:** a marginal cable looks like a dead PHY.
- **Symptom:** the host reports high speed, then `-71` at every transaction, because the chirp is slow enough to survive what the data is not.
- **Check:** the start-of-frame interrupt flag stays 0 (it is sticky, nothing clears it), and full speed works after a soft reconnect, possible over JTAG.
- **Fix:** use a good cable. Host mode over JTAG with a USB stick in J4 tests the chip's path with no cable at all.

:::{dropdown} Cable registers
The flag is `GINTSTS.SOF` and full speed is `DCFG.DEVSPD` 1. The setting `adj_vref_sq` boots as 8 where the HAL's header says 2. Lowering it lets a bad cable decode some packets, but a good cable needs no change.
:::

### ESP32-P4 bridge

[osmosdr on the P4](../../apps/osmosdr/doc/p4.rst) makes the WHY2025 badge's P4 a high-speed USB device for the C6's radio:

- Vendor requests go to the C6 as request frames, and its replies come back.
- The C6's receive blocks are already in the USB block format. They go out on bulk IN as they are, from a pool of 16 blocks (16 ms at 2 MS/s).
- The host's transmit samples go to the C6 as transmit frames.
- Receive reaches 2 MS/s (8-bit items above 250 kS/s), transmit 250 kS/s: the C6's limits.

## RP2040 links

The MCH2022 badge's ESP32 chip reaches USB through the badge's RP2040, which bridges its UART0 without flow control wires. The plain transport works through any RP2040 image. With [mch2022_coproc](../../apps/mch2022_coproc/README.rst) on the RP2040 there are two more ways:

- **The framed link** (`esp_sdr/esdr_link.h`) on the RP2040's USB interface 6: blocks go by their length, with a checksum and a credit that keeps the buffers behind them from overrunning.
- **The fast line**: blocks go from the ESP32 by SPI DMA into the FPGA and on at 15 Mbaud to the RP2040, which merges them onto interface 6.

Both, their throughput and the stream rates they give are in [MCH2022 badge](../apps/mch2022.md).

## Further reading

- **Use it:** [Gapless receive](rings.md): the rings that fill these links.
- **Go deeper:** [Paced streams](paced.md): the C6's paced receive over these links.
- **Evidence:** [Rate measurements](../dev/rate-measurements.md): the figures per board.
- **Look up:** [Transmit stream library](../dev/txs.md): credits and the Ethernet transmit path.

<!-- nav-start -->
Previous: [Sample rates per board](rates.md) · Up: [Samples in and out](index.md) · Next: [Modulation and coding](../modem/index.md)
<!-- nav-end -->
