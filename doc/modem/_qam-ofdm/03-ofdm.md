## OFDM

### PHY design

#### Configuration

- Configured by occupied bandwidth, subcarrier count and cyclic prefix.
- The FFT size follows: the power of two, 16 to 512, that spaces that many subcarriers over that
  bandwidth at the sample rate.
- Subcarriers on both sides of DC, DC unused.
- BPSK to 64-QAM (square, Gray coded per axis), chosen per frame (the client's `-m`).

#### Sample rates

- The whole PHY runs at 40 MS/s by default (`fs 40`), which halves the work on both ends. What the
  DAC at 40 MS/s costs in MER is in [MER ceilings](#mer-ceilings).
- Or at 80 MS/s with the receiver at 40 MS/s (`fs 80 rxdiv 2`), or 80.
- Receiving at 40 MS/s goes through the radio's decimation filter
  ([Filters](../../radio/filters.md)).

#### Frame

- A Schmidl-Cox preamble (known BPSK on the even subcarriers) and two pilot symbols.
- A BPSK header: type, modulation, addresses, sequence number, CRC-16; its bits repeated over the
  subcarriers and combined soft.
- The payload with another pilot in its middle; each symbol with a cyclic prefix.
- The payload carries the user data and a CRC-32 under the code the header names (`-f`, see
  [Error correction](../fec.md)): RS(255,223) in equally shortened units byte interleaved over the
  frame, BCH blocks, or none.
- The frame is loop-transmitted by the DAC and fills the capture window, read around the period
  ([Frames of a whole window](#frames-of-a-whole-window)).

#### Receiver

On the raw capture words:

1. An integer sliding Schmidl-Cox search: coarse at twice the stride when its peak is clear, then
   at full resolution.
2. The carrier offset from its phase.
3. The channel from the two pilots: averaged, smoothed over neighbouring subcarriers, their phase
   step giving the residual offset.
4. Fine timing from the pilots' phase slope: the FFT window moved to the middle of the prefix.
5. Per symbol a derotation table, the FFT and one complex multiply per subcarrier, with a second
   order phase tracker.
6. The mid pilot measures the phase again, so the payload is demodulated on both CPUs (each half
   on one), and RS units are decoded on both.

Fine timing matters at 40 MS/s. The decimation filter spreads each symbol
([Filters](../../radio/filters.md)), so an FFT window that starts only a quarter of the prefix after
its beginning picks up the previous symbol.

`ofdm_rx_begin_period()` measures the window position from the pilots' phase slope across the
subcarriers and moves the window to the middle of the prefix.

#### ACKs and the FFT

- ACKs are header-only OFDM frames (18 us), decoded in 0.8 ms.
- The FFT is the esp-dsp ESP32-S3 kernel (`CONFIG_APP_OFDM_ESP_DSP`, west project `esp-dsp`),
  1.8 times faster than the same algorithm in C from IRAM ([Chip notes](../../dev/chips.md)).
- The receive context (tables and buffers, 16 KB) sits in internal RAM above the bank.

### Carrier offset and sample clock drift

The two boards' crystals differ, and each crystal drives its chip's carrier and its sample clock
([Impairments](../../radio/impairments.md#clock-offset-between-boards)).

#### Carrier offset within a frame

- Within a frame the estimate can be off by a few kHz, so phase tracking must follow a frequency
  error, not only a phase.
- `apps/link/src/ofdm.c` takes the residual offset from the phase step between its two pilot
  symbols and tracks it with a second order loop (`track()`, `RATE_GAIN`).

#### Sample clock drift

- The window drifts against the frame by the carrier offset over the carrier (9 ppm here):
  subcarrier k of a symbol t slots from the pilots turns by k t times 6.6e-5 rad.
- The 400 us frame lost 4 dB of MER to it: 26 dB next to the pilots, 20.7 in the middle (a wrapped
  slot lies before the pilots in time).
- Each symbol is turned back by its capture time; the vector decoder's equalizer is rebuilt per
  worker when the band edge moved 0.02 rad.
- The MER is then flat at 26.3 dB over the frame, and the 64-QAM BER went from 1.7e-3 to 3e-6.
- `ofdm sfo -1|0|1` sets the sign; 0 is off.

#### Drift reference

- The sample clock drift is now timed against when the pilots were captured (a pilot read one
  period earlier counts as such), and the phase tracker turns its subcarriers for it too.
- Before, frames that start in the last 270 samples of a period lost their payload (1.8 % of
  random captures).
- Minimum MER over 200 captures: 26.1 dB (was 13 to 18).

### Measured over the MAC

Unique bytes ACKed per second; the same setup as the QAM measurement, TX step 4, RX gain 32,
`cbw 2`, `ackair 200`, 20 s each, no frame lost in any run:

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

- The QAM link measured 1.62 Mbit/s in the same session.
- Each exchange is bound by the receiver's decode, about 9 ms at 30 MHz: search 1.1, channel and
  header 0.7, payload 3.7, RS 3.1 with its many corrections.
- Just as long is the sender's build of the next frame on the other CPU.
- 64-QAM at 30 MHz runs close to the code's limit (RS corrects 80 bytes per frame); 26 MHz is the
  default.
- The later work on the sender and receiver is in [Where the time goes](#where-the-time-goes).

### Streaming test and SNR

`ofdm stx` plays frames one after the other from both DAC banks without leaving TX: the next is
built while the DAC loop-transmits the current one, and a bank switch is one retrigger. Frame n carries n
in its header and bits that depend on n.

- `ofdm srx` regenerates them and counts frames seen, missed, clean and bit errors, and the clean
  rate.
- `ofdm snr` prints the SNR per subcarrier of a loop-transmitted frame.
- The command lines are in [link](../../../apps/link/README.rst).

Results, two boards, 30 dB, 26 MHz, `txgain 4`, `rxgain 32`:

- **Uncoded 16-QAM is clean:** BER 0 apart from captures that straddle a bank switch (2 to 3 % of
  them); 2.0 Mbit/s of 17 kbit frames with the receiver on one CPU.
- **Uncoded 64-QAM is not:** BER 5e-3 in every frame. The MER is 24 dB and the band edges are at
  19 to 20 dB; 64-QAM needs about 26 dB.
- **Reed-Solomon** (about 4.7 corrections per 255-byte unit on average, with a tail) is what makes
  64-QAM work.
- **SNR per subcarrier** (`ofdm snr`): 28 dB in the middle of the band falling smoothly to 19 dB at
  both edges (the analog filters). So the MER is a property of the band, not of the frame: 27 dB
  at 16 MHz, 24 at 26, 23 at 30.
- **Broadcast** (`link_perf.py run --dst 0xff`: no ACK, no retry) gains little: the ACK costs
  0.34 ms of a 10 ms exchange.

### Blind stream

`link client 0xff -s <us>` (`link_perf.py run --dst 0xff --stream <us>`, OFDM only) sends a stream
without carrier sense or ACKs.

- The radio stays in TX and plays one frame after the other, each from its own DAC bank for
  `<us>`, the next built on the other CPU meanwhile. A late build keeps the old frame on air and
  counts as dropped.
- The server decodes what it catches, skips a frame it already has after the header (`dup`), and
  reports as usual; the client's "acked" counts frames sent.
- Frame n carries bytes that depend on n, and the RS and CRC-32 check them.

#### Period against loss

64-QAM, RS, 26 MHz, 30 dB, received by the server in 8 s; MER 23.3 to 23.5 dB:

| Period | Offered | Received | Lost | Dups |
| --- | --- | --- | --- | --- |
| 7000 us | 3.19 | 3.00 | 0 | 658 |
| 6000 us | 3.72 | 3.50 | 0 | 96 |
| 5500 us | 4.05 | 3.50 | 7.8 % | 3 |
| 5000 us | 4.46 | 3.38 | 18.7 % | 0 |

- Rates in Mbit/s. Before the search split and the vector derotation: 3.04 with 12.5 % lost at
  6000 us.
- The receiver's cycle is about 5.5 ms: capture 0.4, the stages of
  [Where the time goes](#where-the-time-goes), and the captures that straddle a bank switch.
- A shorter period only loses frames, a longer one repeats them (the repeats are skipped after the
  header).

#### Other runs

- With the float decoder the same boards reached 2.66 Mbit/s with 10 % lost at 7 ms; over the MAC
  (stop and wait, CSMA) 2.3 to 2.4.
- With the whole-window frames and the sample clock drift correction (64-QAM, RS, 26 MHz):
  4.35 Mbit/s with 0.1 % lost at a 10 ms period, 3.64 loss-free at 12 ms; RS fixes about 1.5
  bytes per frame.
- The MER of the link drifts by a dB or more during a session (22.3 to 23.7 dB). More errors per
  RS unit make the FEC stage slower (1.8 to 2.8 ms).
- How much parity the drift needs is in [Error correction](../fec.md#reed-solomon-parity); the
  fastest blind stream, after the sender's rework, is under [Sender](#sender).

