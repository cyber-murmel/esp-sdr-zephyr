## Concept

A channelizer hands you one I/Q capture per packet per channel, with a timestamp and metadata. You describe a grid of equally spaced channels by its first frequency, spacing and count. The consumer decides what happens next: send each capture to the host as a GNU Radio PDU, or demodulate it on the chip.

- **In scope:** any uniform channel grid inside the captured bandwidth. Examples are BLE at 2 MHz spacing and IEEE 802.15.4 at 5 MHz spacing, both in promiscuous mode.
- **Out of scope:** demodulation itself, mixed grids in one instance, and transmit.
- **Not a goal:** a live spectrum view. Frame-based FFTs already cover that better.

This is the first technique page of [Modulation and coding](../index.md). The Bluetooth LE captures in [GFSK and Bluetooth LE](../gfsk.md) and the survey in [Burst gating and detection](../burst-gating.md) start from its channels.

### Pipeline

Two power detectors gate the work. A cheap wideband detector decides when the channelizer runs, and a per-channel detector decides which samples become a capture.

![Block diagram of the capture pipeline: a wideband gate watches the raw stream, a delay line holds it back, the channelizer splits it into channels, and a per-channel detector cuts out one capture per packet.](chancap-pipeline.svg)

*The wideband gate wakes the channelizer, and a delay line keeps the samples from before the burst, so the preamble is not lost.*

1. **Wideband gate.** A running average of the raw signal power is compared against a tracked noise floor. The gate opens on a rise and closes after the hang time.
2. **Delay line.** The channelizer reads the raw stream a fixed 64 us (plus its filter length) behind the gate. When the gate opens, the channelizer starts on samples from before the burst, so nothing has to be caught up and the preamble is kept.
3. **Channelizer.** A polyphase filter bank splits the band into M channels at the per-channel rate.
4. **Per-channel detection.** Each channel has its own noise floor, threshold and hang time. A packet's capture runs from a bit before its trigger to the end of its hang time, taken from that channel's ring.
5. **Callback.** One capture per packet goes to the consumer, which sends it to the host or processes it on the chip.

Gating lowers the average load, not the peak ([Limits](#limits)). Either gate can be switched off at runtime, which turns the pipeline into a gapless channelizer, an always-on per-packet sniffer or anything between ([Gating modes](#gating-modes)).
