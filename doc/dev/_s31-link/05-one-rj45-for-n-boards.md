## One RJ45 for N boards

A PHY can take one place in the ring. It sits there like a node: its RGMII receive bus (RXC,
RX_CTL, RXD0-3) carries what comes in from the line, its transmit bus (TXC, TX_CTL, TXD0-3) goes
out to the line. The ring becomes a chain between two ends of one Ethernet port, and N boards
share one RJ45: one port for N radios (MIMO). Design only, like the rest of this page.

```mermaid
flowchart LR
    H["Host or switch"] -- "RJ45" --> PRX["PHY<br/>line to RGMII RX"]
    PRX --> N0["Node 0 (head)<br/>GMAC"]
    N0 --> N1["Node 1<br/>GMAC"]
    N1 --> N2["..."]
    N2 --> NL["Node N-1 (tail)<br/>GMAC"]
    NL --> PTX["PHY<br/>RGMII TX to line"]
    PTX -- "RJ45" --> H
```

Frames from the network enter at node 0 (the head). A frame for node k passes nodes 0 to k-1, node
k takes it, and nothing of it reaches the PHY. A frame from node k to the network passes nodes k+1
to N-1 (the tail) and leaves on the wire. The PHY is the extra port that no S31 has: each has one
GMAC.

### What has to hold

- **Traffic between nodes runs downstream only.** A frame from node k to a node before it would
  leave through the tail, and a switch never sends a frame back out of the port it came in on.
  Discovery, command replies and anything else between nodes travel toward the tail; a broadcast of
  a node reaches the network as well. The rule of the plain ring that a sender drops its own frame
  when it comes back does not apply here: nothing comes back.
- **Both ends filter.** The tail passes on only frames that a chain node sent (source MAC is one of
  the chain's), so the network's broadcasts (ARP, DHCP) do not come back out of the same port, where
  a switch would learn the host's MAC address on the wrong port. The head drops frames from the wire
  whose source MAC is a chain MAC: they can only be the chain's own frames looped back by a second
  bridged path in the network.
- **The whole chain runs at the line speed.** A GMAC has one speed setting for RX and TX together
  (MACCR PS and FES, `eth_dwc_ether_1000_core.c`), so a 100 Mbit/s host link brings the head to
  100 both ways, node 1 with it, and so on: all links at 100 Mbit/s. Advertising 1000BASE-T only
  keeps the chain at 1 Gbit/s, but then 100 Mbit/s equipment gets no link at all. The 62.5 MHz
  bring-up clock (500 Mbit/s) cannot run on the two PHY links either: a PHY in 1000 mode drives RXC
  at 125 MHz and expects TXC at 125 MHz. Bring-up at 62.5 MHz is for a chain without the PHY.
- **All upstream traffic shares one link.** The tail forwards everything: about 1 Gbit/s in total
  toward the network for all N nodes. 4 channels of about 230 Mbit/s each fit, 4 channels of
  80 MS/s do not.
- **RX checksum checks off, or errored frames kept.** A partly filled aggregated frame (below) has
  an IP total length larger than its payload. With `CONFIG_ETH_DWC_ETHER_RX_HW_CHECKSUM_EN` the
  driver sets MACCR IPCO and leaves DMAOMR DT clear, and by the DWC databook the GMAC then drops
  frames with an IP payload error. Ring nodes need RX checksum offload off or DT set. Not checked
  on the S31.
- **One node drives MDC and MDIO** to set up the PHY and to read the link state. The internal RGMII
  delays of the PHY replace the delay buffer on its two links.
- **The PHY is a part of its own** on the board with N modules, with its magnetics and RJ45. The
  YT8531 of a CoreBoard cannot take this place: its RGMII traces go straight to the pads of that
  board's S31.

### Patterns from EtherCAT

EtherCAT has the same shape: the master sends from a normal network card, the frame passes every
slave and comes back to the same port. Its slaves forward in hardware while the frame passes (about
1 us per hop); an S31 stores the whole frame and forwards in software (about 12 us per hop at
1 Gbit/s). The protocol ideas carry over, the forwarding speed does not.

1. **One frame for all nodes.** EtherCAT puts the data of many slaves in one frame, and each slave
   reads or writes its own part as the frame passes. Here, for receive:
   - The head starts a UDP datagram with one slot per node, and each node fills its slot for the
     same sample interval. The host gets one packet per sample interval with all N channels,
     aligned for MIMO, and a packet rate N times lower.
   - A node adds its slot without a copy: the received buffer and its own sample buffer go out as
     the two buffers of one TX descriptor. The driver already does this: ring mode with buffer 2
     (TDES1 TBS2, des3) and `CONFIG_ETH_DWMAC_TX_FAST` frames of two buffers. RX strips the FCS
     (MACCR CSTF), so the received buffer has no CRC to splice past. Not tested on the S31.
   - The slot sizes are fixed, so the head writes the final IP total length and header checksum in
     advance. A node whose samples are not ready still appends a full slot (filler) and clears its
     bit; a shorter frame would not match the IP length and the host drops it.
   - On IPv4 the UDP checksum may be 0. IPv6 forbids that (RFC 8200): the tail's TX checksum
     offload fills it in, which covers both buffers because TX runs in store-and-forward mode
     (DMAOMR TSF).
   - Transmit is the reverse: the host sends one frame with N slots, each node takes its slot, and
     the tail drops the rest.
2. **A count of who took part.** An EtherCAT slave increments a working counter in the frame when
   it processes its data. Here each node sets its bit in a mask of valid slots, and the host sees
   at once which channel is missing.
3. **Address by position.** An EtherCAT slave increments an address field as the frame passes, so
   its address is its position. Here a discovery frame from the head gives each node its slot index
   without configuration, and the tail reports N to the host.
4. **Distributed clocks.** In EtherCAT the first slave is the reference, every slave timestamps the
   frame at its ports (which gives the delay of every hop) and corrects its local clock, to well
   under a microsecond. The S31 GMAC timestamps RX and TX in hardware, which
   [tests/bench/ptp_chain](../../../tests/bench/ptp_chain/README.rst) already uses. Plain PTP with the host as master
   does not work here: the path from the host to node k has k software hops, the way back N-1-k, and
   PTP assumes both directions equal (the error is half the difference, tens of microseconds).
   Either every node acts as a PTP transparent clock and adds its residence time (RX to TX
   timestamp, two-step), or the chain syncs the EtherCAT way: one frame timestamped at every node,
   the hop delays added up. This aligns timestamps only: with one crystal per module the samples
   drift in phase, so coherent MIMO still needs a shared 40 MHz reference (bare chips, see
   [other options](#other-options-considered)) or resampling.
5. **Commands that come back confirmed.** An EtherCAT frame returns to the master with the
   counter filled in. Here the host sends a command (for example "start at time T"), each node
   increments the counter, and the tail sends it back to the host as a UDP reply: one frame for N
   nodes, with the confirmation.
6. **Plain IP beside the bus.** EtherCAT tunnels ordinary frames to its slaves (Ethernet over
   EtherCAT). Here the chain carries plain Ethernet frames anyway: only the aggregated stream
   frames are special, everything else (ARP, DHCP, SSH, MCUmgr) is normal traffic of each node.
7. **Routable transport.** EtherCAT also runs over UDP to cross routers. Here data and control are
   UDP/IP from the start, so the stream crosses switches and routers as it is.

### On a normal IP network

- **One MAC and one IP address per node** is the default. To the network the chain is N hosts
  behind one port, like a small switch. Every node runs its own stack and sees every frame from the
  network, and its MAC filter keeps only its own (and broadcasts). Fragments carry the destination
  IP, so each node reassembles its own.
- **One MAC and one IP for the whole chain** is possible, but only the head may run a full IP stack
  toward the network (ARP, ICMP, DHCP, TCP). Otherwise N stacks answer the same frame: N echo
  replies, ICMP port unreachable or a TCP RST from every node that does not own the port. The other
  nodes then take only their own UDP ports through a filter in front of their stack, and get the
  head's DHCP lease and the host's ARP entry from the head. Fragments from the host go to the head,
  which reassembles or drops them, because only the first fragment carries the UDP port.
- **No fragments from the chain.** Everything the chain sends has DF set and fits the MTU: nodes
  that share one source IP pick IP IDs on their own, and the host's reassembly could mix them.
- **Slot size.** MTU 1500 leaves 1472 bytes of UDP payload; the stream header, the slot mask and
  the counter come out of that first, the rest divided by N is the slot. One packet with N channel
  slots is not standard VITA 49.2 (one stream ID per packet): either each slot is a VRT packet of its
  own inside the datagram, or the payload is a format of its own. Jumbo frames where the network
  allows them; whether the S31 GMAC supports them is not checked.
- **Overhead.** Every frame on the wire costs 66 bytes besides its payload (preamble and SFD 8,
  Ethernet header 14, FCS 4, gap 12, IP 20, UDP 8), plus the stream header. One frame of N slots
  instead of N frames of one slot saves (N-1) x 66 bytes per sample interval: for N = 4 and full
  frames 1538 bytes on the wire instead of 1736, about 11 % less. The larger gains are the packet rate at the host and the alignment.
- **Untagged port.** An 802.1Q tag moves every offset by 4 bytes; the chain expects an untagged
  access port, or parses the tag.
- **A slot that is not ready in time** gets filler and a cleared bit, and the frame goes on. Waiting
  would stall every node behind it.

### What EtherCAT does better

- Hardware forwarding: here latency grows by about 12 us per hop.
- An EtherCAT port without link closes the loop by itself. Here a dead node breaks the chain
  unless the board has a bypass switch.
