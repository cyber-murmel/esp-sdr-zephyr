## Goal and scope

A reusable receive tool that watches a grid of equally spaced channels and hands over one I/Q
capture per packet per channel, with a timestamp and metadata. The consumer decides what happens
next: send it to the host as a GNU Radio PDU, or demodulate it on the chip.

- **In scope:** any uniform channel grid inside the captured bandwidth, given by first channel
  frequency, spacing and count. Examples are BLE (2 MHz spacing) and IEEE 802.15.4 (5 MHz
  spacing) in promiscuous mode.
- **Out of scope:** demodulation itself, mixed grids in one instance, and transmit.
- **Not a goal:** a continuous spectrum view. Frame-based FFTs already cover that better.

