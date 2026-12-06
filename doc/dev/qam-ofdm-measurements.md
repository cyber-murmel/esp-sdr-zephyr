# QAM and OFDM measurements

<!-- nav-start -->
Previous: [Channelizer bench and design note](channelizer-measurements.md) · Up: [Reference](index.md) · Next: [IEEE 802.15.4 bench](ieee802154-measurements.md)
<!-- nav-end -->

Status: current. This log holds the bench setups, the full tables and the before and after numbers behind [QAM and OFDM](../modem/qam-ofdm.md). The summary comes first, then one entry per topic. The runs carry no dates in the source notes. Grades are defined in the [Glossary](../glossary.md).

## Summary

| Result | Value | Grade | Entry |
|---|---|---|---|
| QAM link, 64-QAM with RS, frame pairs | 1.29 Mbit/s | M | [QAM link](#qam-link) |
| OFDM over the MAC, 26 MHz, 64-QAM | 2.19 Mbit/s | M | [OFDM over the MAC](#ofdm-over-the-mac) |
| OFDM over the MAC, 30 MHz, 64-QAM | 2.24 Mbit/s | M | [OFDM over the MAC](#ofdm-over-the-mac) |
| Uncoded 64-QAM BER, OFDM, 26 MHz | 5e-3 in every frame | M | [Streaming test](#streaming-test-and-snr) |
| Blind stream, 64-QAM, RS, 10 ms period | 4.35 Mbit/s, 0.1 % lost | M | [Blind stream](#blind-stream) |
| Blind stream after the sender rework, `bch2-256`, 6 ms | 7.5 to 7.7 Mbit/s, 6 to 8 % lost | M | [Sender build](#sender-build) |
| Payload cost per symbol, one CPU | 3 + 11 + 10 + 10 us | M | [Cost per symbol](#cost-per-symbol) |
| MER flat over the frame after the drift fix | 26.3 dB | M | [Sample clock drift](#sample-clock-drift) |

## Setup

Two XIAO ESP32S3 boards cabled through a 30 dB attenuator. TX step 4, RX gain 32, the widest receive filter (`bw 0`) and the PHY in its 40 MHz mode (`cbw 2`). The QAM runs use a 50 us TX/RX turnaround and 5 s per run. The OFDM MAC runs use `ackair 200` and 20 s each, and lost no frame in any run. The streaming tests and the blind stream use `txgain 4` and `rxgain 32`.

## QAM link

Unique bytes ACKed per second, 5 s per run. Frame pairs are `-w 2`, single frames `-w 1`.

| Mod | FEC | Pairs | Single |
| --- | --- | --- | --- |
| 64-QAM | RS | 1.29 Mbit/s | 1.19 Mbit/s |
| 64-QAM | Hamming | 1.41 Mbit/s | 1.28 Mbit/s |
| 64-QAM | none | 1.54 Mbit/s | 1.40 Mbit/s |
| 256-QAM | RS | 1.69 Mbit/s | 1.47 Mbit/s |
| 256-QAM | Hamming | 1.44 Mbit/s | 1.35 Mbit/s |
| 256-QAM | none | 0.89 Mbit/s | 0.60 Mbit/s |

The link is bound by the receiver's decode time, about 2.3 us per symbol per CPU, not by airtime.

## OFDM over the MAC

Unique bytes ACKed per second, with the setup above, 20 s each, no frame lost in any run. All values are M.

| Bandwidth | Subcarriers | Mod | Bytes/frame | Effective | MER |
| --- | --- | --- | --- | --- | --- |
| 16 MHz | 52 | QPSK | 548 | 0.60 Mbit/s | 27 dB |
| 16 MHz | 52 | 16-QAM | 1100 | 1.14 Mbit/s | 27 dB |
| 16 MHz | 52 | 64-QAM | 1684 | 1.63 Mbit/s | 27 dB |
| 26 MHz | 84 | QPSK | 906 | 0.88 Mbit/s | 24 dB |
| 26 MHz | 84 | 16-QAM | 1850 | 1.67 Mbit/s | 24 dB |
| 26 MHz | 84 | 64-QAM | 2791 | 2.19 Mbit/s | 24 dB |
| 30 MHz | 96 | QPSK | 1056 | 0.99 Mbit/s | 23 dB |
| 30 MHz | 96 | 16-QAM | 2116 | 1.84 Mbit/s | 23 dB |
| 30 MHz | 96 | 64-QAM | 3176 | 2.24 Mbit/s | 23 dB |

Each exchange is bound by the receiver's decode, about 9 ms at 30 MHz: search 1.1, channel and header 0.7, payload 3.7, RS 3.1 ms with its many corrections. Just as long is the sender's build of the next frame on the other CPU. 64-QAM at 30 MHz runs close to the code's limit (RS corrects 80 bytes per frame); 26 MHz is the default.

## Streaming test and SNR

Two boards through a 30 dB attenuator, 26 MHz, `txgain 4`, `rxgain 32`.

- **Uncoded 16-QAM is clean:** BER 0 apart from captures that straddle a bank switch (2 to 3 % of them). The stream was 2.0 Mbit/s of 17 kbit frames with the receiver on one CPU.
- **Uncoded 64-QAM is not:** BER 5e-3 in every frame. The MER is 24 dB and the band edges are at 19 to 20 dB. 64-QAM needs about 26 dB.
- **Reed-Solomon** needs about 4.7 corrections per 255-byte unit on average, with a tail. That is what makes 64-QAM work.
- **SNR per subcarrier** (`ofdm snr`) is 28 dB in the middle of the band, falling smoothly to 19 dB at both edges (the analog filters). The MER is a property of the band, not of the frame: 27 dB at 16 MHz, 24 at 26, 23 at 30.
- **Broadcast** (`link_perf.py run --dst 0xff`: no ACK, no retry) gains little: the ACK costs 0.34 ms of a 10 ms exchange.

## Blind stream

64-QAM, RS, 26 MHz, through a 30 dB attenuator, received by the server in 8 s, MER 23.3 to 23.5 dB. Rates in Mbit/s.

| Period | Offered | Received | Lost | Dups |
| --- | --- | --- | --- | --- |
| 7000 us | 3.19 | 3.00 | 0 | 658 |
| 6000 us | 3.72 | 3.50 | 0 | 96 |
| 5500 us | 4.05 | 3.50 | 7.8 % | 3 |
| 5000 us | 4.46 | 3.38 | 18.7 % | 0 |

Before the search split and the vector derotation the same stream gave 3.04 Mbit/s with 12.5 % lost at 6000 us. The receiver's cycle is about 5.5 ms: capture 0.4 ms, the receiver stages, and the captures that straddle a bank switch. A shorter period only loses frames, a longer one repeats them (the repeats are skipped after the header).

Other runs:

- With the float decoder the same boards reached 2.66 Mbit/s with 10 % lost at 7 ms. Over the MAC (stop and wait, CSMA) they reached 2.3 to 2.4 Mbit/s.
- With the whole-window frames and the sample clock drift correction (64-QAM, RS, 26 MHz): 4.35 Mbit/s with 0.1 % lost at a 10 ms period, and 3.64 Mbit/s loss-free at 12 ms. RS fixes about 1.5 bytes per frame.
- In the runs of this entry the MER of the link drifts by a dB or more within a session (22.3 to 23.7 dB per session). More errors per RS unit make the FEC stage slower (1.8 to 2.8 ms).
- In a separate bench series (the one [FEC](../modem/fec.md) quotes) the MER fell from 23.6 to 22.2 dB over four hours of bench runs, the carrier offset from -22 to -28 kHz (M).

## Sample clock drift

The 400 us frame lost 4 dB of MER to the drift before the fix: 26 dB next to the pilots and 20.7 dB in the middle (a wrapped slot lies before the pilots in time). The window drifts against the frame by the carrier offset over the carrier, 9 ppm here, so subcarrier k of a symbol t slots from the pilots turns by k t times 6.6e-5 rad.

After the fix each symbol is turned back by its capture time, and the vector decoder's equalizer is rebuilt per worker when the band edge moved 0.02 rad. The MER is then flat at 26.3 dB over the frame, and the 64-QAM BER went from 1.7e-3 to 3e-6.

Before the drift was timed against when the pilots were captured, frames that start in the last 270 samples of a period lost their payload (1.8 % of random captures). The minimum MER over 200 captures was 13 to 18 dB then and is 26.1 dB now.

## Cost per symbol

Per payload symbol, 26 MHz, one CPU, in us.

| | Derotate | FFT | Tracking | Equalize and decide |
| --- | --- | --- | --- | --- |
| Before | 12 | 41 | 26 | 34 |
| Now | 3 | 11 | 10 | 10 |

- Frame assembly: the integer divisions cost about 0.4 ms at each end, and the nibble table for the CRC-32 cost 90 us per frame.

### Search split and pre-test

- Stream at 6 ms: 3.61 against 3.43 Mbit/s and 0.5 against 5.3 % lost in one pair, 3.46 against 3.33 in the next. MAC: 2.81 against 2.66 to 2.74 Mbit/s.
- Tried and dropped: a metric every 8 samples with 8 correlation terms (frames missed at 12 dB, 15 times the errors at 27 dB), the DC offset from every 16th sample (aliases with the 144-sample slot), and rings of products and energies (slower than the multiplies they save).

## Per frame with RS

The per-frame table of [Where the time goes](../modem/qam-ofdm.md#per-frame): 26 MHz, 64-QAM, RS on both CPUs, before the channel stage and the sender's rework. Each value is {term}`measured` (M).

| Stage | Time (ms) |
| --- | --- |
| Receiver: search | 0.8 |
| Receiver: channel and header | 0.85 |
| Receiver: payload | 0.8 |
| Receiver: Reed-Solomon and CRC (11 units, 24 parity bytes, more when the MER drops) | 1.3 to 1.9 |
| Sender: the next frame, on the other CPU | 4.6 |
| ACKs | 0.3 each way |

The values that came after, from the entries on this page:

- The channel stage cut channel and header from 0.95 to 0.55 ms.
- The search takes 0.82 ms instead of 1.12 ms with the split ([Search split and pre-test](#search-split-and-pre-test)).
- The sender's build went from 10.1 to 2.85 ms with the helper and BCH ([Sender build](#sender-build)); there the long frame's receiver stages are in the last bullet.

## Sender build

The long frame took 10.1 ms to build on one CPU: RS coding 2.4 ms, then per symbol 30 us of mapping, 7 of FFT and 27 of output. The MAC thread spun until the next bank switch, so the sender was the limit.

- The helper claims symbols from a shared counter (generation and next slot in one word, compare and swap) and builds them in either CPU's FFT buffer. The build closes the word before it reuses the fields, a race a host stress test found. The MAC thread helps until 100 us before the deadline.
- BCH coding takes 0.43 ms instead of RS's 2.4 ms.
- The build went from 10.1 to 2.85 ms. Built frames are checked bit for bit against the same frame built alone.
- Blind stream, 64-QAM, `bch2-256`, 26 MHz: 7.5 to 7.7 Mbit/s at a 6 ms period (6 to 8 % lost), 6.8 at 7 ms (4 %), and 5.5 Mbit/s over the MAC with ACKs.
- The receiver is the limit again. Per frame: capture 0.4 ms, search 1.5, channel and header 1.05, payload 2.2 (both CPUs), FEC 0.55 ms.

## Further reading

Use [QAM and OFDM](../modem/qam-ofdm.md) for the design these runs support, and [Error correction](../modem/fec.md) for the parity and the blind-stream table of the codes.

<!-- nav-start -->
Previous: [Channelizer bench and design note](channelizer-measurements.md) · Up: [Reference](index.md) · Next: [IEEE 802.15.4 bench](ieee802154-measurements.md)
<!-- nav-end -->
