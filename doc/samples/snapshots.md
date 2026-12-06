# Snapshots

<!-- nav-start -->
Previous: [Operating modes](modes.md) · Up: [Samples in and out](index.md) · Next: [Gapless receive](rings.md)
<!-- nav-end -->

A snapshot is taken in one shot: the dump engine fills a bank and the CPU reads it afterward. You learn the lengths, rates and modes per chip and the C6's triggered snapshots. The engine is in [The sample chain](chain.md#dump-engine); [Gapless receive](rings.md) continues where a snapshot ends.

## How a snapshot is captured

- The dump engine writes raw I/Q words directly into the selected DRAM bank.
- The CPU does not touch samples until `esp_sdr_rx_capture_iq()` reads that bank after the snapshot completes.

### Short captures

- The engine can stop early without an error.
- `capture_locked()` writes a sentinel into the first and last word and fails the capture if either survives.
- Checking every word instead cost 1.2 ms for a full bank (M).

## Lengths and rates

- A snapshot holds 256 to 16380 samples. The upper limit is a 14-bit count (`ESP_SDR_SAMPLES_MAX`).
- In the looped mode a frame must fit twice into one capture window, so that a whole copy is always present. The bytes a window can carry therefore depend on the payload bits each captured sample holds.
- The analog low-pass filter limits the band before the engine ([Filters](../radio/filters.md)). An optional CIC decimation follows in software.
- The gapless ring and the channelized capture built on it are in [Gapless receive](rings.md) and [Channelizer](../modem/channelizer.md).

| Chip | Snapshot rates (MS/s) | Where the rate is set |
|---|---|---|
| ESP32-S3 | 80, 40, 16 (S) | the dump rate fields, [ESP32-S3 registers](../dev/registers-esp32s3.md); 40 MS/s passes the decimation filter ([Filters](../radio/filters.md)) |
| ESP32-C6 | 80 only (S) | `DUMP_CTRL_REG`, [ESP32-C6 registers](../dev/registers-esp32c6.md) |
| ESP32-C5 | 80, 40, 20, 10, 8, 4 (M) | the rate index ([ESP32-C5](#esp32-c5)) |
| ESP32-S31 | 80, 40, 20, 10, 8, 4 (M) | the rate field ([ESP32-S31](#esp32-s31)) |
| ESP32 | 80, 40, 16 (S) | `lib/esp_sdr/Kconfig` |

## Capture modes

`rx_mode` selects the mode per snapshot.

| Mode | Function | Kconfig | What the CPU does |
|---|---|---|---|
| Raw | `esp_sdr_rx_capture_iq()` | `CONFIG_ESP_SDR` | reads the bank after the snapshot |
| Decimated | `esp_sdr_rx_capture_decimated()` | `CONFIG_ESP_SDR_RX_DECIM` | filters the snapshot with a CIC and decimates it |
| Folded | `esp_sdr_rx_capture_folded()` | `CONFIG_ESP_SDR_RX_DECIM` | folds the snapshot instead of filtering it |
| Callback | `esp_sdr_rx_capture_with()` | `CONFIG_ESP_SDR` | hands the raw words to the caller's function, under the lock |

The callback mode is what the S31 MicroPython's stream decimator uses.

## Per chip

### ESP32-C6

The library captures C6 snapshots at 80 MS/s only. The gapless ring uses the engine's rate bit for 40 MS/s ([Gapless receive](rings-c6.md#half-rate)).

### ESP32-C5

The dump engine is the C6's with a rate field. It was measured on one ESP32-C5-Zero ([Chip notes](../dev/chips.md) lists the bench). The field addresses are in [Sample memory](../dev/sample-memory.md#esp32-c5-snapshot-registers).

- `ESP_SDR_RATE_20MSPS` to `_4MSPS` are C5 only.
- The C5 build skips the C6's dump source gate register, whose access stalls the bus ([Chip notes](../dev/chips.md)).

| Rate index | Rate | 16380 samples took | Grade |
|---|---|---|---|
| 0 | 80 MS/s | 208 us | M |
| 1 | 40 MS/s | 412 us | M |
| 2 | 20 MS/s | 822 us | M |
| 3 | 10 MS/s | 1640 us | M |
| 4 | 8 MS/s | 2050 us | M |
| 5 | 4 MS/s | 4098 us | M |

:::{dropdown} C5 snapshot fields
| Field | Value |
|---|---|
| Raw source | 15, in bits 20:17 of the dump control register |
| Rate index | bits 23:21 (table above) |
| Count | 17 bits; the count field (bits 15:0) advances by 10 samples per 2.5 us at index 5 |
| Lanes | the lane register, as librftest's `adctrig()` |
:::

### ESP32-S31

The S31's finite mode writes at TCM offset 0, over the image, so a snapshot runs in the circular mode and stops before it wraps. The `esp_sdr_rx_api` test checks the code's CRC around snapshots.

The snapshot durations match the rates to the microsecond (M).

- The engine owns the TCM's upper group while it writes ([SRAM bank ownership](chain.md#sram-bank-ownership)). Hence interrupts are off, code and stack sit below the group and there are no ROM or PHY calls, for up to 4.2 ms at 4 MS/s.
- With `CONFIG_SMP` the other core waits meanwhile in its stall interrupt, which spins in IRAM with its interrupts off.
- There is no done flag: the write index counts.
- The first 256 samples are the engine settling.

:::{dropdown} S31 rate fields and the pause order
| Rate field | Rate |
|---|---|
| 0 | 80 MS/s |
| 1 | 40 MS/s |
| 3 | 20 MS/s |
| 5 | 10 MS/s |
| 7 | 8 MS/s |
| 9 | 4 MS/s |

`soc_mp_pause_others()` comes first, with this core's interrupts still open. The other core may hold the pause for a flash write and have to park this one.
:::

### ESP32

The MCH2022 badge's ESP32 chip streams 16 MS/s snapshots decimated by the library, as [osmosdr serial](../../apps/osmosdr/doc/serial.rst) and the [MCH2022 badge](../apps/mch2022.md) describe.

## Triggered snapshots

On the ESP32-C6, `ESDR_MODE_TRIGGER` keeps the whole 80 MS/s, but only around bursts. [osmosdr](../../apps/osmosdr/README.rst), [osmosdr serial](../../apps/osmosdr/doc/serial.rst) and [osmosdr on the P4](../../apps/osmosdr/doc/p4.rst) take the snapshots to a host. The option is `CONFIG_ESP_SDR_TRIG` (`include/esp_sdr/esp_sdr_trig.h`).

### Trigger rule

- The dump engine writes a circular ring of 16384 samples (205 us) into SRAM block 2.
- Meanwhile the CPU reads the IQ estimator's running sums of I^2 + Q^2 and of the I sum and the Q sum over the same 80 MHz input. It does so every 10 us and subtracts the last reading. That gives each window's power about its mean, so the receiver's DC does not count.
- Three windows in a row whose power passes the threshold after a quiet one let the engine run on, for the samples asked for after the first of them. Then the engine stops.
- The threshold (`ESDR_REQ_SET_TRIGGER`) is a multiple of the quiet baseline, 8 by default.
- Bursts shorter than 20 to 30 us do not trigger. That keeps out a 1.75 us glitch the Wi-Fi driver puts into the receiver every 139 ms in some of its states (M).

### Ring and dead time

- The newest 16320 samples (`ESDR_TRIG_SAMPLES`) make a snapshot. [osmosdr serial](../../apps/osmosdr/doc/serial.rst) sends it to the host: its blocks, flags and sample index are in that README.
- The engine never writes the block's upper 64 KiB: the blocks are packed there and sent by DMA from it, after which the ring runs again.
- That dead time is about 4 ms: packing, and 33 KB over SDIO at 11.5 MB/s (D). So a busy band yields some tens of snapshots a second (D).

### Measured

- The WHY badge's P4 received 5.6 snapshots a second in office Wi-Fi (D, [osmosdr serial](../../apps/osmosdr/doc/serial.rst)).
- A gapless 40 MS/s stream does not fit the SDIO link, hence the snapshots ([SDIO ceiling](transports.md#sdio-ceiling)).

## Further reading

- **Use it:** [osmosdr serial](../../apps/osmosdr/doc/serial.rst): triggered snapshots on a host.
- **Go deeper:** [Channelizer](../modem/channelizer.md): the channelized capture built on a ring.
- **Evidence:** [Sample memory](../dev/sample-memory.md): the C5 snapshot register addresses.
- **Look up:** [Sample rates per board](rates.md): the rates of every path.

<!-- nav-start -->
Previous: [Operating modes](modes.md) · Up: [Samples in and out](index.md) · Next: [Gapless receive](rings.md)
<!-- nav-end -->
