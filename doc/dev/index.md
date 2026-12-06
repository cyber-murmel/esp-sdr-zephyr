# Reference

<!-- nav-start -->
Previous: [MCH2022 badge](../apps/mch2022.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Chip notes](chips.md)
<!-- nav-end -->

This is the fifth and last part of the docs. It holds what you look up while working on the first four: chip quirks, code placement, bench logs, the test tiers and the register pages.

## Start here

- Look up a register: [ESP32-S3 registers](registers-esp32s3.md) or [ESP32-C6 registers](registers-esp32c6.md).
- Find the log behind a number: the bench logs are items 9 to 19 of the list below, one per guide or bench app.
- Test a change: [Testing](testing.md) names the five tiers.
- Write or review a page: [Writing the docs](writing.md) has the rules.

Each page stands on its own. The guides of Parts 1 to 4 link here for the details.

## Confidence levels

Two scales apply in this part, each to its own kind of page.

- **Result grades** apply to the guide pages of Parts 1 to 4 and to the measurement logs here. They grade a
  result by where it comes from: measured, derived or stated, with the qualifiers "at least" and
  "disputed". They are defined in [Writing the docs](writing.md#result-grades).
- **Confidence levels** apply to the register pages, and to the guides that quote them. They grade a
  statement about a register by how sure it is: measured, working, upstream, decompile or speculative. The
  levels and the evidence sources are explained in
  [ESP32-S3 registers](registers-esp32s3.md#how-to-read-this-page);
  [ESP32-C6 registers](registers-esp32c6.md#how-to-read-this-page) lists where the C6 differs.

Do not mix the two: "measured" on a register page is a confidence level, "measured" in a result is a grade.

## Pages in this part

1. [Chip notes](chips.md): CPU and toolchain costs, reset and boot quirks, board files and the
   VIEWE display, per chip.
2. [Flash layout](flash-layout.md): flash offsets and partitions per chip, one source per row.
3. [Transceiver registers](transceiver-registers.md): the analog and digital registers, addresses and bench numbers behind the Transceiver guide.
4. [Transmit registers](transmit-registers.md): addresses, bit fields and memory groups behind the Transmit guide.
5. [Analog I2C](analog-i2c.md): how the library reaches the analog register blocks.
6. [Vendor PHY functions](vendor-phy.md): the vendor calls the library uses to tune and gain per chip.
7. [Code placement](code-placement.md): memory regions, usage categories and placement rules, and
   the tools that check and measure where code and data went.
8. [Sample memory](sample-memory.md): SRAM banks per chip, snapshot registers, sample word evidence and the PHY-only comparison.
9. [Sample rate measurements](rate-measurements.md): the bench log behind the sample rates, transports and paced transmit.
10. [Ring measurements](ring-measurements.md): the bench log behind the ring pages: lateness, capture addresses and wide4 runs.
11. [Tuning measurements](tuning-measurements.md): a log of the tuning bench runs, with dates and ranges.
12. [Gain bench](gain-measurements.md): setups, dates and tables behind Gain, Filters and Impairments.
13. [Coexistence measurements](coexistence-measurements.md): the dated bench runs behind Coexistence.
14. [Channelizer measurements](channelizer-measurements.md): the bench log behind the channelizer: cycle budget, CPU 0 costs, the P4 bench and the design note.
15. [QAM and OFDM measurements](qam-ofdm-measurements.md): setups and tables behind the QAM and OFDM modems.
16. [802.15.4 measurements](ieee802154-measurements.md): the dated bench entries behind the 802.15.4 PHY: verdict latency, ACKs, losses and CPU share.
17. [PTP chain measurements](ptp-chain-measurements.md): the dated bench runs of the PTP chain clock-offset bench.
18. [rxbench measurements](rxbench-measurements.md): the UDP receive bench runs on the S31 CoreBoard's Ethernet.
19. [802.15.4 sniffer measurements](wpan-sniffer-measurements.md): the dated bench entries of the wpan test shell sniffer.
20. [Testing](testing.md): the five test tiers from unit tests to smoke tests, CI and the git
   hooks.
21. [Writing the docs](writing.md): the rules for a page: reader levels, what may stand where, result
   grades, page kinds and the checks.
22. [ZigBit reference](zigbit.md): a plan for an RF233 reference radio to check the software
   802.15.4 radio against.
23. [DMA chains](dma-chains.md): a roadmap for moving I/Q with descriptor lists: how each chip does
   it today, four levers, a common layer and the experiments.
24. [Hot loops](hot-loops.md): where retro and demoscene tricks could still speed up a hot loop,
   ranked, with locations and status.
25. [Ideas from elsewhere](ideas-from-elsewhere.md): what was taken or left from six outside
   projects (cnlohr, bitluni, WCH).
26. [S31 PHY-less Ethernet links](s31-link.md): a design (not built or measured) for MAC-to-MAC
   links between S31 boards: two jumper setups in MII, a dual-module RGMII board, a one-way ring
   and N boards behind one RJ45 port.
27. [S31 to host at 80 MS/s](s31-fpga-bridge.md): a plan (not built) for a Colorlight 5A-75B
   bridge that taps the S31's diag bus at 80 MS/s and sends it over gigabit Ethernet.
28. [S31 receive at 80 MS/s](s31-rx80.md): what the spike found and why: the synchroniser edge test
   at every start, the pads' drive 0, the check of a live run.
29. [Transmit stream](txs.md): the S31 streaming DAC transmit (txs): position model, flips,
   credits and the network feed.
30. [Network services](network-services.md): the S31 loader on Ethernet: buffers and
   memory placement, the board findings, MCUmgr over UDP, the SSH server, MicroPython's REPL over SSH, and why SFTP
   and the Ethernet streamers as extensions were left out.
31. [Transmit from GNU Radio World](grworld-tx.md): a plan (not built) for transmitting from the
   browser app through a GRWire daemon and the esdr Soapy module to an S31, hosted on GitHub
   Pages.
32. [ESP32-S3 registers](registers-esp32s3.md): the undocumented S3 radio registers the library
   relies on, with fields and evidence.
33. [ESP32-C6 registers](registers-esp32c6.md): the same for the ESP32-C6.

```{toctree}
:maxdepth: 1
:hidden:

chips
flash-layout
transceiver-registers
transmit-registers
analog-i2c
vendor-phy
code-placement
sample-memory
rate-measurements
ring-measurements
tuning-measurements
gain-measurements
coexistence-measurements
channelizer-measurements
qam-ofdm-measurements
ieee802154-measurements
ptp-chain-measurements
rxbench-measurements
wpan-sniffer-measurements
testing
writing
zigbit
dma-chains
hot-loops
ideas-from-elsewhere
s31-link
s31-fpga-bridge
s31-rx80
txs
network-services
grworld-tx
registers-esp32s3
registers-esp32c6
```

<!-- nav-start -->
Previous: [MCH2022 badge](../apps/mch2022.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Chip notes](chips.md)
<!-- nav-end -->
