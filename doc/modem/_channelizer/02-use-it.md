## Use it

Start a run with one config struct that describes the channel grid and the detector. Each finished packet reaches your callback as one capture, which you release when done. The shell commands for the ESP32-S3 are in [chancap](../../../apps/chancap/README.rst).

### Functions

The names follow the `esp_sdr_ring` style. The header is `include/esp_sdr/esp_sdr_chancap.h`.

| Function | Use |
|---|---|
| `esp_sdr_chancap_start()` | Start a run from a config; it picks the tuning frequency itself |
| `esp_sdr_chancap_set_gates()` | Switch the wideband and the per-channel gate |
| `esp_sdr_chancap_set_thresholds()` | Set both thresholds, in dB above the noise floor |
| `esp_sdr_chancap_release()` | Give a capture back after the callback |
| `esp_sdr_chancap_stop()` | Stop the run |
| `esp_sdr_chancap_active()` | Tell whether a run is active |
| `esp_sdr_chancap_get_stats()` | Copy the statistics of the run |
| `esp_sdr_chancap_get_plan()` | Copy the plan of the running or last run: LO, engine, taps |
| `esp_sdr_chancap_bench()` | Time the channelizer on noise-like data, while no run is active |

:::{dropdown} Config and capture structs
This is the API as built. The per-channel rate is given directly instead of an oversampling factor, since the decimator bank's rate is not a multiple of the spacing. The names follow the existing `esp_sdr_ring` style: callbacks take `void *user` first, and `_stop()` returns nothing.

```c
struct esp_sdr_chancap_cfg {
    uint32_t first_freq_hz;    /* centre of channel 0 */
    uint32_t spacing_hz;       /* 2 MHz BLE, 5 MHz 802.15.4 */
    uint16_t n_channels;
    uint32_t channel_rate_hz;  /* the spacing or twice it (filter bank), 16 MHz / n (decimators) */
    bool     wb_gate;          /* wideband gate on at start; see Runtime gating */
    bool     ch_gate;          /* per-channel gate on at start */
    int16_t  wb_threshold_db;  /* wideband gate, above the tracked noise floor */
    int16_t  ch_threshold_db;  /* per channel, above that channel's noise floor */
    uint32_t lookback_us;      /* delay line in front of the channelizer, e.g. 64 */
    uint32_t hang_us;          /* hold after power drops, e.g. 250 */
    uint32_t max_capture_us;   /* cap per capture; chunk length when ch_gate is off */
    esp_sdr_chancap_cb_t cb;
    void *user;
};

struct esp_sdr_chancap {
    uint16_t channel;          /* freq = first_freq_hz + channel * spacing_hz */
    uint64_t index;            /* raw input sample index of the first sample */
    uint32_t sample_rate;      /* per-channel rate */
    const int16_t *iq;         /* interleaved I/Q */
    size_t   n;                /* complex samples */
    int16_t  peak_db, noise_db;
    bool     truncated;        /* hit max_capture_us while the detector still saw power */
    bool     chunk;            /* fixed-length piece of a continuous stream (ch_gate off) */
};

typedef void (*esp_sdr_chancap_cb_t)(void *user, const struct esp_sdr_chancap *cap);
```

```c
int  esp_sdr_chancap_start(const struct esp_sdr_chancap_cfg *cfg);
int  esp_sdr_chancap_set_gates(bool wideband, bool per_channel);
int  esp_sdr_chancap_set_thresholds(int16_t wb_db, int16_t ch_db);
void esp_sdr_chancap_release(const struct esp_sdr_chancap *cap);
void esp_sdr_chancap_stop(void);
bool esp_sdr_chancap_active(void);
void esp_sdr_chancap_get_stats(struct esp_sdr_chancap_stats *stats);
void esp_sdr_chancap_get_plan(struct esp_sdr_chancap_plan *plan);   /* LO, engine, taps */
int  esp_sdr_chancap_bench(const struct esp_sdr_chancap_cfg *cfg, uint32_t pairs,
                           struct esp_sdr_chancap_bench_result *res);
```
:::

### Contract

- **Buffer ownership.** The callback gets a capture it must give back with `esp_sdr_chancap_release()`. A USB sender can then transmit it without copying.
- **Slab.** Captures come from a fixed memory slab. When the slab is empty, new packets are dropped and counted.
- **Timestamps.** `index` counts raw input samples. Captures from different channels can then be ordered and paired, for example a packet with its acknowledgement.
- **Validation.** At start, the sample rate must be an integer multiple of the spacing, and every channel must lie inside the usable band. The start call returns `-EINVAL` for an impossible grid.
- **Thresholds.** They are relative to a slowly tracked noise floor per channel, not absolute. Gain and interference change, and a fixed level would drift into always-on or never-on.

:::{dropdown} Callback context and sink rules
- The callback runs on a work queue thread, never in the DMA or ring loop.
- The ring's own sink runs with interrupts masked and must not block, so the capture path copies out of it and does everything else on the thread.
- The 802.15.4 driver (`lib/ieee802154/ieee154_esp_sdr.c`) works this way: its sink copies into an internal-RAM ring, a thread drains it.
- The sink must write to internal RAM; PSRAM stores cost it about 20 cycles per sample.
- The ring sink's own `index` counts decimated output samples; output sample k is input sample k × decimation (`esp_sdr_ring_now()`).
- `apps/vrt_49_2` (S3 variant) already hands snapshots between threads through a `K_MEM_SLAB` and a message queue.
:::

### Gating modes

Both gates switch on and off independently while running, through `esp_sdr_chancap_set_gates()`. Four modes result.

| Wideband gate | Per-channel gate | What the consumer gets | Use |
|---|---|---|---|
| on | on | one capture per packet per channel; channelizer idle while the band is quiet | promiscuous sniffing at the lowest average load |
| off | on | one capture per packet per channel; channelizer always running | a band so busy the wideband gate would never close anyway |
| on | off | every channel in full for each span the band is busy, all with the same start and end | recording bursts for offline analysis, including signals below the per-channel threshold |
| off | off | every channel gapless, in back-to-back chunks of `max_capture_us` with contiguous indices | feeding gapless demodulators or recorders on the host |

A switch follows these rules:

- **Takes effect at the next block boundary** of the ring, so a switch never splits a sample block.
- **Open captures are closed and delivered** when a switch would change how they end. No samples are lost or duplicated across a switch; `index` stays contiguous.
- **State keeps running while a gate is off.** The delay line keeps filling and every noise floor keeps tracking, so turning a gate on works at once, without a warm-up gap.
- **Thresholds** change at runtime through `esp_sdr_chancap_set_thresholds()`, on the same block boundary.
