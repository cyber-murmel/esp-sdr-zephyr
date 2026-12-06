## Retune time

A retune takes about 3161 us on the Wi-Fi channel grid and 3784 to 3804 us off it, on a XIAO ESP32S3 (M, [retune log](../../dev/tuning-measurements.md#retune-time-2026-10-14)).

- Every retune waits 3 ms for the analog chain to settle: a fixed busy wait in the library.
- An off-grid MHz adds a VCO calibration of about 0.6 ms.
- A turnaround between receive and transmit can skip the retune and its settle ([Transmit](../../samples/transmit.md), "Turnaround").
- The Ubertooth app's own retunes are measured in [Ubertooth internals](../../apps/ubertooth-internals.md).

### Keeping the kHz offset

A tune that leaves the kHz offset alone needs one retune, not two. Apps keep the kHz offset where they can; see the [Scan log](../../dev/tuning-measurements.md#scan-ranges-and-retunes-2026-11-10).
