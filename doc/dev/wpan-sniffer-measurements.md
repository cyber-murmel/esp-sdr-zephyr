# wpan sniffer measurements

<!-- nav-start -->
Previous: [Receive bench measurements](rxbench-measurements.md) · Up: [Reference](index.md) · Next: [Transmit stream library (lib/esp_sdr/src/txs)](txs.md)
<!-- nav-end -->

This log holds the setup and values behind the sniffer results of the [wpan](../../tests/bench/wpan/README.rst) shell: how many frames the S3 and the C6 get into a Wireshark capture. Read it for what a figure rests on. Every value is {term}`measured` (M).

## Summary

| Result | Value | Grade | Entry |
|---|---|---|---|
| S3, 31-byte frames at 100 frames/s | 200 of 200 in the pcap | M | [Sniffer run](#sniffer-run-bench-2026-11-23) |
| S3, 111-byte frames every 5 ms | radio took 400, port printed 211 | M | [Sniffer run](#sniffer-run-bench-2026-11-23) |
| C6, every frame the radio took | all in the pcap, queue high-water mark 0 to 1 | M | [Sniffer run](#sniffer-run-bench-2026-11-23) |
| S3 with Zephyr's default TX ring of 8 | 161 of 199 frames at 100 frames/s | M | [Sniffer run](#sniffer-run-bench-2026-11-23) |

Source: the `wpan` sniffer commands, replies and capture lines match Zephyr's `samples/net/ieee802154/sniffer` at commit `cf45cd71868`; the sources under tests/bench/wpan/ were adapted from it.

## Sniffer run, bench 2026-11-23

Setup: an ESP32-S3-DevKitC (N16R8) and a XIAO ESP32C6, each sending `wpan tx` test frames to the other on channel 15.

- **S3 sniffing:** 200 of 200 frames of 31 bytes at 100 frames/s in the pcap.
- **S3 under load:** with 111-byte frames every 5 ms, a nearly full channel, the radio took all 400 but the CDC-ACM port printed 211. That is some 25 KB/s of lines, about 100 longest frames a second, with the PHY busy on the same CPU.
- **C6 sniffing:** every frame the radio took reached the pcap (queue high-water mark 0 to 1), RSSI included.
- **TX ring:** the shell's TX ring is 1024 bytes (`prj.conf`). With Zephyr's default 8 the S3 printed only 161 of 199 frames at 100 frames/s.

<!-- nav-start -->
Previous: [Receive bench measurements](rxbench-measurements.md) · Up: [Reference](index.md) · Next: [Transmit stream library (lib/esp_sdr/src/txs)](txs.md)
<!-- nav-end -->
