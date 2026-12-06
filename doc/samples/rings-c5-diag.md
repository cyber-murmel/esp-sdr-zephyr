# ESP32-C5 diagnostic-bus ring

<!-- nav-start -->
Previous: [ESP32-S31 dump-engine ring](rings-s31-dump.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-S31 diagnostic-bus ring](rings-s31-diag.md)
<!-- nav-end -->

The C5 streams 40 MS/s gapless by reading the modem's diagnostic bus through the GPIO matrix into a parallel input and a DMA ring. This page shows how that path works and what was measured. It is one ring of [Gapless receive](rings.md).

## Status

| Property | Value |
|---|---|
| Library call | `ESP_SDR_DIAG` (`esp_sdr_diag.h`, `CONFIG_ESP_SDR_DIAG`) |
| Rate | 40 MS/s |
| Source | the modem's diagnostic bus, four bits each of I/Q |
| Sampler | PARLIO RX, 8 bits wide |
| Transfer | GDMA ring of 16 descriptors |

The method is ESPsoup's (github.com/pit711/espsoup-firmware), itself after ESP-SDR's S31 streaming and Twotoz/C5VRX. <!-- term-ok -->

## How it works

### Free-running engine

The dump engine runs free and never stops, so the diagnostic bus keeps carrying the dump word. It is started with RUN and a trigger pulse. Then the SRAM usage register is written back, so that the CPU owns block 1 again. The engine writes nothing into the block afterwards.

### Lanes through the GPIO matrix

- Eight lanes, a window of 4 bits of each of I/Q, go through the GPIO matrix to eight pads.
- From there they go straight back into the eight PARLIO data inputs. No wire is needed.
- The pads have output enabled and input enabled.

The pads really toggle at up to 40 MHz, so nothing may be connected to the eight pads ESPsoup uses. The board files here use none of them; the C5-Zero's schematic was not checked.

### PARLIO sampling

PARLIO RX runs at 40 MHz, 8 bits wide, on the rising edge, with a soft delimiter and EOF at the ring length. It takes every second sample of the 80 MS/s bus, as a Q nibble and an I nibble per byte.

- The lane order was settled against the 10-bit capture: I + jQ gives a tone at +f, as the capture does.
- There is no filter before the sampling: narrow the low-pass to 20 MHz or less ([Filters](../radio/filters.md)).

### GDMA ring

A GDMA RX channel runs over a circular ring of 16 descriptors of 3584 bytes, in the lower half of block 1. The hardware writes the received length back into every finished descriptor.

- The interrupt walks the ring from the last descriptor seen and clears the length, so interrupts that merge lose nothing.
- The last 8 KiB of that half hold the descriptors and the consumer's buffers.
- The `osmosdr-serial` image has 144 bytes of RAM margin without the mode.

:::{dropdown} Lanes, pads, GDMA and ablation
Register words, signal indexes, pad numbers and the ablation of the lane word are in [Ring measurements](../dev/ring-measurements.md#c5-diagnostic-bus-ring-addresses-and-ablation). In short:

- The dump engine's count is 17 bits and counts above 65535 never reach DONE.
- `MODEM_DIAG[9:0]` is the Q field and `[19:10]` the I field.
- Only the lane word matters: without its enable bit, or with other lane numbers, the bus carries no I/Q.
- The I/Q stays with RUN cleared after the start and with either clock force cleared.
:::

## Pitfalls

### Level and clipping

- **Problem.** The nibble window needs the level: a signal that exceeds `8 << lsb` counts wraps.
- **Symptom.** At RX gain 60 on a hot link the front end clips and every window is useless.
- **Fix.** Lower the gain: from index 48 up the C5 clips a tone that sits 10 dB below full scale at index 40.
- **Check.** No check is recorded.

## Results

- 40 MB/s for 40 s: 0 skipped blocks and +0.15 ppm against the system timer (M, [log](../dev/ring-measurements.md#c5-diagnostic-bus-ring-addresses-and-ablation)). A byte lost per ring wrap would show as -17 ppm.
- A boxcar of 16 and a third-order CIC cost 4.1 to 4.4 CPU cycles per byte at 240 MHz, against a budget of 6.0 (M, same log). The boxcar is SWAR on four words. With the USB service of `osmosdr-serial` the cost is 5.7 (M, same log).
- `osmosdr-serial`'s 250 kS/s stream ran 60 s with no index jump (M, same log).
- `tests/regression/stream_gapless` runs both receive paths against a C6 transmitter.

How the USB-Serial-JTAG FIFO must be served to carry the stream is in [Host transports](transports.md#usb-serial-jtag).

## Further reading

- **Go deeper:** [Host transports](transports.md): serving the USB FIFO.
- **Evidence:** [Ring measurements](../dev/ring-measurements.md): addresses, ablation and runs.
- **Look up:** [Filters](../radio/filters.md): the low-pass before the sampling.

<!-- nav-start -->
Previous: [ESP32-S31 dump-engine ring](rings-s31-dump.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-S31 diagnostic-bus ring](rings-s31-diag.md)
<!-- nav-end -->
