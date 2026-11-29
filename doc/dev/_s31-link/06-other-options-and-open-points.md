## Other options considered

Findings of the same investigation (2026-11-26), not designed further:

- **SMP across chips**: no. An IPI is only a doorbell; Zephyr's scheduler needs coherent shared
  memory and atomics on every context switch, which a 10 to 100 us link round trip turns into
  milliseconds. Boards cooperate by messages instead (AMP).
- **OpenAMP over a link**: RPMsg calls its transport through `struct rpmsg_device_ops`
  (`modules/lib/open-amp/open-amp/lib/include/openamp/rpmsg.h`), so an `rpmsg_device` that frames
  messages over the link (with CRC and retransmit) keeps endpoints and the name service; wrap it
  as a Zephyr `ipc_service` backend. remoteproc maps onto EN/BOOT and the ROM loader. Mirroring
  virtio vrings works too (one writer per field) but only pays for an unmodified virtio peer.
- **RJ45 between two CoreBoards**: a plain cable is already a direct gigabit link (the PTP work
  measured 0 lost in 3 M exchanges, about 22 us per round). Its sustained raw-L2 throughput is not
  measured yet and is the baseline for every design here.
- **USB HS**: the S31's PHY is on chip; one board as host with an NCM host class (not written)
  would give a 480 Mbit/s link with no extra IC.
- **Software 10BASE-T**: PARLIO TX plus the BitScrambler for Manchester, the analog comparator or a
  pad as line receiver, resistors and capacitors (or magnetics for a switch). Talks to real
  Ethernet gear at 10 Mbit/s; receiving at full rate is unproven on any ESP32.
- **GMII at a slow clock**: the matrix also has TXD4-7 and RXD4-7, so an 8-bit bus at 20 to 25 MHz
  (160 to 200 Mbit/s) between CoreBoards needs 19 pins; whether the TX clock may come from a pad in
  1000 mode (`EMAC_TX_CLK_SEL`, undocumented) is open.
- **Shared 40 MHz reference**: on bare chips (not modules, whose crystal is inside) one oscillator
  into every XTAL_P locks all PLLs, radios included (coherent receivers, as ESPARGOS does), and a
  Si5351 or MS5351M could make phase-tunable RGMII receive clocks, calibrated from CRC counters.
- **Other chips**: the C5, C6 and S3 have no Ethernet MAC; PARLIO to PARLIO (S31 16 lanes, C5 8
  lanes, 40 MHz) is the fast path for them. For 80 MS/s to a host see
  [S31 to host at 80 MS/s](../s31-fpga-bridge.md).

## Open points

- Nothing is built: the MII timing at 20 MHz and the claimed 80 to 100 Mbit/s are arithmetic.
- Whether the S31 GMAC accepts a CLKOUT pad as TX_CLK and RX_CLK at once (one pad, two matrix
  inputs, plus the pad's own output) is not checked; the ring needs only TX_CLK from it.
- MII hold time between two MACs (setups A, B and the ring): the sender changes TXD 0 to 25 ns
  after the rising edge of TX_CLK, and the receiver samples on that same edge. Setup fits in a
  40 ns period, hold rests on the matrix and pad delays, which are not checked. Inverting RX_CLK at
  the receiver through the matrix input inversion would sample on the falling edge instead.
- Ring: the second MII clock pad per node is not chosen, the forwarding rate (250 MB/s of DMA at
  1 Gbit/s) is not measured, and the bypass switch for a dead node is not designed.
- One RJ45 for N boards: frames of two buffers forwarded on the S31 are not tested, RX checksum
  offload with partial frames (DT) and jumbo frames on the S31 GMAC are not checked, the PHY part
  is not chosen; the slot format, the discovery frame and the transparent clock are not
  specified.
- Setup B needs the VDDPST_SD level and the GPIO33 and GPIO34 idle level measured first.
- The dual-module board's RGMII clock window (1.0 to 2.6 ns at 125 MHz) is met by a typical
  buffer only; see its README.
