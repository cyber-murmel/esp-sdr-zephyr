## Setup A: CoreBoard to CoreBoard over J2

Two ESP32-S31-Function-CoreBoard-1 boards, J2 (2x20, 2.54 mm) joined by a straight 1:1 ribbon, pin
N to pin N. Check each wire by continuity before power. Board A is role A (it sources the clock).

```mermaid
flowchart LR
    subgraph A["CoreBoard A (role A)"]
        MACA["GMAC in MII mode<br/>GPIO matrix"]
        CLKA["CLKOUT channel<br/>20 MHz (XTAL / 2) or 25 MHz (APLL)"]
        PHYA["YT8531 and RJ45<br/>held in reset, GPIO7 low"]
    end
    subgraph B["CoreBoard B (role B)"]
        MACB["GMAC in MII mode<br/>GPIO matrix"]
        PHYB["YT8531 and RJ45<br/>held in reset, GPIO7 low"]
    end
    MACA -- "bus X: TXD0-3, TXEN (5 wires)" --> MACB
    MACB -- "bus Y: TXD0-3, TXEN (5 wires)" --> MACA
    CLKA -- "clock, J2 pin 10<br/>also into A's TX_CLK and RX_CLK" --> MACB
```

### Wiring

```mermaid
flowchart LR
    subgraph A["CoreBoard A, J2"]
        A13["13 GPIO47<br/>TXD0"]
        A15["15 GPIO45<br/>TXD1"]
        A17["17 GPIO43<br/>TXD2"]
        A19["19 GPIO40<br/>TXD3"]
        A21["21 GPIO39<br/>TXEN"]
        A14["14 GPIO48<br/>RXD0"]
        A16["16 GPIO46<br/>RXD1"]
        A18["18 GPIO44<br/>RXD2"]
        A20["20 GPIO42<br/>RXD3"]
        A22["22 GPIO38<br/>RXDV"]
        A10["10 GPIO3<br/>CLKOUT, TX_CLK, RX_CLK"]
        AG["8, 33, 34, 37, 38<br/>GND"]
    end
    subgraph B["CoreBoard B, J2"]
        B13["13 GPIO47<br/>RXD0"]
        B15["15 GPIO45<br/>RXD1"]
        B17["17 GPIO43<br/>RXD2"]
        B19["19 GPIO40<br/>RXD3"]
        B21["21 GPIO39<br/>RXDV"]
        B14["14 GPIO48<br/>TXD0"]
        B16["16 GPIO46<br/>TXD1"]
        B18["18 GPIO44<br/>TXD2"]
        B20["20 GPIO42<br/>TXD3"]
        B22["22 GPIO38<br/>TXEN"]
        B10["10 GPIO3<br/>TX_CLK, RX_CLK"]
        BG["8, 33, 34, 37, 38<br/>GND"]
    end
    A13 ---|"AB_D0, A to B"| B13
    A15 ---|"AB_D1, A to B"| B15
    A17 ---|"AB_D2, A to B"| B17
    A19 ---|"AB_D3, A to B"| B19
    A21 ---|"AB_EN, A to B"| B21
    A14 ---|"BA_D0, B to A"| B14
    A16 ---|"BA_D1, B to A"| B16
    A18 ---|"BA_D2, B to A"| B18
    A20 ---|"BA_D3, B to A"| B20
    A22 ---|"BA_EN, B to A"| B22
    A10 ---|"CLK, A to B"| B10
    AG ---|"GND"| BG
```

### Netlist

| Net | Board, connector, pin | GPIO | Signal role |
| --- | --- | --- | --- |
| AB_D0 | A, J2-13 | 47 | TXD0 (out) |
| AB_D0 | B, J2-13 | 47 | RXD0 (in) |
| AB_D1 | A, J2-15 | 45 | TXD1 (out) |
| AB_D1 | B, J2-15 | 45 | RXD1 (in) |
| AB_D2 | A, J2-17 | 43 | TXD2 (out) |
| AB_D2 | B, J2-17 | 43 | RXD2 (in) |
| AB_D3 | A, J2-19 | 40 | TXD3 (out) |
| AB_D3 | B, J2-19 | 40 | RXD3 (in) |
| AB_EN | A, J2-21 | 39 | TXEN (out) |
| AB_EN | B, J2-21 | 39 | RXDV (in) |
| BA_D0 | A, J2-14 | 48 | RXD0 (in) |
| BA_D0 | B, J2-14 | 48 | TXD0 (out) |
| BA_D1 | A, J2-16 | 46 | RXD1 (in) |
| BA_D1 | B, J2-16 | 46 | TXD1 (out) |
| BA_D2 | A, J2-18 | 44 | RXD2 (in) |
| BA_D2 | B, J2-18 | 44 | TXD2 (out) |
| BA_D3 | A, J2-20 | 42 | RXD3 (in) |
| BA_D3 | B, J2-20 | 42 | TXD3 (out) |
| BA_EN | A, J2-22 | 38 | RXDV (in) |
| BA_EN | B, J2-22 | 38 | TXEN (out) |
| CLK | A, J2-10 | 3 | CLKOUT (out) and TX_CLK, RX_CLK (in) |
| CLK | B, J2-10 | 3 | TX_CLK, RX_CLK (in) |
| GND | A and B, J2-8, 33, 34, 37, 38 | | ground |

### Notes

- Leave J2 pins 9, 11 and 12 (GPIO0, 49 and 1) unconnected as guards.
- J2 pin 7 (GPIO2) is the PPS output of [tests/bench/ptp_chain](../../../tests/bench/ptp_chain/README.rst); keep
  it free.
- Do not connect J2 3V3 (pins 35, 36) or 5V (pins 39, 40), the console pins 3 and 4, or the strap
  pins 5, 6, 23 and 24.
- **Conflict.** The default pads of `esp_sdr_diag16` and the planned C5 link use the same J2
  pins, so neither can run with this link on the same pair of boards.
  The diag16 pads include GPIO38, 39, 40, 42, 43, 44, 47 and 48; the C5 plan uses J2 pins 14 to 24. The diag16 notes also record that lines on GPIO45 and 46 came out mixed with others
  at 40 MS/s; whether that matters at the 20 to 25 MHz of MII is not known.
