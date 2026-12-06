# Apps

<!-- nav-start -->
Previous: [Error correction](../modem/fec.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Building and flashing](build-and-flash.md)
<!-- nav-end -->

Part 4 turns the radio, the sample paths and the modems of the earlier parts into apps you build, flash and drive from a host. You learn which app fits a task and which chips run it. Each app is a Zephyr application in `apps/<name>`; several also run inside [multiapp](../../apps/multiapp/README.rst).

## Start here

- Flash a release without building: [Web flasher](flasher.md).
- Build, flash and update from source: [Building and flashing](build-and-flash.md); offsets are in [Flash layout](../dev/flash-layout.md).
- Use gqrx or GNU Radio: [osmosdr](../../apps/osmosdr/README.rst).
- Stream VITA 49.2 over Ethernet or USB: [vrt_49_2 on the ESP32-S31](../../apps/vrt_49_2/README.rst), [on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst).
- Run Python on the radio: [micropython](../../apps/micropython/README.rst), and [WHY2025 badge](why2025.md) from the stock image.
- Recover from a broken update: [Test boot and revert](build-and-flash.md#test-boot-and-revert).
- Read code to copy: [Code samples](#code-samples).

## Apps by group

- **Streaming:**
  - [osmosdr](../../apps/osmosdr/README.rst): HackRF-style USB SDR for GNU Radio and gqrx.
  - [osmosdr serial](../../apps/osmosdr/doc/serial.rst): the same over serial links, with gapless 80 MS/s receive on the WHY2025 badge's C6.
  - [osmosdr on the P4](../../apps/osmosdr/doc/p4.rst): the badge's P4 as a USB high-speed device.
  - [osmosdr on the ESP32-S31](../../apps/osmosdr/doc/s31.rst): USB high-speed device with its own radio up to 20 MS/s.
  - [vrt_49_2](../../apps/vrt_49_2/README.rst): VITA 49.2 on gigabit Ethernet, receive up to 40 MS/s, one subscriber on UDP 4992, receive/transmit switch in milliseconds.
  - [chancap](../../apps/chancap/README.rst): one capture per packet per channel, over USB.
  - [lora](../../apps/lora/README.rst): the T3-S3's SX1280 as a 2.4 GHz LoRa transmitter, recorded by a second S3.
- **Protocols:**
  - [link](../../apps/link/README.rst): QAM or OFDM packet link.
  - [wpan](../../tests/bench/wpan/README.rst): 802.15.4 test shell (bench app).
  - [zstack](../../apps/zstack/README.rst): Zigbee coordinator over the Z-Stack serial protocol.
  - [ubertooth](../../apps/ubertooth/README.rst): Ubertooth One image for the upstream host tools ([internals](ubertooth-internals.md)).
  - [pcap](../../apps/pcap/README.rst): the badge's P4 decodes its C6's bursts into pcapng ([internals](pcap-internals.md)).
- **Platform:**
  - [multiapp](../../apps/multiapp/README.rst): several apps on one board, swapped without reflashing ([internals](multiapp-internals.md)).
  - [micropython](../../apps/micropython/README.rst): MicroPython on the radio.
  - [mch2022_coproc](../../apps/mch2022_coproc/README.rst): RP2040 firmware of the MCH2022 badge ([badge](mch2022.md)). <!-- term-ok -->
  - `apps/c6_bootstrap`: no README.
- **Bench apps** (built under `tests/bench/`, not released; [Testing: bench apps](../dev/testing-bench.md)):
  - [rfprobe](../../tests/bench/rfprobe/README.rst): tuning, tones and registers.
  - [rxbench](../../tests/bench/rxbench/README.rst): UDP receive rate on the S31 CoreBoard's Ethernet.
  - [ptp_chain](../../tests/bench/ptp_chain/README.rst): clock offset between two S31 CoreBoards.
  - `wpan`, listed above, and `c6_selftest` belong here too. `c6_selftest` is a boot check of the P4 board's C6 and has no README.
  - The coexistence bench is the multiapp `coex` extension ([Coexistence](../radio/coexistence.md)).

### Code samples

Each directory in `samples/` shows one API in a few hundred lines, written to be copied. Samples do not ship in releases, and the [Web flasher](flasher.md) does not list them. Twister builds them in CI (`sample.yaml`); you build one as its README says.

- [capture](../../samples/capture/README.rst), [tx_tone](../../samples/tx_tone/README.rst) and [usb_bulk_iq](../../samples/usb_bulk_iq/README.rst); `samples/fpga_demo` has no README ([MCH2022 badge](mch2022.md)).
- tx_tone transmits only with `CONFIG_TX_TONE_ENABLE=y`.

`lib/app_common` is not an app: it holds what the apps share, such as USB with DFU, watchdogs, crash records and the `usj` shell command.

## Apps per chip

`yes` means the app builds and runs on that chip; `yes, m` means it also runs inside multiapp there. A board name says where the chip sits. What each chip can do with samples is in [Samples in and out](../samples/index.md). The app type is set by what the app's main use needs ([Operating modes](../samples/modes.md)); N/A means no radio app.

| App | App type | ESP32-S3 | ESP32-C6 | ESP32-C5 | ESP32-S31 | Other chips |
| --- | --- | --- | --- | --- | --- | --- |
| capture | {term}`standalone` | yes, m | yes | yes | yes, m | ESP32: MCH2022 |
| rfprobe | {term}`standalone` | yes, m | yes | yes | yes, m | |
| tx_tone | {term}`standalone` | yes | | | yes | |
| rxbench, ptp_chain | N/A | | | | yes | |
| vrt_49_2 | {term}`radio interface` | yes, m | | | yes | |
| osmosdr | {term}`radio interface` | yes, m | | | yes, m | |
| osmosdr serial | {term}`radio interface` | | yes, also WHY2025 | yes | | ESP32: MCH2022 |
| osmosdr on the P4 | {term}`radio interface` | | | | | P4: WHY2025 |
| usb_bulk_iq | {term}`radio interface` | yes | | | | |
| chancap | {term}`host-assisted` | yes | | | | |
| ubertooth | {term}`host-assisted` | yes | | | | |
| pcap | {term}`host-assisted` | | | | | P4: WHY2025 |
| link | {term}`standalone` | yes, m | | | | |
| wpan | {term}`standalone` | yes, m | yes | | | |
| zstack | {term}`standalone` | | yes | | | |
| multiapp | N/A | yes | | | yes | |
| micropython | {term}`standalone` | yes, m | | yes | VIEWE | ESP32: MCH2022; P4: WHY2025 |
| mch2022_coproc | N/A | | | | | RP2040: MCH2022 |
| fpga_demo | N/A | | | | | ESP32: MCH2022 |
| c6_bootstrap | N/A | | | | | P4: EV board |

- The WHY2025 badge's C6 builds `osmosdr serial` by default; on that badge `pcap` and `osmosdr` on the P4 use it as their radio.
- `pcap` can also log without a host. The ESP32 of the MCH2022 badge takes snapshots only.
- On the ESP32-S31, `micropython` runs on the VIEWE board's display.

## Test boot and revert

An image that is never confirmed is reset by a watchdog, and MCUboot reverts to the previous one, so a broken update never needs a replug. An S3 image put on by DFU must start USB OTG early, else it stays off USB until a power cycle. [Building and flashing](build-and-flash.md#test-boot-and-revert) has the timeout and the fix.

```{toctree}
:maxdepth: 1
:hidden:

build-and-flash
flasher
capture
capture-internals
rfprobe
rfprobe/index
tx_tone
vrt_49_2
vrt_49_2/s3
vrt_49_2/index
osmosdr
osmosdr/index
osmosdr/serial
osmosdr/serial/index
osmosdr/p4
osmosdr/s31
chancap
chancap/index
lora
lora-internals
usb_bulk_iq
link
wpan
zstack
ubertooth
ubertooth-internals
pcap
pcap/index
pcap-internals
ptp_chain
ptp-chain-internals
rxbench
rxbench-internals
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
Previous: [Error correction](../modem/fec.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Building and flashing](build-and-flash.md)
<!-- nav-end -->
