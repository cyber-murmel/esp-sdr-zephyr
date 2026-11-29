## Configuration and API

### Structs and functions

One config struct describes the channel grid and the detector. Each finished packet reaches a
callback as one capture, which the consumer releases when done. The names follow the existing
`esp_sdr_ring` style (callbacks take `void *user` first, `_stop()` returns nothing).

This is the API as built (`include/esp_sdr/esp_sdr_chancap.h`). The per-channel rate is given
directly instead of an oversampling factor, since the decimator bank's rate is not a multiple of
the spacing.

#### Structs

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

#### Functions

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

### Contract

#### Buffer ownership

- The callback gets a capture it must give back with `esp_sdr_chancap_release()`. A USB sender
  can then transmit it without copying.
- Captures come from a fixed memory slab; when the slab is empty, new packets are dropped and
  counted.
- `apps/vrt_49_2` (S3 variant) already hands snapshots between threads through a `K_MEM_SLAB` and a message queue.

#### Callback context

- The callback runs on a work queue thread, never in the DMA or ring loop.
- The ring's own sink runs with interrupts masked and must not block, so the capture path copies
  out of it and does everything else on the thread.
- The 802.15.4 driver (`lib/ieee802154/ieee154_esp_sdr.c`) works this way: its sink copies into
  an internal-RAM ring, a thread drains it.
- The sink must write to internal RAM; PSRAM stores cost it about 20 cycles per sample.

#### Timestamps

- `index` counts raw input samples.
- The ring sink's own `index` counts decimated output samples; output sample k is input sample
  k × decimation (`esp_sdr_ring_now()`).
- Captures from different channels can then be ordered and paired, for example a packet with its
  acknowledgement.

#### Validation and thresholds

- At start, the sample rate must be an integer multiple of the spacing, and every channel must
  lie inside the usable band. `esp_sdr_chancap_start()` picks the tuning frequency itself and
  returns `-EINVAL` for an impossible grid.
- Thresholds are relative to a slowly tracked noise floor per channel, not absolute. Gain and
  interference change, and a fixed level would drift into always-on or never-on.

