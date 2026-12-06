## OFDM

### PHY design

#### Configuration

- Configured by occupied bandwidth, subcarrier count and cyclic prefix.
- The FFT size follows from them. It is the power of two, 16 to 512, that spaces that many subcarriers over that bandwidth at the sample rate.
- Subcarriers sit on both sides of DC, and DC is unused.
- BPSK to 64-QAM, square and Gray coded per axis, chosen per frame with the client's `-m`.

#### Sample rates

- The whole PHY runs at 40 MS/s by default (`fs 40`), which halves the work on both ends. [MER ceilings](#mer-ceilings) gives what the DAC at 40 MS/s costs in MER.
- Other modes are 80 MS/s with the receiver at 40 MS/s (`fs 80 rxdiv 2`), or 80 MS/s throughout.
- Receiving at 40 MS/s goes through the radio's decimation filter ([Filters](../../radio/filters.md)).

#### Frame

- A Schmidl-Cox preamble (known BPSK on the even subcarriers) and two pilot symbols.
- A BPSK header with type, modulation, addresses, sequence number and CRC-16. Its bits are repeated over the subcarriers and combined soft.
- The payload, with another pilot in its middle. Each symbol has a cyclic prefix.
- The payload carries the user data and a CRC-32 under the code the header names (`-f`, see [Error correction](../fec.md)). That is RS(255,223) in equally shortened units byte interleaved over the frame, BCH blocks, or none.
- The DAC loop-transmits the frame, which fills the capture window and is read around the period ([Frames of a whole window](#frames-of-a-whole-window)).

#### Receiver

On the raw capture words:

1. An integer sliding Schmidl-Cox search: coarse at twice the stride when its peak is clear, then at full resolution.
2. The carrier offset from its phase.
3. The channel from the two pilots, averaged and smoothed over neighbouring subcarriers. Their phase step gives the residual offset.
4. Fine timing from the pilots' phase slope: the FFT window moves to the middle of the prefix.
5. Per symbol a derotation table, the FFT and one complex multiply per subcarrier, with a second order phase tracker.
6. The mid pilot measures the phase again. The payload is then demodulated on both CPUs, each half on one, and RS units are decoded on both.

Fine timing matters at 40 MS/s. The decimation filter spreads each symbol ([Filters](../../radio/filters.md)). An FFT window that starts only a quarter of the prefix after its beginning therefore picks up the previous symbol. The receiver measures the window position from the pilots' phase slope across the subcarriers and moves the window to the middle of the prefix.

:::{dropdown} Code names of the fine timing and the FFT
- The window is placed by `ofdm_rx_begin_period()`.
- The FFT is the esp-dsp ESP32-S3 kernel, enabled by `CONFIG_APP_OFDM_ESP_DSP` and the west project `esp-dsp`.
:::

#### ACKs and the FFT

- ACKs are header-only OFDM frames of 18 us, decoded in 0.8 ms (M).
- The esp-dsp kernel is 1.8 times faster than the same algorithm in C from IRAM (M, [Chip notes](../../dev/chips.md)).

### Carrier offset and sample clock drift

The two boards' crystals differ, and each crystal drives its chip's carrier and its sample clock ([Impairments](../../radio/impairments.md#clock-offset-between-boards)).

#### Carrier offset within a frame

- Within a frame the estimate can be off by a few kHz, so phase tracking must follow a frequency error, not only a phase.
- The receiver takes the residual offset from the phase step between its two pilot symbols. It tracks it with a second order loop.

:::{dropdown} Where the loop lives
`apps/link/src/ofdm.c` holds the loop in `track()` with the gain `RATE_GAIN`.
:::

#### Sample clock drift

- The capture window drifts against the frame by the carrier offset over the carrier. A subcarrier far from the pilots in time therefore turns by an angle that grows with its index and its distance.
- Without a correction a 400 us frame lost 4 dB of MER to it, as the [log](../../dev/qam-ofdm-measurements.md#sample-clock-drift) shows.
- Each symbol is now turned back by its capture time.
- The MER is then flat at 26.3 dB over the frame (M). The 64-QAM BER went from 1.7e-3 to 3e-6 (M).

:::{dropdown} Sign switch and equalizer rebuild
- `ofdm sfo -1|0|1` sets the sign of the correction, and 0 turns it off.
- The vector decoder's equalizer is rebuilt per worker when the band edge moved 0.02 rad.
:::

#### Drift reference

- The correction times the drift against when the pilots were captured. A pilot read one period earlier counts as such.
- The phase tracker turns its subcarriers for it too.
- The minimum MER over 200 captures is 26.1 dB (M, [log](../../dev/qam-ofdm-measurements.md#sample-clock-drift)).

### Throughput over the MAC

Unique bytes ACKed per second, 64-QAM, RS, with the sender before its rework, see [Sender](#sender). Every row is {term}`measured` (M); no frame was lost in any run. The log holds the [full table with QPSK and 16-QAM](../../dev/qam-ofdm-measurements.md#ofdm-over-the-mac).

| Bandwidth | Throughput | Grade |
| --- | --- | --- |
| 16 MHz | 1.63 Mbit/s | M |
| 26 MHz | 2.19 Mbit/s | M |
| 30 MHz | 2.24 Mbit/s | M |

- QPSK and 16-QAM reach 0.60 to 1.84 Mbit/s over the same bandwidths (M).
- The QAM link measured 1.62 Mbit/s in the same session (M).
- Each exchange is bound by the receiver's decode, about 9 ms at 30 MHz (M). Just as long is the sender's build of the next frame on the other CPU.
- 64-QAM at 30 MHz runs close to the code's limit, as RS corrects 80 bytes per frame. 26 MHz is the default.
- [Where the time goes](#where-the-time-goes) covers the later work on the sender and receiver. With it the headline is 5.5 Mbit/s over the MAC (M, [Sender](#sender)).

### Streaming test and SNR

`ofdm stx` plays frames one after the other from both DAC banks without leaving TX. The next frame is built while the DAC loop-transmits the current one, and a bank switch is one retrigger. Frame n carries n in its header and bits that depend on n.

- `ofdm srx` regenerates them and counts frames seen, missed, clean and bit errors, and the clean rate.
- `ofdm snr` prints the SNR per subcarrier of a loop-transmitted frame.
- The command lines are in [link](../../../apps/link/README.rst).

Results on two boards through a 30 dB attenuator at 26 MHz (all M, [setup](../../dev/qam-ofdm-measurements.md#streaming-test-and-snr)):

- **Uncoded 16-QAM is clean:** BER 0 apart from captures that straddle a bank switch. It ran at 2.0 Mbit/s with the receiver on one CPU.
- **Uncoded 64-QAM is not:** BER 5e-3 in every frame. The MER is 24 dB and the band edges are at 19 to 20 dB. 64-QAM needs about 26 dB.
- **Reed-Solomon** makes 64-QAM work, with about 4.7 corrections per 255-byte unit on average.
- **SNR per subcarrier** is 28 dB in the middle of the band, falling smoothly to 19 dB at both edges (the analog filters). So the MER is a property of the band, not of the frame.
- **Broadcast** without ACK and retry gains little: the ACK costs 0.34 ms of a 10 ms exchange.

### Blind stream

`link client 0xff -s <us>` sends a stream without carrier sense or ACKs. It is OFDM only, and `link_perf.py run --dst 0xff --stream <us>` does the same from the host. <!-- hex-ok -->

- The radio stays in TX and plays one frame after the other, each from its own DAC bank for `<us>`. The next frame is built on the other CPU meanwhile.
- A late build keeps the old frame on air and counts as dropped.
- The server decodes what it catches, skips a frame it already has after the header (`dup`), and reports as usual. The client's "acked" counts frames sent.
- Frame n carries bytes that depend on n, and the RS and CRC-32 check them.

Results with 64-QAM, RS, 26 MHz and a 30 dB attenuator (all M, [table](../../dev/qam-ofdm-measurements.md#blind-stream)):

- A 6000 us period received 3.50 Mbit/s with nothing lost. At 5000 us the server received 3.38 Mbit/s and lost 18.7 %.
- A shorter period only loses frames, a longer one repeats them. The repeats are skipped after the header.
- The receiver's cycle is about 5.5 ms: capture 0.4, the stages of [Where the time goes](#where-the-time-goes), and the captures that straddle a bank switch.
- With the whole-window frames and the drift correction, a 10 ms period gave 4.35 Mbit/s with 0.1 % lost. A 12 ms period gave 3.64 Mbit/s loss-free.
- The MER of the link drifts by a dB or more during a session. More errors per RS unit then make the FEC stage slower.
- [Error correction](../fec.md#reed-solomon-parity) says how much parity the drift needs. The fastest stream, after the sender's rework, is under [Sender](#sender).
