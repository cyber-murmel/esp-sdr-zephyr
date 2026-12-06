## Level and noise floor per index, bench 2026-11-11

Setup: the Ubertooth app on a XIAO ESP32-S3 in a busier office. One transmitter at a fixed power, a XIAO ESP32-C6, read against the gain index. The nine levels are the table on [Gain](../../radio/gain.md#level-per-index).

- At index 60 the host's Bluetooth adapter (a metre away, some +10 dBm) and the C6 at its default power arrive at full scale (the RSSI pins at -64 to -65 dBm on the placeholder scale). Their packets come out with bit errors or not at all; no CONNECT_IND of the host was caught in five tries.
- The noise floor was read with `ubt rx floor` at 2480 MHz.
- The ambient advertisers were on channels 37 and 38, in interleaved 15 s runs.

## C6 packets against analog gain, bench (date not recorded)

Setup: the WHY2025 badge on a desk, in the `apps/pcap` channel mode ([pcap internals](../../apps/pcap-internals.md)); automatic gain means gain 60 there. Packets were decoded on channel 37 in 10 s at each analog gain. The table is on [Gain](../../radio/gain.md#packets-against-analog-gain).

- The sender that clipped at 18 dB of digital gain was an 802.15.4 sender on the desk.
- The digital-gain runs were on channel 37 for 15 s each.

## AGC idles high, bench 2026-11-11

Setup of the S3 result: the Ubertooth app of the first entry, on the same XIAO ESP32-S3. The values are on [Gain](../../radio/gain.md#agc-idles-high). The sources of the S31 and C5 values give no date.

## Lost forced gain, bench (date not recorded)

The loss was seen after minutes of traffic on either board of the S3 link. The AGC force register is `0x6001c02c`.

- A ring run re-forces between units: every 20 ms when it sends bursts, every second when it only receives. `apps/chancap`'s 128 us units dropped a few samples at each re-force.
- The library's check lives in `esp_sdr_rx_gain_refresh()` in `lib/esp_sdr/src/esp_sdr_rx.c`, with `GAIN_REFRESH_MS`.

## Clip guard doubling, bench 2026-11-12, night

The Ubertooth app's guard holds twice as long each time it has to step down again within a minute of stepping up, from 10 s up to 160 s. The board did not put the doubling to the test.

- Setup: sniffing channel 39 under the guard while the host scanned 3 s in every 40.
- Advertisers near the S3 took either version of the guard, with or without the doubling, down to the last level (gain 36) within seconds.
- Those advertisers had random addresses and printed -41 to -50 dBm, 16 to 25 dB past full scale at gain 60. They held the gain there while they did not pause for 10 s.
- The old guard, given two such pauses, climbed and came back down twice: 7 changes and 225 packets at full scale in 4 minutes, against 3 and 12.

## Receive headroom, bench (date not recorded)

Setup: through the 30 dB attenuator of the S3 link, at TX step 4. The gain values are on [Gain](../../radio/gain.md#receive-headroom).
