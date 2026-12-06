# Reference

<!-- nav-start -->
Previous: [MCH2022 badge](../apps/mch2022.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Testing](testing.md)
<!-- nav-end -->

This is the fifth and last part of the docs. It holds what you look up while working on the first four: chip quirks, code placement, bench logs, the test tiers and the register pages.

## Start here

- Look up a register: [ESP32-S3 registers](registers-esp32s3.md) or [ESP32-C6 registers](registers-esp32c6.md).
- Find the log behind a number: see [Measurement logs](#measurement-logs), one per guide or bench app.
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

### Working on the project

- [Testing](testing.md): the five test tiers from unit tests to smoke tests, CI and the git hooks.
- [Writing the docs](writing.md): the rules for a page: reader levels, what may stand where, result grades, page kinds and the checks.
- [Code style](code-style.md): the rules for C sources: speaking names, flat control flow, short functions, helpers and hot code, and the check for converted modules.
- [Code placement](code-placement.md): memory regions, usage categories and placement rules, and the tools that check and measure where code and data went.

### Look-up

- [Chip notes](chips.md): CPU and toolchain costs, reset and boot quirks, board files and the VIEWE display, per chip.
- [Flash layout](flash-layout.md): flash offsets and partitions per chip, one source per row.
- [Transceiver registers](transceiver-registers.md): the analog and digital registers, addresses and bench numbers behind the Transceiver guide.
- [Transmit registers](transmit-registers.md): addresses, bit fields and memory groups behind the Transmit guide.
- [Analog I2C](analog-i2c.md): how the library reaches the analog register blocks.
- [Vendor PHY functions](vendor-phy.md): the vendor calls the library uses to tune and gain per chip.
- [Sample memory](sample-memory.md): SRAM banks per chip, snapshot registers, sample word evidence and the PHY-only comparison.
- [ESP32-S3 registers](registers-esp32s3.md): the undocumented S3 radio registers the library relies on, with fields and evidence.
- [ESP32-C6 registers](registers-esp32c6.md): the same for the ESP32-C6.

### Measurement logs

- [Tuning bench](tuning-measurements.md): a log of the tuning bench runs, with dates and ranges.
- [Gain bench](gain-measurements.md): setups, dates and tables behind Gain, Filters and Impairments.
- [Crystal calibration measurements](crystal-calibration-measurements.md): the bench log behind the crystal calibration guide: captures, P4 timings and the failed cell episodes.
- [Coexistence measurements](coexistence-measurements.md): the dated bench runs behind Coexistence.
- [Sample rate measurements](rate-measurements.md): the bench log behind the sample rates, transports and paced transmit.
- [Ring measurements](ring-measurements.md): the bench log behind the ring pages: lateness, capture addresses and wide4 runs.
- [Channelizer measurements](channelizer-measurements.md): the bench log behind the channelizer: cycle budget, CPU 0 costs, the P4 bench and the design note.
- [QAM and OFDM measurements](qam-ofdm-measurements.md): setups and tables behind the QAM and OFDM modems.
- [802.15.4 measurements](ieee802154-measurements.md): the dated bench entries behind the 802.15.4 PHY: verdict latency, ACKs, losses and CPU share.
- [PTP chain measurements](ptp-chain-measurements.md): the dated bench runs of the PTP chain clock-offset bench.
- [rxbench measurements](rxbench-measurements.md): the UDP receive bench runs on the S31 CoreBoard's Ethernet.
- [802.15.4 sniffer measurements](wpan-sniffer-measurements.md): the dated bench entries of the wpan test shell sniffer.

### Design notes

- [Transmit stream](txs.md): the S31 streaming DAC transmit (txs): position model, flips, credits and the network feed.
- [Network services](network-services.md): the S31 loader on Ethernet: buffers and memory placement, the board findings, MCUmgr over UDP, the SSH server and MicroPython's REPL over SSH. It also says why SFTP and the Ethernet streamers as extensions were left out.
- [S31 receive at 80 MS/s](s31-rx80.md): what the spike found and why: the synchroniser edge test at every start, the pads' drive 0, the check of a live run.
- [S31 PHY-less Ethernet links](s31-link.md): a design (not built or measured) for MAC-to-MAC links between S31 boards. It covers two jumper setups in MII, a dual-module RGMII board, a one-way ring and N boards behind one RJ45 port.

### Plans

- [Coexistence plan](coexistence-plan.md): the steps planned for shared-mode coexistence, with their status.
- [ZigBit reference](zigbit.md): a plan for an RF233 reference radio to check the software 802.15.4 radio against.
- [DMA chains](dma-chains.md): a roadmap for moving I/Q with descriptor lists: how each chip does it today, four levers, a common layer and the experiments.
- [Hot loops](hot-loops.md): where retro and demoscene tricks could still speed up a hot loop, ranked, with locations and status.
- [Ideas from elsewhere](ideas-from-elsewhere.md): what was taken or left from six outside projects (cnlohr, bitluni, WCH).
- [S31 to host at 80 MS/s](s31-fpga-bridge.md): a plan (not built) for a Colorlight 5A-75B bridge. It taps the S31's diag bus at 80 MS/s and sends it over gigabit Ethernet.
- [Transmit from GNU Radio World](grworld-tx.md): a plan (not built) for transmitting from the browser app through a GRWire daemon and the esdr Soapy module to an S31. The browser app is served from GitHub Pages.

```{toctree}
:maxdepth: 1
:hidden:

testing
writing
code-style
code-placement
chips
flash-layout
transceiver-registers
transmit-registers
analog-i2c
vendor-phy
sample-memory
registers-esp32s3
registers-esp32c6
tuning-measurements
gain-measurements
crystal-calibration-measurements
coexistence-measurements
rate-measurements
ring-measurements
channelizer-measurements
qam-ofdm-measurements
ieee802154-measurements
ptp-chain-measurements
rxbench-measurements
wpan-sniffer-measurements
txs
network-services
s31-rx80
s31-link
coexistence-plan
zigbit
dma-chains
hot-loops
ideas-from-elsewhere
s31-fpga-bridge
grworld-tx
```

<!-- nav-start -->
Previous: [MCH2022 badge](../apps/mch2022.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Testing](testing.md)
<!-- nav-end -->
