## Answer

- **A link takes 11 wires and a ground.** Five data lines each way (TXD0 to TXD3 and TXEN, which
  the other end reads as RXD0 to RXD3 and RXDV) and one clock wire. GND is joined, 3V3 and 5V
  never.
- **Rate.** Fixed link, 100 Mbit/s full duplex. The MII clock is 20 MHz (XTAL 40 MHz / 2) or
  25 MHz (APLL) from a CLKOUT channel: about 80 to 100 Mbit/s each way.
- **Setup A** joins two CoreBoards over J2 with a straight 1:1 ribbon. **Setup B** joins the
  VIEWE board to a CoreBoard through the microSD slot and header H1.
- **The dual-module board** ([below](#the-dual-module-board)) puts two WROOM-3 modules on one PCB
  with RGMII between them.
- **A one-way ring** ([below](#one-way-ring)) joins N boards with the one GMAC each: TX to the
  next node, RX from the previous one, frames forwarded in software. With a PHY as one member,
  N boards share one RJ45 port ([below](#one-rj45-for-n-boards)).
- **Zephyr work is not done.** It is listed [below](#zephyr-work-needed-not-done).

## Common to both setups

### One MAC

The S31 has one GMAC. On a CoreBoard the RJ45 (a YT8531 PHY on RGMII, GPIO8 to GPIO19, MDC 5, MDIO
6, PHY reset GPIO7) and the MII link exclude each other at run time. Hold the PHY in reset (GPIO7
low) while MII runs. The wiring of the RJ45 stays as it is.

### Signals and matrix indexes

The MII pads go through the GPIO matrix. The signal indexes (`gpio_sig_map.h`):

| MAC signal | Direction at the MAC | Matrix index | Note |
| --- | --- | --- | --- |
| TXEN | out | 178 | |
| TXD0 to TXD3 | out | 179 to 182 | |
| RXDV | in | 178 | |
| RXD0 to RXD3 | in | 179 to 182 | |
| RX_CLK | in | 184 | |
| TX_CLK | in | 185 | |
| COL | in | 108 | tied low |
| CRS | in | 109 | tied low |
| RXER | in | 183 | tied low |

The CLKOUT channels drive the matrix outputs 184, 185 and 245. The output and input tables are
separate, so output 184 (a CLKOUT channel) and input 184 (RX_CLK) are different signals.

### Roles and clock

In MII both TX_CLK and RX_CLK are inputs of the MAC; a PHY would drive both. With no PHY one board
sources the clock for both:

- **Role A** puts a CLKOUT channel on its clock pad and feeds that same pad back into its own
  TX_CLK and RX_CLK.
- **Role B** takes the clock wire as input to TX_CLK and RX_CLK.

Both ends then run on one clock. A wire of 10 to 20 cm adds about 1 ns, small against the 40 to
50 ns clock period. The MAC is set to 100 Mbit/s full duplex without autonegotiation and no MDIO
traffic; CRS, COL and RXER are tied low through the matrix.

### Wiring rules

- Join **GND only**, never 3V3 or 5V between the boards.
- Short wires (10 to 20 cm), with a GND wire beside the clock.
- The S31 strapping pins 36, 37, 60 and 61 are not used for the link.

### Zephyr work needed (not done)

1. Relax the S31 RGMII-only build assert in `drivers/ethernet/dwc_mac/eth_esp32_dwc_ether_1000.c`.
2. Pinctrl for the MII pads.
3. The GMAC signal macros in `esp32s31-gpio-sigmap.h` (the header has the MDIO and MDC signals
   only).
4. The CLKOUT clock for role A (XTAL / 2 or the APLL).
5. A PHY node `ethernet-phy-fixed-link` with `default-speeds = "100BASE Full-Duplex"`.
