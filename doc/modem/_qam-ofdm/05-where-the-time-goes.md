## Where the time goes

### Per frame

At 26 MHz, 64-QAM, RS (both CPUs), in ms:

| Stage | Time |
| --- | --- |
| Receiver: search | 0.8 |
| Receiver: channel and header | 0.85 |
| Receiver: payload | 0.8 |
| Receiver: Reed-Solomon and CRC | 1.3 to 1.9 (11 units, more when the MER drops) |
| Sender: the next frame, on the other CPU | 4.6 |
| ACKs | 0.3 each way |

### Receiver stages

#### 16-bit FFT

- The receiver's payload FFT and the transmitter's inverse FFT run on esp-dsp's S3 vector kernel
  (`dsps_fft2r_sc16_aes3_`, 7 us for 128 points against 38 for the float one).
- The input is 10 bit anyway: scaled by 32 (clipping rather than wrapping on a capture with a
  large offset), the output is X / N and goes back to float through `ctx->fscale`.
- The transmitter picks the largest power of two (8, 4, 2, 1) that keeps the preamble in 16 bit
  and rounds on the way to the DAC.
- The pilots and the header stay on the float FFT, where two symbols decide the channel estimate
  (the 16-bit one cost 0.3 dB of MER and ACKs there).
- `OFDM_FFT16` in `ofdm.c` turns it off.

#### Phase tracking

- It uses the middle half of the band, every second subcarrier (21 of 84), the strongest ones.
- The payload loop is specialised for 16-QAM and 64-QAM.

#### Vector payload decoder

For 16-QAM and 64-QAM, `veq_kernel()` in `ofdm.c`. The float decisions (46 us per symbol) were
bound by the FPU's latencies and 16 registers.

- After the common phase is tracked (float, 21 subcarriers), four subcarriers per step go through
  the S3's vector unit.
- The FFT output is gathered by bin, then one complex multiply by the equalizer and one by the
  phase (`ee.cmul.s16`, shifted by SAR).
- Slicing is an add, a clamp and a shift; the squared error is summed in the accumulator (MER);
  the levels are packed to bytes through a table.
- The equalizer (`ctx->veq`, from the pilots' channel estimate after every `channel()`) is scaled
  so that the spacing of the constellation is exactly 256, which turns the slicer into integer
  arithmetic.
- It needs about 10 bits of headroom and falls back to the float decoder for a frame whose
  weakest subcarrier does not fit.
- `ofdm vec 0|1` switches it; `ofdm rx -c` decodes every capture twice, vector and float: 10 635
  against 10 632 bit errors in 300 frames, the same for 16-QAM and 30 MHz.

#### Vector derotation

`derot_kernel()`: the payload symbol's samples go from the capture words to the 16-bit FFT input
in one pass of the vector unit, four samples per step. 17 us per symbol became 3.

- Any alignment: `ee.ld.128.usar` and `ee.src.q.qup`.
- I/Q unpacked by two shifts and a mask, the DC subtracted, clipped so that the rotation fits,
  and one complex multiply by the rotation in Q15 (`ctx->rot16`).
- Measured on chip first: `ee.vmul.s16` truncates, SAR takes a new value for the next vector
  instruction without a sync, `ee.src.q.qup` writes the shifted chunk and moves the second one up.
- `ofdm derot 0|1` switches it; `ofdm rx -c` also decodes each capture with the scalar one: 21 811
  against 21 843 bit errors in 200 frames (rounding goes the other way).

#### Per-symbol costs

Per payload symbol, 26 MHz, one CPU, in us:

| | Derotate | FFT | Tracking | Equalize and decide |
| --- | --- | --- | --- | --- |
| Before | 12 | 41 | 26 | 34 |
| Now | 3 | 11 | 10 | 10 |

A frame's payload takes 1.6 ms on one CPU instead of 5.7 (0.8 ms with both).

#### Preamble search on both CPUs

- The coarse Schmidl-Cox scan (every 4th sample, about 2000 steps of 70 to 150 cycles, mostly the
  float metric) is cut in half at the middle of the window.
- The second half runs on the other CPU's `link_rx2` thread (`ofdm_scan_async()`, a semaphore each
  way, 12 us to hand over) while this one scans the first.
- Search 1.12 to 0.82 ms (not 0.6: the fine scan, DC estimate and the halves' own cost stay).
- Stream at 6 ms: 3.61 against 3.43 Mbit/s and 0.5 against 5.3 % lost in one pair, 3.46 against
  3.33 in the next; MAC 2.81 against 2.66 to 2.74.
- `ofdm split 0|1` switches it.

#### Frames of a whole window

- The transmitter loop-transmits a frame gaplessly (measured: the received period equals the frame,
  correlation 0.98 between copies), so one period anywhere holds every sample once, rotated.
- The receiver captures one frame plus a margin (`ofdm_rx_window()`: an FFT, a prefix, the
  search's step) instead of two frames.
- It reads a slot past the window's end one period earlier, turned by the carrier's phase over one
  period, which the window's overlap with itself measures (`rx.cw`).
- Frames grow from 8064 to 15984 samples (106 data symbols, 53 424 bits at 64-QAM, 26 MHz).

#### Channel stage

- The search lands on the preamble plateau's early edge and the window is then moved to the middle
  of the prefix, almost always by some samples: the channel was measured a second time.
- A whole-sample move only turns subcarrier f by 2 pi f shift / N (and all of them by the carrier
  offset's turn), so the estimate is turned instead (`equalizer()`).
- The vector equalizer is rounded inline instead of by `lrintf()`.
- Channel and header 0.95 to 0.55 ms.
- Averaging the channel over frames (`ofdm chavg 1`: a complex gain and a phase slope fitted per
  frame) gains 2 dB in the simulator but nothing on the bench, where the 27 to 29 dB are not set
  by the pilots' noise: off by default.

#### Search pre-test

- The float metric is about 40 % of a coarse step. An integer pre-test (`|pr| + |pi|` against
  `sqrt(best) min(Ra, Rb)`, rounded to never skip a better step) skips most of them: 116 to 101
  cycles per step, the same peaks.
- Tried and dropped: a metric every 8 samples with 8 correlation terms (frames missed at 12 dB,
  15 times the errors at 27 dB); the DC offset from every 16th sample (aliases with the 144-sample
  slot); rings of products and energies (slower than the multiplies they save).

#### Frame assembly

- `ofdm_frame.c` used two integer divisions per byte with divisors that vary (units, bytes per
  unit): about 0.4 ms at each end.
- Nested loops now, and a byte table for the CRC-32 (the nibble table cost 90 us per frame).

### Sender

The long frame took 10.1 ms to build on one CPU (RS coding 2.4 ms, then per symbol 30 us of
mapping, 7 of FFT, 27 of output) while the MAC thread spun until the next bank switch: the sender
was the limit. Now:

- **Helper.** The MAC thread helps (`ofdm_tx_help()`) until 100 us before the deadline. The
  frame's symbols are claimed one by one from a shared counter (generation and next slot in one
  word, compare and swap; the build closes the word before it reuses the fields, a race a host
  stress test found) and built in either CPU's FFT buffer (`ofdm txhelp 0|1`).
- **Table mapping.** A subcarrier's bits map through a table straight to its packed 16-bit point,
  one store per subcarrier (30 to 8 us per symbol).
- **Output loop.** It runs per shift with the shift a constant, without index arithmetic or
  reloads (27 to 19 us).
- **BCH coding.** The BCH codes' coding takes 0.43 ms instead of RS's 2.4
  ([Error correction](../fec.md)).

Results:

- The build went from 10.1 to 2.85 ms (`link status`: build stages, coding and symbols); built
  frames are checked bit for bit against the same frame built alone.
- Blind stream, 64-QAM, `bch2-256`, 26 MHz: 7.5 to 7.7 Mbit/s at a 6 ms period (6 to 8 % lost),
  6.8 at 7 ms (4 %); over the MAC with ACKs 5.5 Mbit/s.
- The receiver is the limit again. Per frame: capture 0.4, search 1.5, channel and header 1.05,
  payload 2.2 (both CPUs), FEC 0.55 ms.

### Memory

`OFDM_NFFT_MAX` is 256: 512 cost 8 KB of internal RAM that the 16-bit tables need.

