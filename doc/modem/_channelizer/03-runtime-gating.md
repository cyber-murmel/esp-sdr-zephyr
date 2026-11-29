## Runtime gating

Both gates switch on and off independently while running, through
`esp_sdr_chancap_set_gates()`. The shell commands that do it are in
[chancap](../../../apps/chancap/README.rst).

### The four modes

| Wideband gate | Per-channel gate | What the consumer gets | Use |
|---|---|---|---|
| on | on | one capture per packet per channel; channelizer idle while the band is quiet | promiscuous sniffing at the lowest average load |
| off | on | one capture per packet per channel; channelizer always running | a band so busy the wideband gate would never close anyway |
| on | off | every channel in full for each span the band is busy, all with the same start and end | recording bursts for offline analysis, including signals below the per-channel threshold |
| off | off | every channel as a continuous stream, cut into back-to-back chunks of `max_capture_us` with contiguous indices | feeding continuous demodulators or recorders on the host |

### Switching rules

- **Takes effect at the next block boundary** of the ring, so a switch never splits a sample
  block.
- **Open captures are closed and delivered** when a switch would change how they end. No samples
  are lost or duplicated across a switch; `index` stays contiguous.
- **State keeps running while a gate is off.** The delay line keeps filling and every noise floor
  keeps tracking, so turning a gate on works at once, without a warm-up gap.
- **Thresholds** change at runtime through `esp_sdr_chancap_set_thresholds()`, on the same block
  boundary.

