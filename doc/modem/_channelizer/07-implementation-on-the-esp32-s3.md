## Implementation on the ESP32-S3

Built 2026-10-16: `lib/esp_sdr/src/esp_sdr_chancap.c`, the portable signal processing in
`esp_sdr_chancap_dsp.h`, the vector kernels in `esp_sdr_chancap_pie.S`.

### Input

The ring's raw mode (`ESP_SDR_RING_DECIM_RAW`) feeds the undecimated 16 MS/s stream to the sink,
and `spare_bank_app` leaves SRAM bank 2 to the capture: see
[Raw mode](../../samples/rings-s3.md#raw-mode) and
[Spare bank and snapshot play from a run](../../samples/rings-s3.md#spare-bank-and-snapshot-play-from-a-run).

### The 8-channel bank on two CPUs

The work of the filter bank is split over the CPUs.

- **Ring's CPU.** The sink computes the branch sums of every frame of 8 input samples straight from
  the ring's chunk (8 taps per lane, 40-bit accumulators). It writes them to a ring of 1024
  frames in bank 2 (32 KiB, 512 µs).
- **DFT.** The channelizer on the other CPU runs the DFT and the per-frame rotation over 8 frames
  at a time (`esp_sdr_chancap_post_n()`). The odd-stacking twiddle is merged into stage 1 as one
  Q14 complex multiply.
- **Vector stages.** Stages 2 and 3 run on I/Q together through `EE.VUNZIP.32` /
  `EE.VUNZIP.16`; the -j of stage 2 is done by 0/1 masks.
- **Gate.** The wideband gate's power comes from the sums (`EE.VMULAS.S16.ACCX`, one horizontal
  sum per sub-block).
- **Lookback.** The frames go to a frame ring of 512 in bank 2, which is the lookback of all
  channels at once. Captures read their lanes through one 8 x 8 transpose per run, only while one
  is open.
- **Detectors.** The per-channel detectors judge blocks of 32 output samples with one vector
  power call.

### Other grids and the engines

#### Hand-over ring

- The sink copies every chunk into a raw ring of 8192 samples in bank 2 with the vector unit:
  planar int16, the first 320 samples mirrored past the end so that a filter window never wraps.
- It sums the power of every 64-sample sub-block and publishes the write position.
- The channelizer thread runs two passes: the wideband gate on the sub-block powers, a lookback
  ahead of the channelizer; and the channelizer, which runs on a sub-block when the gate is or
  becomes open within that lookback.

So the delay line of the design is the hand-over ring itself, and the gate's decision reaches
the channelizer before the samples do.

#### Engines

- **Polyphase filter bank** for a spacing that divides 16 MHz: M = 16 MHz / spacing channels,
  8 taps per branch (Kaiser, 50 dB, cutoff 0.4 spacings), decimation M or M / 2, odd stacking so
  that the LO sits on a channel edge.
- **C reference.** It computes the same integer arithmetic as the kernels (saturating 16-bit
  adds, truncating Q14 products), and the bench checks both bit for bit on noise.
- **Decimator per channel** for other spacings: a Q14 mixer, a 32-tap low-pass, decimation
  16 MHz / rate (4 MS/s for 802.15.4, three channels in 16 MHz).

#### Grid rules and LO placement

`esp_sdr_chancap_start()` plans the grid by these rules:

- The grid must fit the ring's 16 MHz.
- A spacing that divides 16 MHz runs the filter bank at the spacing or twice it; other spacings
  run a decimator per channel at 16 MHz divided by an integer.
- The decimators' offsets from the LO must be multiples of 125 kHz.
- The LO is placed between two channels (filter bank) or 1.5 MHz off the center of the grid
  (decimator bank), so its leakage falls on a channel edge. Why the LO sits off a channel is in
  [Tuning](../../radio/tuning.md#lo-placement).

### Detectors and captures

#### Detectors

- Both gates are the same detector: a noise floor that follows power below four times itself at
  1/64 per block and creeps up otherwise, a threshold in dB above it with 3 dB of hysteresis, and
  a hang count.
- The wideband one judges 4 µs sub-blocks, the per-channel ones blocks of 32 output samples.
- A capture opens from the lookback (the frame ring, or the per-channel rings of the other grids,
  up to 7168 samples for all channels) and appends until the hang time ends or `max_capture_us` is
  reached.

#### Captures

- A PSRAM slab (`CONFIG_ESP_SDR_CHANCAP_SLAB_KB`, 512 KiB) is cut into buffers of
  `max_capture_us` samples at start.
- The channelizer thread fills them, a queue hands them to the callback thread, and
  `esp_sdr_chancap_release()` returns them.
- `index` is the ring sample index of the channel filter's window center, so captures on different
  channels line up.

### Threads and CPU 0

#### Placement and priorities

- The ring runs on CPU 1 (cooperative); the channelizer and the callback thread run on CPU 0
  (preemptive, `CONFIG_ESP_SDR_CHANCAP_DSP_PRIORITY` and one below).
- Their stacks sit in the internal RAM above the bank.
- The channelizer runs at the highest preemptive priority and sleeps a tick whenever it has
  caught up, so the shell and the USB stack get CPU 0 in between.

#### Tick rate

- The chancap images run 20000 ticks a second, since a tick's sleep lasts up to two ticks and
  that wait comes out of the hand-over ring's slack.
- A wake-up from the sink would be better, but a `k_sem_give()` from the ring loop cost the ring
  thousands of abandoned units a second.
- The two software interrupts the ring's CPU could raise belong to the flash stall.

#### Interrupts and cooperative threads

- The channelizer holds the Wi-Fi MAC interrupt off on its CPU for the run, as the ring does on
  its own (the handler took 400 µs per decoded packet).
- Nothing cooperative may run on CPU 0 during a run. The USB device stack's thread, the DWC2
  driver's thread and the CDC-ACM class's work queue all are by default, and held the CPU for
  160 to 800 µs per transfer burst (measured by sampling CPU 0's current thread from the ring's
  CPU).
- So the chancap images run them preemptible: `CONFIG_USBD_THREAD_PREEMPTIBLE` and
  `CONFIG_UDC_DWC2_THREAD_PREEMPTIBLE` (two local Zephyr options), and
  `CONFIG_SYSTEM_WORKQUEUE_PRIORITY=11`.

#### Overruns and copies

- When the channelizer falls more than 6656 samples (416 µs) behind, it restarts from the newest
  data and counts an overrun; a ring gap starts a new epoch the same way.
- The hot paths use the vector unit or inline word copies, not the S3's ROM `memcpy()` and
  `memmove()` ([Chip notes](../../dev/chips.md)).

### To the host

[chancap](../../../apps/chancap/README.rst) sends the captures to the host as VITA 49.2 in 4 KiB
blocks on a vendor bulk IN endpoint, and its host bridge turns them into GNU Radio PDUs; its
README describes the format. The tests of the capture (`tests/unit/chancap_dsp`,
`tests/integration/esp_sdr_chancap_api`) are in [Testing](../../dev/testing.md).

