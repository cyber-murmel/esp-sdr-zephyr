## Where the time goes

### Per frame

The receiver and the sender, not the air, set the rate. The table is one state: 26 MHz, 64-QAM and RS on both CPUs, before the sender's rework and the channel stage described below. The [log](../../dev/qam-ofdm-measurements.md#per-frame-with-rs) holds it with the values that came after.

Stage times:

| Stage | Time (ms) | Grade |
| --- | --- | --- |
| Receiver: search | 0.8 | [M](../../dev/qam-ofdm-measurements.md#per-frame-with-rs) |
| Receiver: channel and header | 0.85 | [M](../../dev/qam-ofdm-measurements.md#per-frame-with-rs) |
| Receiver: payload | 0.8 | [M](../../dev/qam-ofdm-measurements.md#per-frame-with-rs) |
| Receiver: Reed-Solomon and CRC, 24 parity bytes | 1.3 to 1.9 | [M](../../dev/qam-ofdm-measurements.md#per-frame-with-rs) |
| Sender: the next frame, on the other CPU | 4.6 | [M](../../dev/qam-ofdm-measurements.md#per-frame-with-rs) |
| ACKs | 0.3 each way | [M](../../dev/qam-ofdm-measurements.md#per-frame-with-rs) |

The Reed-Solomon stage decodes 11 units and takes longer when the MER drops.

### Receiver stages

These changes cut the receiver's work. Each block below holds the mechanism.

- **16-bit FFT.** The payload FFT and the transmitter's inverse FFT run on esp-dsp's vector kernel. It takes 7 us for 128 points against 38 for the float one (M).
- **Phase tracking.** It uses the strongest subcarriers in the middle half of the band, and the payload loop is specialized for 16-QAM and 64-QAM.
- **Vector payload decoder.** For 16-QAM and 64-QAM, four subcarriers per step go through the S3's vector unit. The float decisions took 46 us per symbol (M).
- **Vector derotation.** One pass of the vector unit takes a payload symbol from the capture words to the FFT input, in 3 us instead of 17 us (M).
- **Preamble search on both CPUs.** Each CPU scans half the window.
- **Channel stage.** The estimate is turned for the window move instead of measuring the channel a second time.

Per payload symbol on one CPU the four stages now take 3, 11, 10 and 10 us (M). A frame's payload takes 1.6 ms on one CPU instead of 5.7, or 0.8 ms with both. The [log](../../dev/qam-ofdm-measurements.md#cost-per-symbol) has the table.

:::{dropdown} 16-bit FFT
- The kernel is `dsps_fft2r_sc16_aes3_`.
- The input is 10 bit anyway. It is scaled by 32, clipping rather than wrapping on a capture with a large offset.
- The output is X / N and goes back to float through `ctx->fscale`.
- The transmitter picks the largest power of two (8, 4, 2, 1) that keeps the preamble in 16 bit and rounds on the way to the DAC.
- The pilots and the header stay on the float FFT, where two symbols decide the channel estimate. The 16-bit one cost 0.3 dB of MER and ACKs there.
- `OFDM_FFT16` in `ofdm.c` turns it off.
:::

:::{dropdown} Phase tracking
- It tracks 21 of the 84 subcarriers at 26 MHz: the middle half of the band, every second one.
- The payload loop is specialized for 16-QAM and 64-QAM.
:::

:::{dropdown} Vector payload decoder
`veq_kernel()` in `ofdm.c` replaces the float decisions, which were bound by the FPU's latencies and 16 registers.

- The common phase is tracked first, in float, on 21 subcarriers.
- The FFT output is gathered by bin. Then one complex multiply by the equalizer and one by the phase follow (`ee.cmul.s16`, shifted by SAR).
- Slicing is an add, a clamp and a shift. The squared error is summed in the accumulator (the MER). The levels are packed to bytes through a table.
- The equalizer `ctx->veq` comes from the pilots' channel estimate after every `channel()`. It is scaled so that the spacing of the constellation is exactly 256, which turns the slicer into integer arithmetic.
- It needs about 10 bits of headroom. It falls back to the float decoder for a frame whose weakest subcarrier does not fit.
- `ofdm vec 0|1` switches it.
- `ofdm rx -c` decodes every capture twice, vector and float: 10 635 against 10 632 bit errors in 300 frames. It is the same for 16-QAM and 30 MHz.
:::

:::{dropdown} Vector derotation
`derot_kernel()` takes the payload symbol's samples from the capture words to the 16-bit FFT input, four samples per step.

- Any alignment works through `ee.ld.128.usar` and `ee.src.q.qup`.
- I/Q are unpacked by two shifts and a mask, the DC is subtracted, and the samples are clipped so that the rotation fits. One complex multiply by the rotation in Q15 (`ctx->rot16`) follows.
- Measured on chip first: `ee.vmul.s16` truncates. SAR takes a new value for the next vector instruction without a sync. `ee.src.q.qup` writes the shifted chunk and moves the second one up.
- `ofdm derot 0|1` switches it.
- `ofdm rx -c` also decodes each capture with the scalar one: 21 811 against 21 843 bit errors in 200 frames (rounding goes the other way).
:::

:::{dropdown} Preamble search on both CPUs
- The coarse Schmidl-Cox scan takes every 4th sample, about 2000 steps of 70 to 150 cycles. Most of the cost is the float metric.
- It is cut in half at the middle of the window.
- The second half runs on the other CPU's `link_rx2` thread through `ofdm_scan_async()`, a semaphore each way, 12 us to hand over. This CPU scans the first half meanwhile.
- The search takes 0.82 ms instead of 1.12 ms, not 0.6: the fine scan, DC estimate and the halves' own cost stay.
- `ofdm split 0|1` switches it.
- An integer pre-test (`|pr| + |pi|` against `sqrt(best) min(Ra, Rb)`, rounded to never skip a better step) skips most float metrics, which are about 40 % of a coarse step. A step costs 101 cycles instead of 116 cycles, with the same peaks.
- Tried and dropped: a metric every 8 samples with 8 correlation terms, the DC offset from every 16th sample, and rings of products and energies. The [log](../../dev/qam-ofdm-measurements.md#search-split-and-pre-test) says why.
:::

:::{dropdown} Channel stage
- The search lands on the preamble plateau's early edge. The window is then moved to the middle of the prefix, almost always by some samples.
- A whole-sample move only turns subcarrier f by 2 pi f shift / N, and all of them by the carrier offset's turn. `equalizer()` therefore turns the estimate instead of measuring again.
- The vector equalizer is rounded inline instead of by `lrintf()`.
- Channel and header take 0.55 ms instead of 0.95 ms.
- Averaging the channel over frames (`ofdm chavg 1`) is off by default. It gains 2 dB in the simulator but nothing on the bench, where the 27 to 29 dB are not set by the pilots' noise.
:::

The frame assembly in `ofdm_frame.c` also lost its integer divisions per byte, and the CRC-32 uses a byte table now ([log](../../dev/qam-ofdm-measurements.md#cost-per-symbol)).

### Frames of a whole window

The transmitter loop-transmits a frame gaplessly (M): the received period equals the frame, with correlation 0.98 between copies. One period anywhere therefore holds every sample once, rotated.

- The receiver captures one frame plus a margin instead of two frames.
- It reads a slot past the window's end one period earlier. It turns the slot by the carrier's phase over one period, which the window's overlap with itself measures.
- Frames grow from 8064 to 15984 samples, that is 106 data symbols and 53 424 bits at 64-QAM and 26 MHz.

:::{dropdown} Names in the receiver
The margin is set by `ofdm_rx_window()`: an FFT, a prefix and the search's step. The measured phase is `rx.cw`.
:::

### Sender

The sender builds the long frame in 2.85 ms, where one CPU alone needed 10.1 ms (both M). The receiver is the limit again. Four changes did it:

- **Helper.** The MAC thread helps build until 100 us before the deadline, and the frame's symbols are claimed one by one.
- **Table mapping.** A subcarrier's bits map through a table straight to its packed 16-bit point.
- **Output loop.** It runs per shift with the shift a constant.
- **BCH coding.** The BCH codes' coding takes 0.43 ms instead of RS's 2.4 ([Error correction](../fec.md)).

With BCH the blind stream reaches 7.5 to 7.7 Mbit/s at a 6 ms period, with 6 to 8 % lost (M, 64-QAM, `bch2-256`, 26 MHz). Over the MAC with ACKs it reaches 5.5 Mbit/s (M). The [log](../../dev/qam-ofdm-measurements.md#sender-build) has the per-stage numbers.

:::{dropdown} Helper and loops
- The helper is `ofdm_tx_help()`. Symbols are claimed from a shared counter, with generation and next slot in one word and a compare and swap.
- The build closes the word before it reuses the fields. A host stress test found that race.
- Symbols are built in either CPU's FFT buffer. `ofdm txhelp 0|1` switches the helper.
- Table mapping takes a symbol from 30 to 8 us, one store per subcarrier.
- The output loop takes 19 us per symbol instead of 27 us, without index arithmetic or reloads.
- `link status` shows the build stages, coding and symbols. Built frames are checked bit for bit against the same frame built alone.
:::

### Memory

`OFDM_NFFT_MAX` is 256. A value of 512 cost 8 KB of internal RAM that the 16-bit tables need. The receive context, with its tables and buffers (16 KB), sits in internal RAM above the bank.
