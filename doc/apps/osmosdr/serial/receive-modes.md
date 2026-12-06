# osmosdr serial reference

<!-- nav-start -->
Previous: [osmosdr serial reference](index.md) · Up: [osmosdr serial reference](index.md) · Next: [osmosdr on the ESP32-P4](../../../../apps/osmosdr/doc/p4.rst)
<!-- nav-end -->

Part of the reference of [osmosdr serial](../../../../apps/osmosdr/doc/serial.rst).

## Receive modes

### Triggered snapshots

On the ESP32-C6 (`CONFIG_ZSDR_TRIG`, `include/zsdr/zsdr_trig.h`),
`ZSDR_MODE_TRIGGER` keeps the whole 80 MS/s, but only around bursts.

- `ZSDR_REQ_SET_TRIGGER` sets the threshold, a multiple of the quiet baseline, 8 by default.
- The newest `ZSDR_TRIG_SAMPLES` (16320) samples go to the host as 8 int8 blocks flagged
  `ZSDR_BLK_TRIGGER`, the first also `ZSDR_BLK_GAP`.
- Their index counts from the trigger (negative before it).
- In the office's 2.4 GHz Wi-Fi the WHY badge's P4 received 52 a second with none broken.

On the host: `zsdr_usb trig` and the Soapy stream argument `trigger=` (see
[osmosdr](../../../../apps/osmosdr/README.rst)). [Snapshots](../../../samples/snapshots.md) describes
the detection and the dead time.

### Gapless 80 MS/s

`ZSDR_MODE_GAPLESS` (`include/zsdr/zsdr_gapless.h`, after upstream's ring and
h0m3us3r's eSpDR) receives the whole 80 MHz gapless and keeps what stands out, as
`ZSDR_BLK_SEG` blocks of segments (`zsdr_seg.h`).

- The WHY2025 badge's C6 (SDIO) is built for it by default: its board configuration holds what
  `gapless.conf` sets.
- Another C6 on SDIO takes it with `-DEXTRA_CONF_FILE=gapless.conf`.

`tools/zsdr_usb gapless` records the blocks through
[osmosdr on the P4](../../../../apps/osmosdr/doc/p4.rst), and `tools/gapless.py` checks them: with a
carrier on air, its phase across the gaps proves every segment's index.

[Gapless receive](../../../samples/rings.md) describes the ring, the window selection, the
servos and the measurements; [Burst gating and detection](../../../modem/burst-gating.md) the width sorting.

### Gapless settings

| Setting | Effect |
| --- | --- |
| `ZSDR_REQ_SET_GAPLESS` | what is kept: two servos keep 5 to 10 % headroom, the threshold against the link's budget and, with automatic gain, the receive gain against full scale |
| `ZSDR_GAPLESS_F_HALF` | 40 MS/s, every other sample without a filter; every index, count and window of the run on the 40 MS/s axis |
| `ZSDR_GAPLESS_F_WIDE` | width sorting, off by default: a signal wider than some 10 MHz (Wi-Fi) goes to the link as a 4-pair `ZSDR_SEG_WIDE` record in place of its samples |
| `CONFIG_ZSDR_GAPLESS_THR_LINK_PCT` | how full the link may get (95 %) |
| `CONFIG_ZSDR_GAPLESS_THR_LOST_PCT` | the share of the kept samples the CPU may lose in a period before the threshold rises (5 %) |

### Gapless on the C5

On the C5, `-DEXTRA_CONF_FILE=diag.conf` (`CONFIG_APP_RX_DIAG`) receives through the modem's
diagnostic bus instead. [Gapless receive](../../../samples/rings.md) describes the
diagnostic-bus ring and its measurements.

<!-- nav-start -->
Previous: [osmosdr serial reference](index.md) · Up: [osmosdr serial reference](index.md) · Next: [osmosdr on the ESP32-P4](../../../../apps/osmosdr/doc/p4.rst)
<!-- nav-end -->
