# ubertooth internals: first measurements and other bugs

<!-- nav-start -->
Previous: [ubertooth internals: demodulator bugs and bench logs](ubertooth-internals-bugs.md) · Up: [ubertooth internals](ubertooth-internals.md) · Next: [pcap](../../apps/pcap/README.rst)
<!-- nav-end -->

First measurements, the bugs that are not the demodulator's and the open points of the [ubertooth](../../apps/ubertooth/README.rst) app, oldest run first. Read it to see the runs behind the README's figures and each bug with its fix.

Part of [ubertooth internals](ubertooth-internals.md). Figures are measured (M) on a board unless marked otherwise.

## Summary

| Entry | Date | Headline | Grade |
| --- | --- | --- | --- |
| [Spectrum analyzer and advertiser](#spectrum-analyzer-and-advertiser-2026-10-14) | 2026-10-14 | about 84 sweeps/s; a host adapter lists the advertiser | M |
| [Modes with the upstream tools](#modes-with-the-upstream-tools-2026-11-11) | 2026-11-11 | every mode ran; 1662 and 1845 packets in 15 s of sniffing | M |
| [Levels](#levels) | 2026-11-11 | stream at -52 dBFS a bin at gain 60; RSSI and spectrum calibration | M; calibration not measured |
| [Following connections](#following-connections-2026-11-11) | 2026-11-11 | a packet in 59 % of a 1M connection's events (README: 60 to 80 %, disputed) | M |
| [Boxcar against every 4th pair](#boxcar-against-every-4th-pair-2026-11-12) | 2026-11-12 | some 3 dB at the edge of sensitivity | M |
| [The modes' retune](#the-modes-retune-2026-11-12) | 2026-11-12 | 8.8 ms down to 5.8 to 6.0 ms | M |
| [Caught CONNECT_INDs](#caught-connect_inds-date-not-recorded) | not recorded | the README's figure; no counts kept | M (as reported) |
| [Bugs found](#bugs-found) | mostly undated | five bugs, all fixed (the demodulator's are in [the bench logs](ubertooth-internals-bugs.md#demodulator-bugs)) | n/a |

The 59 % and the README's 60 to 80 % are one disagreement. Its home is the [following entry](#following-connections-2026-11-11).

## Status and open points

- Every mode the radio can do runs on a board, connection following included (1M PHY, as an
  Ubertooth One).
- The ring's boxcar fits CPU 1's budget: 9 of 15 cycles a pair.
- Following catches as many CONNECT_INDs as sniffing (about 90 %, [no counts kept](#caught-connect_inds-date-not-recorded)) and misses about 1 % of a
  connection's events (the C6 close by; M, 0.9 % against 9.7 % before the fix in [Fix and result](ubertooth-internals-bugs.md#fix-and-result), and about 12 % and 10.6 % in the [boxcar comparison](#boxcar-against-every-4th-pair-2026-11-12)).
- CPU 0's hot flash code sits in a block of its own at a fixed instruction cache position, and the
  stream it loses no longer follows the rest of the layout.
- The demodulator's place against its cycle budget and against the simulator's genie is in
  [GFSK and Bluetooth LE](../modem/gfsk.md).

### Not done

- A gain control for nearby transmitters that is measured working. The clip guard
  (`ubt rx gain guard`) holds longer for sources in bursts now; the channel at DC needs it more.
- The hot block's list from the BR and promiscuous modes.
- RSSI and spectrum level calibration with a source of known power.
- The demodulator's timing and estimation: [GFSK and Bluetooth LE](../modem/gfsk.md).

## Measurements

Oldest first.

### Spectrum analyzer and advertiser, 2026-10-14

On a XIAO ESP32-S3 (A4CB8FD1C700). The retune times, ring start, noise floor and DC spur measured
on the same board and day are in [Tuning](../radio/tuning.md) and
[Impairments](../radio/impairments.md).

#### Spectrum analyzer

- `ubertooth-specan -l 2402 -u 2480` against the board: the serial version (retune, capture, 32
  frames, FFT per placement), two placements, 2428 and 2455 MHz.
- 504 complete sweeps in 6 s, ascending 2402 to 2480 MHz, about 84 sweeps/s.
- About 11.9 ms per sweep: two retunes of 3.8 ms, two captures of 0.2 ms, two times 32 frames of FFT
  and the rest.
- Overlapping the FFT with the next retune would reach about 135 sweeps/s.
- The levels are relative: the full scale reference of the byte is a guess (`ubt specanfs`) until a
  source of known power is available.

#### Advertiser

- `ubertooth-btle -s22:44:66:88:aa:cc -A38`: ADV_IND, flags 05, every 100 ms on 2426 MHz, LO at
  2422 MHz, TX gain step 6.
- The host's Bluetooth adapter (`bluetoothctl scan on`) lists "Device 22:44:66:88:AA:CC (public)"
  with AdvertisingFlags 05.
- So the whitening, CRC-24, GFSK modulator, DAC and RF all work as a BLE advertiser.
- TX_TEST (PRBS9 loop on 2441 MHz) starts and stops; its output was not observed.

### Modes with the upstream tools, 2026-11-11

On a XIAO ESP32-S3 with panel (A4CB8FD1D880), in an office. The tools are the nixpkgs Ubertooth
host tools with the project USB ID (bench recipe in [ubertooth](../../apps/ubertooth/README.rst)).
Every mode logs on the shell's port when it ends, among other things the samples lost and the
demodulator's cycles per sample.

| Mode | Run | Result |
| --- | --- | --- |
| `ubertooth-btle -n -A38` | 15 s, twice | 1662 and 1845 packets (3 and 9 % bad CRC), 7 and 17 % of the stream lost |
| `ubertooth-btle -p` | 60 s on 2440 MHz | access address af9aa4d7 of a connection on the air, its CRCInit 3a6859; the interval stage did not settle (the channel was visited 890 to 1020 ms apart: not all 37 channels with selection #1) |
| `ubertooth-btle -f -A37` | 90 s | listened; no connection came along (two Apple advertisements with a damaged type field read as CONNECT_REQ by the host, rightly not followed: bad CRC) |
| `ubertooth-rx -z` | 22 s, sweep, the host's adapter in inquiry | the GIAC LAP 9e8b33 hundreds of times on the inquiry channels, err 0 to 2, and a piconet in the office (LAP 015f99, UAP 68 recovered); 547 hops (25 Hz) |
| `ubertooth-afh -l 015f99 -u 68` | 25 s | the channel map built up and followed by the host |
| `ubertooth-specan -l 2402 -u 2480` | 6 s | 505 sweeps, 2402 to 2480 MHz ascending (the first packet stale) |
| `ubertooth-util -q80` | | the three Wi-Fi channels read every sweep; with the placeholder calibration nothing reaches -80 dBm ([Levels](#levels)) |

The demodulator's cycles in these modes are in [GFSK and Bluetooth LE](../modem/gfsk.md).

### Levels

On the same board, 2026-11-11:

- The stream at gain 60 reads -52 dBFS a bin (in-channel -44.5), about 13 dB above the October
  numbers of the board without a panel.
- The noise floor the modes set their squelch from follows the channel: pwr 100 to 136 on busy
  advertising channels.
- The spectrum analyzer's placeholder full scale puts the noise at -120 dBm and nearby Wi-Fi at
  -94 dBm, some 30 dB below the stream's placeholder (`UBT_RSSI_K_DEFAULT`).
- Neither is checked against a known source.

### Following connections, 2026-11-11

In the afternoon, in a busier office. The bench:

- a XIAO ESP32-C6 as a connectable peripheral that advertises on channel 39 only, at -15 dBm
  (scratch app, Zephyr's controller, no pairing);
- the host's adapter (Intel, Linux) connecting to it again and again with `bluetoothctl`;
- the S3 running `ubertooth-btle -f -A39`, or `-n` to compare.

The C6 pins every second connection to the 1M PHY; left alone, the host moves each to 2M.

| What | Result |
| --- | --- |
| A 1M connection (45 ms interval, CSA #2, channel map 22 to 36) | followed from the CONNECT_IND to its end, 25 s, 480 packets, a packet in 59 % of the events; LL_CHANNEL_MAP_IND and LL_PHY_UPDATE_IND (no change) decoded on the way |
| A connection moved to 2M | followed until the LL_PHY_UPDATE_IND, then `PHY change` and back to advertising (when the update was missed: `timeout`) |
| CONNECT_INDs caught, gain 40 | sniffing 55 of 70 (79 %); following 28 of 97 before the fix ([Bugs found](#bugs-found)), 1 to 5 of 6 per minute after it, as sniffing then |
| Long (37 byte PDU) against short (24) advertisements | 335 against 365 a minute at gain 40, 274 against 305 at gain 60: length costs some 10 % |

The ubertooth README quotes a packet in 60 to 80 % of the events of such a connection and marks it disputed against this entry's 59 %. This entry holds the count; the log has no second run to settle it.

The gain against level and the noise floor measured on this bench are in [Gain](../radio/gain.md).

### Boxcar against every 4th pair, 2026-11-12

The ring's two decimations on the board, the night the boxcar replaced every 4th pair (why and at
what CPU cost: [Gapless receive](../samples/rings.md)). `ubt rx sum off` restored the earlier ring
for the comparison.

| | Every 4th pair (LO +3 MHz) | Boxcar (LO -5 MHz, units of 2048; 3072 since) |
| --- | --- | --- |
| Noise floor, `ubt rx floor`, 2480 MHz, gain 60 | -63.6 / -64.4 dBFS a bin | -67.2 / -67.4 |
| The C6 at -15 dBm on channel 39, gain 27 (the edge), good advertisements in 10 s, four runs | 20, 13, 16, 9 | 73, 74, 62, 78 |
| Gain 30 | 104 to 116 | 108 |
| Busy channels 37 and 38, gain 60, good packets in 4 x 15 s | 9528 | 10658 |
| Following: events, missed; CONNECT_INDs caught | 737, 12.8 %; 15 of 24 | 764, 10.6 %; 16 of 24 |

- Some 3 dB at the edge of sensitivity: the knee moved by about 3 gain steps (the low steps are not
  quite 1 dB each).
- More packets on busy channels, following as before.

### The modes' retune, 2026-11-12

Measured at night:

- A retune of the modes (tune request to the stream's first sample) took 8.8 ms, of which the
  library's retune is 4.2: its 3 ms of settling and a calibration.
- The radio thread retuned twice: `esp_sdr_rx_set_gain()` retunes too, to apply the gain, which
  every retune applies already.
- The stop waited 1 ms for the ring before it asked it to stop.
- Now it sets the gain only when it changes and asks first: 5.8 to 6.0 ms (stop 0.3 to 0.4, retune
  4.2, the ring's start and the first unit the rest).
- The slowest of a follow's hops takes 5.1 ms against 10.
- The events a follow misses stayed at about 12 %, and it caught fewer CONNECT_INDs than sniffing.
  The cause was the squelch's gate after a retune, in
  [Squelch gate after a retune](ubertooth-internals-bugs.md#squelch-gate-after-a-retune).

### Caught CONNECT_INDs, date not recorded

The ubertooth README quotes about 90 % of the CONNECT_INDs caught, by following and by sniffing, in an office at night at gain 40 (M as reported). The log has no counts, run lengths or date for it. The counted runs at gain 40 are in the [following entry](#following-connections-2026-11-11) (sniffing 79 %, following before the fix) and in [Fix and result](ubertooth-internals-bugs.md#fix-and-result) (29 of 32 after it).

## Bugs found

All of these are fixed. The demodulator's bugs (the look-ahead after a gap, the noise floor tracker, the squelch gate) and the squelch floor are with the bench logs in [demodulator bugs](ubertooth-internals-bugs.md#demodulator-bugs).

### Sample ring reader

#### Three reads of the writer's position

- Problem: the reader read the writer's position three times when it dropped a damaged chunk.
- Symptom: the gap it reported and its new position disagreed, and the demodulator's time drifted.
- Fix: fixed.

#### A hole recorded in between

Found 2026-11-12, night.

- Problem: the reader read the writer's position before the record of a hole in the stream. A hole
  recorded in between put the reader ahead of the writer. The sink records one at the start of every
  run: its first unit begins a little after pair 0.
- Symptom: the next read took that as a lap, a gap of some 2^32 samples. The stream's clock, and
  with it the follower's, was off by a thousand seconds, and once a follow never retuned again. It
  came with the hundreds of retunes of a follow.
- Fix: fixed.
- Check: the follow runs on this page are after the fix.

### Threads and callbacks

#### Pinned too late

- Problem: the mode thread was pinned after it had started, which fails silently.
- Symptom: it could run on CPU 1.
- Fix: fixed.

#### The clock callback's context

- Problem: the BLE finder's clock callback got the promiscuous mode's context.
- Symptom: a division by zero.
- Fix: fixed.

#### le_conn's clock conversion

- Problem: in follow mode le_conn's clock conversion (two 64 bit divisions, some 800 cycles) ran on
  every poll, even without a packet or a connection.
- Symptom: on the advertising channel that margin decided whether the ring overflowed during an
  advertisement and the CONNECT_IND behind it: samples lost 3.6 % sniffing, 11.7 % following;
  CONNECT_INDs 15 of 24 against 3 of 24, interleaved.
- Fix: it runs only when there is something for it now.

<!-- nav-start -->
Previous: [ubertooth internals: demodulator bugs and bench logs](ubertooth-internals-bugs.md) · Up: [ubertooth internals](ubertooth-internals.md) · Next: [pcap](../../apps/pcap/README.rst)
<!-- nav-end -->
