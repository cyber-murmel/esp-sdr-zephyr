# Gapless receive

<!-- nav-start -->
Previous: [Snapshots](snapshots.md) · Up: [Samples in and out](index.md) · Next: [ESP32-S3 ring](rings-s3.md)
<!-- nav-end -->

A snapshot leaves a gap between one capture and the next. This page names the two pieces of hardware that stream without gaps and lists the ring each chip uses. You learn which ring fits a chip and where its page is. Read [Snapshots](snapshots.md) first.

## Concept

Two pieces of hardware give a stream without gaps. One is the dump engine in its circular mode, which a CPU turns between banks. The other is the modem diagnostic bus looped into a GDMA ring. Both are introduced in [The sample chain](chain.md#hardware-that-moves-samples).

## Per chip

| Ring | Chip | Header | Kconfig | Rate into memory | Sample bits | CPU |
|---|---|---|---|---|---|---|
| Dump engine over three banks | ESP32-S3 | `esp_sdr_ring.h` | `CONFIG_ESP_SDR_RING` | 16 MS/s (M) | 10+10 | CPU 1, interrupts masked but for short windows |
| Dump engine over two blocks | ESP32-C6 | `esp_sdr_gapless.h` | `CONFIG_ESP_SDR_GAPLESS` | 80 MS/s, or 40 (M) | 10+10, sent as int8 | the only core, interrupts off |
| Dump engine over two TCM groups | ESP32-S31 | `esp_sdr_dumpring.h` | `CONFIG_ESP_SDR_DUMPRING` | 20 MS/s or lower (M) | 10+10 | turns a group a unit; the other core waits during a turn |
| Diagnostic bus | ESP32-C5 | `esp_sdr_diag.h` | `CONFIG_ESP_SDR_DIAG` | 40 MS/s (M) | 4+4 | GDMA collects it; the CPU decimates |
| Diagnostic bus | ESP32-S31 | `esp_sdr_diag16.h` | `CONFIG_ESP_SDR_DIAG16` | 40 MS/s and lower, 80 MS/s (`wide4`) (M) | 8+8, 4+4 | GDMA collects it |

The best rate per board, including the host link, is in [Sample rates per board](rates.md). The rings, one page each:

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

## Further reading

- **Use it:** [Host transports](transports.md): the links that carry a ring to a host.
- **Go deeper:** [The sample chain](chain.md#sram-bank-ownership): the memory each engine takes.
- **Look up:** [Sample rates per board](rates.md): the rate of every ring.

<!-- nav-start -->
Previous: [Snapshots](snapshots.md) · Up: [Samples in and out](index.md) · Next: [ESP32-S3 ring](rings-s3.md)
<!-- nav-end -->
