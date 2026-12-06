## Per chip

Two implementations exist. The ESP32-S3 has a channelized and burst-gated capture, used by [chancap](../../../apps/chancap/README.rst). The ESP32-P4 has a fixed-point polyphase filterbank over the ESP32-C6's gapless stream.

### ESP32-S3

The capture is `esp_sdr_chancap.h` (`CONFIG_ESP_SDR_CHANCAP`). Its input is the raw mode of the ESP32-S3 ring in [Gapless receive](../../samples/rings.md). The ring runs at 16 MS/s without decimation on CPU 1 and hands the stream to CPU 0.

On CPU 0 the wideband gate runs. A polyphase filter bank splits the band into 8 channels on the vector unit. Other grids use a decimator per channel. The per-channel detectors cut the packets out. Captures live in a PSRAM slab. [chancap](../../../apps/chancap/README.rst) sends them to the host as VITA 49.2 in 4 KiB blocks on a vendor bulk IN endpoint. Its host bridge turns them into GNU Radio PDUs, and its README describes the format.

#### Grid rules

`esp_sdr_chancap_start()` plans the grid by these rules:

- The grid must fit the ring's 16 MHz.
- A spacing that divides 16 MHz runs the filter bank at the spacing or twice it. Other spacings run a decimator per channel at 16 MHz divided by an integer.
- The decimators' offsets from the LO must be multiples of 125 kHz.
- With the filter bank the LO sits between two channels. With the decimator bank it sits 1.5 MHz off the center of the grid. Either way its leakage falls on a channel edge. Why the LO sits off a channel is in [Tuning](../../radio/tuning.md#lo-placement).

The tests of the capture (`tests/unit/chancap_dsp`, `tests/integration/esp_sdr_chancap_api`) are in [Testing](../../dev/testing.md).

:::{dropdown} Input and the 8-channel bank on two CPUs
The ring's raw mode (`ESP_SDR_RING_DECIM_RAW`) feeds the undecimated 16 MS/s stream to the sink, and `spare_bank_app` leaves SRAM bank 2 to the capture: see [Raw mode](../../samples/rings-s3.md#raw-mode) and [Spare bank and snapshot play from a run](../../samples/rings-s3.md#spare-bank-and-snapshot-play-from-a-run). The source is `lib/esp_sdr/src/esp_sdr_chancap.c`, the portable signal processing in `esp_sdr_chancap_dsp.h` and the vector kernels in `esp_sdr_chancap_pie.S`.

The work of the filter bank is split over the CPUs.

- **Ring's CPU.** The sink computes the branch sums of every frame of 8 input samples straight from the ring's chunk (8 taps per lane, 40-bit accumulators). It writes them to a ring of 1024 frames in bank 2 (32 KiB, 512 us).
- **DFT.** The channelizer on the other CPU runs the DFT and the per-frame rotation over 8 frames at a time (`esp_sdr_chancap_post_n()`). The odd-stacking twiddle is merged into stage 1 as one Q14 complex multiply.
- **Vector stages.** Stages 2 and 3 run on I/Q together through `EE.VUNZIP.32` / `EE.VUNZIP.16`; the -j of stage 2 is done by 0/1 masks.
- **Gate.** The wideband gate's power comes from the sums (`EE.VMULAS.S16.ACCX`, one horizontal sum per sub-block).
- **Lookback.** The frames go to a frame ring of 512 in bank 2, which is the lookback of all channels at once. Captures read their lanes through one 8 x 8 transpose per run, only while one is open.
- **Detectors.** The per-channel detectors judge blocks of 32 output samples with one vector power call.
:::

:::{dropdown} Hand-over ring and engines for other grids
- The sink copies every chunk into a raw ring of 8192 samples in bank 2 with the vector unit: planar int16, the first 320 samples mirrored past the end so that a filter window never wraps.
- It sums the power of every 64-sample sub-block and publishes the write position.
- The channelizer thread runs two passes: the wideband gate on the sub-block powers, a lookback ahead of the channelizer; and the channelizer, which runs on a sub-block when the gate is or becomes open within that lookback.

So the delay line of the design is the hand-over ring itself, and the gate's decision reaches the channelizer before the samples do.

- **Polyphase filter bank** for a spacing that divides 16 MHz: M = 16 MHz / spacing channels, 8 taps per branch (Kaiser, 50 dB, cutoff 0.4 spacings), decimation M or M / 2, odd stacking so that the LO sits on a channel edge.
- **C reference.** It computes the same integer arithmetic as the kernels (saturating 16-bit adds, truncating Q14 products), and the bench checks both bit for bit on noise.
- **Decimator per channel** for other spacings: a Q14 mixer, a 32-tap low-pass, decimation 16 MHz / rate (4 MS/s for 802.15.4, three channels in 16 MHz).
:::

:::{dropdown} Detectors and captures
- Both gates are the same detector: a noise floor that follows power below four times itself at 1/64 per block and creeps up otherwise, a threshold in dB above it with 3 dB of hysteresis, and a hang count.
- The wideband one judges 4 us sub-blocks, the per-channel ones blocks of 32 output samples.
- A capture opens from the lookback (the frame ring, or the per-channel rings of the other grids, up to 7168 samples for all channels) and appends until the hang time ends or `max_capture_us` is reached.
- A PSRAM slab (`CONFIG_ESP_SDR_CHANCAP_SLAB_KB`, 512 KiB) is cut into buffers of `max_capture_us` samples at start.
- The channelizer thread fills them, a queue hands them to the callback thread, and `esp_sdr_chancap_release()` returns them.
- `index` is the ring sample index of the channel filter's window center, so captures on different channels line up.
:::

:::{dropdown} Threads, interrupts and overruns
The evidence behind these settings is in the [CPU 0 costs of the bench log](../../dev/channelizer-measurements.md#s3-cpu-0-costs-bench-date-not-recorded).

- The ring runs on CPU 1 (cooperative); the channelizer and the callback thread run on CPU 0 (preemptive, `CONFIG_ESP_SDR_CHANCAP_DSP_PRIORITY` and one below). Their stacks sit in the internal RAM above the bank.
- The channelizer runs at the highest preemptive priority and sleeps a tick whenever it has caught up, so the shell and the USB stack get CPU 0 in between.
- The chancap images run 20000 ticks a second, since a tick's sleep lasts up to two ticks and that wait comes out of the hand-over ring's slack.
- The channelizer holds the Wi-Fi MAC interrupt off on its CPU for the run, as the ring does on its own.
- Nothing cooperative may run on CPU 0 during a run. The USB device stack's thread, the DWC2 driver's thread and the CDC-ACM class's work queue all are by default, so the chancap images run them preemptible: `CONFIG_USBD_THREAD_PREEMPTIBLE` and `CONFIG_UDC_DWC2_THREAD_PREEMPTIBLE` (two local Zephyr options), and `CONFIG_SYSTEM_WORKQUEUE_PRIORITY=11`.
- When the channelizer falls more than 6656 samples (416 us) behind, it restarts from the newest data and counts an overrun; a ring gap starts a new epoch the same way.
- The hot paths use the vector unit or inline word copies, not the S3's ROM `memcpy()` and `memmove()` ([Chip notes](../../dev/chips.md)).
:::

### Polyphase filterbank on the ESP32-P4

The WHY2025 badge's ESP32-P4 channelizes the gapless stream of its ESP32-C6 radio in [osmosdr on the P4](../../../apps/osmosdr/doc/p4.rst) and in [pcap](../../../apps/pcap/README.rst). The same bank feeds the survey of [Burst gating and detection](../burst-gating.md).

With the C6 in gapless mode ([Gapless receive](../../samples/rings-c6.md#esp32-c6-gapless-80-mss)) and a channelizer requested, the segment blocks go through a polyphase filterbank, 2x oversampled, and a burst detector per channel. The samples of the open channels go out as channel blocks. The request's fields, the block format and the host command are in [osmosdr on the P4](../../../apps/osmosdr/doc/p4.rst).

:::{dropdown} Request, blocks and fixed point on PIE
- The request is `ESDR_REQ_SET_CHANNELIZER`, the filterbank and detector are in `esdr_pfbq.h` (in `include/esp_sdr/`), and the open channels' samples go out as `ESDR_BLK_CHAN` blocks.
- The filterbank runs in fixed point four frames at a time on the P4's PIE SIMD (`lib/esdr/src/esdr_pfbq_pie.S`), assembled by Espressif's assembler. What a build without that assembler does is in the README's build section.
- The rules for PIE code on the P4 are in [Chip notes](../../dev/chips.md).
- **Accuracy.** Against the float bank of the tests (`tests/common/src/esdr_pfb_ref.c`, the definition of `esdr_pfb.h` evaluated directly) the error stays within 0.4 sqrt(M) output units rms.
- `tests/unit/esdr_pfbq` checks that, and checks PIE against C bit for bit on the badge.
:::
