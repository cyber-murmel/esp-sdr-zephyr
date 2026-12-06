# Reference

<!-- nav-start -->
Previous: [MCH2022 badge](../apps/mch2022.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Chip notes](chips.md)
<!-- nav-end -->

This is the fifth and last part of the docs. The first four parts teach the radio, its sample
paths, the modems and the apps in reading order. This part holds what you look up while working
on them: chip and board quirks, where code and data are placed, how the tree is tested, a plan
for a reference radio, three roadmap pages, a design for PHY-less Ethernet links between S31
boards, the S31 transmit stream and network services, a plan for transmitting from the browser and
the register pages.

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
2. [Transceiver registers](transceiver-registers.md): the analog and digital registers, addresses and bench numbers behind the Transceiver guide.
3. [Transmit registers](transmit-registers.md): addresses, bit fields and memory groups behind the Transmit guide.
4. [Analog I2C](analog-i2c.md): how the library reaches the analog register blocks.
5. [Vendor PHY functions](vendor-phy.md): the vendor calls the library uses to tune and gain per chip.
6. [Code placement](code-placement.md): memory regions, usage categories and placement rules, and
   the tools that check and measure where code and data went.
7. [Sample memory](sample-memory.md): SRAM banks per chip, snapshot registers, sample word evidence and the PHY-only comparison.
8. [Sample rate measurements](rate-measurements.md): the bench log behind the sample rates, transports and paced transmit.
9. [Ring measurements](ring-measurements.md): the bench log behind the ring pages: lateness, capture addresses and wide4 runs.
10. [Tuning measurements](tuning-measurements.md): a log of the tuning bench runs, with dates and ranges.
11. [Gain bench](gain-measurements.md): setups, dates and tables behind Gain, Filters and Impairments.
12. [Coexistence measurements](coexistence-measurements.md): the dated bench runs behind Coexistence.
13. [Testing](testing.md): the five test tiers from unit tests to smoke tests, CI and the git
   hooks.
14. [Writing the docs](writing.md): the rules for a page: reader levels, what may stand where, result
   grades, page kinds and the checks.
15. [ZigBit reference](zigbit.md): a plan for an RF233 reference radio to check the software
   802.15.4 radio against.
16. [DMA chains](dma-chains.md): a roadmap for moving I/Q with descriptor lists: how each chip does
   it today, four levers, a common layer and the experiments.
17. [Hot loops](hot-loops.md): where retro and demoscene tricks could still speed up a hot loop,
   ranked, with locations and status.
18. [Ideas from elsewhere](ideas-from-elsewhere.md): what was taken or left from six outside
   projects (cnlohr, bitluni, WCH).
19. [S31 PHY-less Ethernet links](s31-link.md): a design (not built or measured) for MAC-to-MAC
   links between S31 boards: two jumper setups in MII, a dual-module RGMII board, a one-way ring
   and N boards behind one RJ45 port.
20. [S31 to host at 80 MS/s](s31-fpga-bridge.md): a plan (not built) for a Colorlight 5A-75B
   bridge that taps the S31's diag bus at 80 MS/s and sends it over gigabit Ethernet.
21. [S31 receive at 80 MS/s](s31-rx80.md): what the spike found and why: the synchroniser edge test
   at every start, the pads' drive 0, the check of a live run.
22. [Transmit stream](txs.md): the S31 streaming DAC transmit (txs): position model, flips,
   credits and the network feed.
23. [Network services](network-services.md): the S31 loader on Ethernet: buffers and
   memory placement, the board findings, MCUmgr over UDP, the SSH server, MicroPython's REPL over SSH, and why SFTP
   and the Ethernet streamers as extensions were left out.
24. [Transmit from GNU Radio World](grworld-tx.md): a plan (not built) for transmitting from the
   browser app through a GRWire daemon and the esdr Soapy module to an S31, hosted on GitHub
   Pages.
25. [ESP32-S3 registers](registers-esp32s3.md): the undocumented S3 radio registers the library
   relies on, with fields and evidence.
26. [ESP32-C6 registers](registers-esp32c6.md): the same for the ESP32-C6.

```{toctree}
:maxdepth: 1
:hidden:

chips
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
