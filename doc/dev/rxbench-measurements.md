# Receive bench measurements

<!-- nav-start -->
Previous: [PTP chain measurements](ptp-chain-measurements.md) · Up: [Reference](index.md) · Next: [wpan sniffer measurements](wpan-sniffer-measurements.md)
<!-- nav-end -->

This log holds the run behind the [receive bench](../../tests/bench/rxbench/README.rst) results: UDP receive on the ESP32-S31 CoreBoard's gigabit Ethernet through the MAC driver's receive hook. Read it for the setup and every counter of the run. Every value is {term}`measured` (M).

## Summary

| Result | Value | Grade | Entry |
|---|---|---|---|
| Packets received over 100 to 800 Mb/s | 2,535,228 of 2,535,228, none lost, bad or duplicated | M | [Rate sweep](#rate-sweep-bench-date-not-recorded) |
| IPv4 at 300 Mb/s | 208,335 of 208,335 | M | [Rate sweep](#rate-sweep-bench-date-not-recorded) |
| Consumer time per packet | 2.5 us | M | [Rate sweep](#rate-sweep-bench-date-not-recorded) |
| CPU free during 800 Mb/s | about 48 % and 26 % (the two cores) | M | [Rate sweep](#rate-sweep-bench-date-not-recorded) |

## Rate sweep, bench date not recorded

Setup: IPv6 link-local, 8 s per step, 1420 byte payloads, `udp_tx` from the host. SMP on: the receive interrupt and the consumer run on separate cores, with `CONFIG_DWMAC_NB_RX_DESCS=64`, 128 buffers and a ring of 32.

| Counter | Value |
|---|---|
| Offered (UDP payload) | 100, 200, 300, 400, 500, 600, 700, 800 Mb/s (800 is 70423 packets/s) |
| Sent / received | 2,535,228 / 2,535,228 over all steps |
| Lost, bad, duplicates | 0, 0, 0 |
| MAC missed frames, FIFO overflows | 0, 0 |
| Ring full drops | 0 (at most 24 of 32 waiting) |
| Consumer | 2.5 us a packet |
| Frames per interrupt | 1.0 (the interrupt takes each frame as it comes) |
| CPU free during 800 Mb/s | about 48 % and 26 % (the two cores) |

IPv4 at 300 Mb/s: 208,335 of 208,335.

How to read the CPU figures is in the [README](../../tests/bench/rxbench/README.rst) (Output format).

<!-- nav-start -->
Previous: [PTP chain measurements](ptp-chain-measurements.md) · Up: [Reference](index.md) · Next: [wpan sniffer measurements](wpan-sniffer-measurements.md)
<!-- nav-end -->
