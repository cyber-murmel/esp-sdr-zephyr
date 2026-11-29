# S31 PHY-less Ethernet links

<!-- nav-start -->
Previous: [Ideas from elsewhere](ideas-from-elsewhere.md) · Up: [Reference](index.md) · Next: [S31 to host at 80 MS/s through a Colorlight 5A-75B](s31-fpga-bridge.md)
<!-- nav-end -->

This page designs Ethernet links between ESP32-S31 boards that need no PHY: the GMAC of one board
talks to the GMAC of the other over a few wires. Two jumper setups use boards that exist (two
CoreBoards, or a VIEWE board and a CoreBoard) with the GMAC in MII mode at 100 Mbit/s, and a
dual-module board with RGMII at up to 1000 Mbit/s is the third design.

**Design only, not built or measured.** No wire has been run and no Zephyr code written. The
wiring comes from the schematics, the ESP32-S31 datasheet and the GPIO matrix tables; the rates
come from the clock arithmetic, not from a test. Anything not checked against the hardware says
so.

```{include} _s31-link/01-answer-and-common.md
```

```{include} _s31-link/02-setup-a-coreboard.md
```

```{include} _s31-link/03-setup-b-viewe.md
```

```{include} _s31-link/04-dual-module-and-ring.md
```

```{include} _s31-link/05-one-rj45-for-n-boards.md
```

```{include} _s31-link/06-other-options-and-open-points.md
```

<!-- nav-start -->
Previous: [Ideas from elsewhere](ideas-from-elsewhere.md) · Up: [Reference](index.md) · Next: [S31 to host at 80 MS/s through a Colorlight 5A-75B](s31-fpga-bridge.md)
<!-- nav-end -->
