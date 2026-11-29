## Setup B: VIEWE to CoreBoard

The VIEWE board (PLCM-UES31S043H800V480C-U, see [Chip notes](../chips.md#viewe-board)) has no RJ45.
It takes the link through header H1 (2x10) and the TF slot J1, with a microSD breakout adapter in
the slot. The microSD contacts are 1 DAT2, 2 DAT3, 3 CMD, 4 VDD, 5 CLK, 6 VSS, 7 DAT0 and
8 DAT1. Full duplex. **The VIEWE board is role B, the CoreBoard is role A** and sources the clock.

```mermaid
flowchart LR
    subgraph V["VIEWE board (role B)"]
        MV["GMAC in MII mode<br/>GPIO matrix"]
    end
    subgraph C["CoreBoard (role A)"]
        MC["GMAC in MII mode<br/>GPIO matrix"]
        CK["CLKOUT channel on GPIO3<br/>20 MHz (XTAL / 2) or 25 MHz (APLL)"]
    end
    MV -- "TXD0-3, TXEN: GPIO20-23, 25 on the microSD pads (5 wires)" --> MC
    MC -- "TXD0-3, TXEN: J2 14, 16, 18, 20, 22 to H1 GPIO33, 34, 55-57 (5 wires)" --> MV
    CK -- "clock: J2 pin 10 to microSD CLK, GPIO24" --> MV
```

### Wiring

```mermaid
flowchart LR
    subgraph V["VIEWE board"]
        V7["microSD 7 DAT0, GPIO20<br/>TXD0"]
        V8["microSD 8 DAT1, GPIO21<br/>TXD1"]
        V1["microSD 1 DAT2, GPIO22<br/>TXD2"]
        V2["microSD 2 DAT3, GPIO23<br/>TXD3"]
        V3["microSD 3 CMD, GPIO25<br/>TXEN"]
        V33["H1 8 (TX1), GPIO33<br/>RXD0"]
        V34["H1 10 (RX1), GPIO34<br/>RXD1"]
        V55["H1 15, GPIO55<br/>RXD2"]
        V56["H1 16, GPIO56<br/>RXD3"]
        V57["H1 17, GPIO57<br/>RXDV"]
        V5["microSD 5 CLK, GPIO24<br/>TX_CLK and RX_CLK in"]
        VG["H1 5, 6 and microSD 6 VSS<br/>GND"]
    end
    subgraph C["CoreBoard J2"]
        C13["13 GPIO47<br/>RXD0"]
        C15["15 GPIO45<br/>RXD1"]
        C17["17 GPIO43<br/>RXD2"]
        C19["19 GPIO40<br/>RXD3"]
        C21["21 GPIO39<br/>RXDV"]
        C14["14 GPIO48<br/>TXD0"]
        C16["16 GPIO46<br/>TXD1"]
        C18["18 GPIO44<br/>TXD2"]
        C20["20 GPIO42<br/>TXD3"]
        C22["22 GPIO38<br/>TXEN"]
        C10["10 GPIO3<br/>CLKOUT"]
        CG["8, 33, 34<br/>GND"]
    end
    V7 ---|"BA_D0, VIEWE to CoreBoard"| C13
    V8 ---|"BA_D1"| C15
    V1 ---|"BA_D2"| C17
    V2 ---|"BA_D3"| C19
    V3 ---|"BA_EN"| C21
    V33 ---|"AB_D0, CoreBoard to VIEWE"| C14
    V34 ---|"AB_D1"| C16
    V55 ---|"AB_D2"| C18
    V56 ---|"AB_D3"| C20
    V57 ---|"AB_EN"| C22
    V5 ---|"CLK"| C10
    VG ---|"GND"| CG
```

### Netlist

| Net | Board, connector, pin | GPIO | Signal role |
| --- | --- | --- | --- |
| BA_D0 | VIEWE, microSD 7 (DAT0) | 20 | TXD0 (out) |
| BA_D0 | CoreBoard, J2-13 | 47 | RXD0 (in) |
| BA_D1 | VIEWE, microSD 8 (DAT1) | 21 | TXD1 (out) |
| BA_D1 | CoreBoard, J2-15 | 45 | RXD1 (in) |
| BA_D2 | VIEWE, microSD 1 (DAT2) | 22 | TXD2 (out) |
| BA_D2 | CoreBoard, J2-17 | 43 | RXD2 (in) |
| BA_D3 | VIEWE, microSD 2 (DAT3) | 23 | TXD3 (out) |
| BA_D3 | CoreBoard, J2-19 | 40 | RXD3 (in) |
| BA_EN | VIEWE, microSD 3 (CMD) | 25 | TXEN (out) |
| BA_EN | CoreBoard, J2-21 | 39 | RXDV (in) |
| AB_D0 | VIEWE, H1-8 (TX1) | 33 | RXD0 (in) |
| AB_D0 | CoreBoard, J2-14 | 48 | TXD0 (out) |
| AB_D1 | VIEWE, H1-10 (RX1) | 34 | RXD1 (in) |
| AB_D1 | CoreBoard, J2-16 | 46 | TXD1 (out) |
| AB_D2 | VIEWE, H1-15 | 55 | RXD2 (in) |
| AB_D2 | CoreBoard, J2-18 | 44 | TXD2 (out) |
| AB_D3 | VIEWE, H1-16 | 56 | RXD3 (in) |
| AB_D3 | CoreBoard, J2-20 | 42 | TXD3 (out) |
| AB_EN | VIEWE, H1-17 | 57 | RXDV (in) |
| AB_EN | CoreBoard, J2-22 | 38 | TXEN (out) |
| CLK | VIEWE, microSD 5 (CLK) | 24 | TX_CLK and RX_CLK (in, one pad, two matrix inputs) |
| CLK | CoreBoard, J2-10 | 3 | CLKOUT (out) |
| GND | VIEWE, H1-5, H1-6, microSD 6 (VSS) | | ground |
| GND | CoreBoard, J2-8, 33, 34 | | ground |

### Cautions

- Keep SD_CTRL (GPIO60) high. That leaves SD_3V3 off, so its 51 kOhm pull-ups are dead.
- The pads GPIO20 to GPIO25 sit on the VDDPST_SD supply. Its I/O level is register-selectable
  (1.8 V or 3.3 V) and must be 3.3 V: set it and measure it before connecting.
- GPIO33 and GPIO34 are USB-Serial-JTAG pads. The VIEWE dtsi disables `usb_serial`; check the
  idle level of the pads before connecting.
- Never connect CN8's VCC_IN (up to 24 V).
- Avoid GPIO36 and 54 (driven by the RS-485 and CAN transceivers), GPIO59 (CH340 TXD) and
  GPIO61 (BOOT strap).
- The CoreBoard side keeps the notes of setup A: pins 9, 11, 12 open, no 3V3, 5V, console or strap
  pins, the diag16 conflict.

### Fallback without the breakout

Without the microSD adapter the VIEWE board can only send, from header H1 alone: the clock in on
GPIO33 (pin 8), TXEN on GPIO34 (pin 10), TXD0 to TXD2 on GPIO55 to GPIO57 (pins 15 to 17) and TXD3
on GPIO0 (pin 7), with the I2C and the touch controller off. The CoreBoard side is the same as
above: J2 pins 13, 15, 17, 19 and 21 for TXD0 to TXD3 and TXEN, pin 10 for the clock.
