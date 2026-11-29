# Gapless receive

<!-- nav-start -->
Previous: [Snapshots](snapshots.md) · Up: [Samples in and out](index.md) · Next: [ESP32-S3 ring](rings-s3.md)
<!-- nav-end -->

A snapshot ([Snapshots](snapshots.md)) leaves a gap between one capture and the next. Two pieces of hardware give a
stream without gaps: the dump engine in its circular mode, which a CPU turns between banks, and
the modem diagnostic bus looped into a GDMA ring.

Both are introduced in [Samples in and out](index.md#hardware-that-moves-samples). This page
describes the ring of each chip.

| Ring | Chip | Header | Kconfig | Rate into memory | Sample bits | CPU |
|---|---|---|---|---|---|---|
| Dump engine over three banks | ESP32-S3 | `esp_sdr_ring.h` | `CONFIG_ESP_SDR_RING` | 16 MS/s | 10+10 | CPU 1, interrupts masked but for short windows |
| Dump engine over two blocks | ESP32-C6 | `esp_sdr_gapless.h` | `CONFIG_ESP_SDR_GAPLESS` | 80 MS/s, or 40 | 10+10, sent as int8 | the only core, interrupts off |
| Dump engine over two TCM groups | ESP32-S31 | `esp_sdr_dumpring.h` | `CONFIG_ESP_SDR_DUMPRING` | 20 MS/s or lower | 10+10 | turns a group a unit; the other core waits during a turn |
| Diagnostic bus | ESP32-C5 | `esp_sdr_diag.h` | `CONFIG_ESP_SDR_DIAG` | 40 MS/s | 4+4 | GDMA collects it; the CPU decimates |
| Diagnostic bus | ESP32-S31 | `esp_sdr_diag16.h` | `CONFIG_ESP_SDR_DIAG16` | 40 MS/s and lower, 80 MS/s (`wide4`) | 8+8, 4+4 | GDMA collects it |

The rings, one page each:

- [ESP32-S3 ring](rings-s3.md)
- [ESP32-C6 gapless 80 MS/s](rings-c6.md)
- [ESP32-S31 dump-engine ring](rings-s31-dump.md)
- [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md)
- [ESP32-S31 diagnostic-bus ring](rings-s31-diag.md)

```{toctree}
:maxdepth: 1
:hidden:

rings-s3
rings-c6
rings-s31-dump
rings-c5-diag
rings-s31-diag
```

<!-- nav-start -->
Previous: [Snapshots](snapshots.md) · Up: [Samples in and out](index.md) · Next: [ESP32-S3 ring](rings-s3.md)
<!-- nav-end -->
