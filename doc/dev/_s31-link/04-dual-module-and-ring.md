## The dual-module board

A third design leaves the jumpers behind: one PCB with two ESP32-S31-WROOM-3 modules, their GMACs
joined in RGMII at up to 1000 Mbit/s, with no PHY. The bring-up clock is planned at 62.5 MHz
(MPLL 500 MHz / 8, 500 Mbit/s); that needs a driver change, as the driver makes its RGMII
reference clock from the APLL today (`CONFIG_ETH_ESP32_DWC_RGMII_REF_MHZ`). Each direction carries its own clock, delayed at the receiver by a
74LVC1G34 buffer or a trace meander.

The design files are in [hw/s31-dual-rgmii](../../../hw/s31-dual-rgmii/README.md): a netlist
generator (`gen_netlist.py`) that is the single source for the KiCad netlist, the CSV netlist and
the bill of materials, and the README with the layout rules, the bring-up steps and the open
risks. Design only, not built or measured.

![Block diagram of the dual-module board](../../hw/s31-dual-rgmii/block-diagram.svg)

![Wiring diagram of the dual-module board, pin by pin](../../hw/s31-dual-rgmii/wiring-diagram.svg)

## One-way ring

N boards in a ring: the TX bus of each node goes to the RX bus of the next, the last node closes
the ring to the first. A full-duplex MAC treats TX and RX as two independent buses, so nothing
needs both directions on one cable to reach the same neighbour, and the one GMAC per chip is
enough. Design only, like the rest of this page.

```mermaid
flowchart LR
    N0["Node 0<br/>GMAC"] -- "TX to RX" --> N1["Node 1<br/>GMAC"]
    N1 -- "TX to RX" --> N2["Node 2<br/>GMAC"]
    N2 -- "TX to RX" --> N3["Node 3<br/>GMAC"]
    N3 -- "TX to RX, closes the ring" --> N0
```

### Clocking

- **RGMII.** Each node drives its own TXC from its own crystal, and that wire is the RXC of the next
  node. The RX FIFO of the MAC crosses the clock domains as it does behind a PHY: there is no
  common clock. Every receiver needs its own RXC delay (a 74LVC1G34 or a meander, as on the
  [dual-module board](#the-dual-module-board)). At 125 MHz DDR this is a PCB with N modules, not
  jumper wires; the 62.5 MHz bring-up clock (500 Mbit/s) relaxes the timing.
- **MII.** Each node is role A of its outgoing link: its CLKOUT pad feeds its own TX_CLK and goes
  out as the RX_CLK of the next node. So every node needs two clock pads, CLKOUT out and RX_CLK in
  (setup A needs one clock pad per board); the second pad is not chosen. Whether a CLKOUT pad can
  also feed TX_CLK is not checked (see [open points](#open-points)), nor is the hold time between
  two MACs (below).
- **Wiring between CoreBoards.** With the same pin map on every node (TX on the odd J2 pins 13 to
  21, RX on the even pins 14 to 22, as board A of setup A), the odd pins of one board go to the
  even pins of the next. Each J2 then has two neighbours, so this is single jumper wires, not a
  1:1 ribbon.

### Forwarding

The DWC GMAC has no switch or cut-through; forwarding is software.

- Every node receives all ring frames (promiscuous, or one ring multicast address), keeps those
  for itself and sends the rest on. Without a copy: the RX buffer is handed to a TX descriptor and
  a fresh buffer goes back to the RX ring.
- A frame must leave the ring: the sender drops its own frame when it comes back, or a hop count in
  the frame ends it. Broadcasts circulate forever otherwise.
- Store and forward costs one frame time per hop (about 12 us for 1500 bytes at 1 Gbit/s, 120 us
  at 100 Mbit/s) plus the software time.
- Full rate through one node means 1 Gbit/s in and 1 Gbit/s out, about 250 MB/s of DMA in
  internal SRAM. Whether the S31 sustains that is not measured; the RJ45 baseline (below) comes
  first.
- Every node sends on its own crystal. A node whose upstream runs a few ppm fast cannot forward a
  full line rate forever: its TX queue grows. The slowest clock in the ring sets the limit, so
  sustained transit traffic stays a little under C (some 1e-5 of C for crystals of 10 ppm).

### Throughput

With link rate C:

- **Neighbour traffic** (a processing pipeline: node k sends to node k+1) gets C on every hop
  (just under C, see the crystals above).
  This is what the ring is good at.
- **Uniform traffic** (every node to every other) takes N/2 hops on average: the ring carries 2C
  in total, about 2C/N per node.
- The upstream neighbour is N-1 hops away.

### Limits

- **No reverse direction on the same MAC.** Splitting the lanes (TXD0-1 downstream, TXD2-3
  upstream, 2 lanes at 125 MHz DDR = 500 Mbit/s each way) does not work: the MAC sends one frame
  stream with every nibble across all four lanes, and the receiving MAC needs all four lanes of
  the same frame. A second ring the other way needs a second interface on every node: PARLIO
  (16 lanes at 40 MHz, framing and CRC in software). USB HS does not close a ring: each node would
  be host on one link and device on the other, and one OTG controller takes one role on one port at
  a time. It stays a point-to-point option (480 Mbit/s, NCM host class not written).
- **One dead node breaks the ring.** A bus switch per node (for example a 74CBTLV3257) that joins
  its upstream and downstream sides while the node is off keeps the ring closed; not designed.
- The RJ45 of a CoreBoard uses the same GMAC, so a node in the ring has no RJ45 Ethernet at the
  same time.
