## Pipeline

Two power detectors gate the work. A cheap wideband detector decides when the channelizer runs,
and a per-channel detector decides which samples become a capture.

![Capture pipeline: two detectors, one delay line](chancap-pipeline.svg)

### Two detectors, one delay line

1. **Wideband gate.** A running average of the raw signal power is compared against a tracked
   noise floor. The gate opens on a rise and closes after the hang time.
2. **Delay line.** The channelizer reads the raw stream a fixed 64 µs (plus its filter length)
   behind the gate. When the gate opens, the channelizer starts on samples from before the burst,
   so nothing has to be caught up and the preamble is kept.
3. **Channelizer.** A polyphase filter bank splits the band into M channels at the per-channel
   rate.
4. **Per-channel detection.** Each channel has its own noise floor, threshold and hang time. A
   packet's capture runs from a bit before its trigger to the end of its hang time, taken from
   that channel's ring buffer.
5. **Callback.** One capture per packet goes to the consumer, which sends it to the host or
   processes it on the chip.

On the ESP32-S3 the ring runs at 16 MS/s without decimation on CPU 1 and hands the stream to
CPU 0 through SRAM bank 2. There the wideband gate runs, a polyphase filter bank (8 channels on
the vector unit) or a decimator per channel (other grids) splits the band, and the per-channel
detectors cut the packets out. Captures live in a PSRAM slab.

### Load

- Gating lowers the average load, not the peak: while the gate is open, the channelizer must
  keep up with the full input rate.
- At 2.4 GHz, Wi-Fi will hold the gate open much of the time.
- Either gate can be switched off at runtime, which turns the pipeline into a continuous
  channelizer, a continuous per-packet sniffer or anything between (next section).

