## Filter attenuation surveys, benches 2026-10-27 and others

Setups of the attenuation plot on [Filters](../../radio/filters.md#attenuation):

- **ESP32-C6, 2026-10-27:** the WHY2025 badge's survey (`apps/pcap`), an 802.15.4 sender as the line. The run used the 40 MHz mode before: the survey's edges, the advertising channels 37 and 39 among them, reached the P4 30 to 50 dB down.
- **ESP32-S31:** a line at a fixed gain and 80 MS/s, one curve per low-pass setting. The widest setting, 54 MHz, was one snapshot per point, with a few dB of scatter. The sources give no date.
- **ESP32-S3:** TX and RX end to end, channel bandwidth mode 2 (cbw 2); a 36 MHz OFDM frame. The sources give no date.

## ESP32-S31 display snapshots, bench (date not recorded)

Setup: S31 snapshots at 8 MS/s with the LO 2 MHz off. The line at 2400 MHz showed at 2408 and at 2392 as strong as at 2400 (-45 dBFS, floor -83). LO - 6 MHz is inside the filter's narrowest setting. So the snapshot settings of [Filters](../../radio/filters.md#esp32-s31-display-snapshots) follow.
