## Temperature model

The chip's temperature sensor (`coretemp`, alias `die-temp0`) is enabled by `lib/app_common/dietemp.overlay`. The S3, C6, C5 and P4 have one, the ESP32 does not. `esp_sdr_get_temp_dc()` reads it and keeps the reading for a second.

Each calibration records the temperature and adds a point (temperature, ppb) to the record. A point within 2 degC of an earlier one replaces it, and with eight points the oldest goes. `esp_sdr_cal_eval()` fits the points:

| Points | Fit |
|---|---|
| one | a constant |
| two | the line through them |
| three or more | a least-squares quadratic once they span 10 degC, a least-squares line before |

The model is never extrapolated more than 10 degC past the points. The die temperature leads the crystal's (self heating), so the model is per board and enclosure.

When the model applies:

- **Full retunes:** the library evaluates it at `esp_sdr_rx_prepare()` (set_freq, stream starts), `esp_sdr_tx_prepare()` and the paced transmit start.
- **Fast turnarounds:** they keep the last value. The S3 ring's 802.15.4 ACK path turns around in microseconds.
- **Running streams:** a stream keeps the correction it started with.
- **Constant:** `esp_sdr_set_freq_corr_ppb()` sets a constant and drops the model.

## Storage

The calls `esp_sdr_cal_load()`, `esp_sdr_cal_save()` and `esp_sdr_cal_clear()` handle one record. It sits under the settings key `esp_sdr/cal` and holds the correction, how it was measured (cell, carrier, estimates, spread, temperature) and up to eight temperature points. `esp_sdr_init()` applies the stored record before it first tunes. `esp_sdr_get_freq_corr_model()` is the record in force.

The WHY2025 badge's C6 has no room for a store, because its image fills SRAM block 0 beside the gapless ring. So the badge's record lives on the P4 (`/FLASH:/esdr_cal.bin`). It goes to the C6 again whenever an app starts the radio (`ltecal.restore()` from the GNU Radio shim).

:::{dropdown} Settings backend per app
- The app picks the settings backend. `lib/app_common/calstore.conf` sets the file backend at `/FLASH:/settings`, the FAT volume name the MicroPython platforms use.
- `lib/app_common/calstore.overlay` puts that volume on the storage partition for apps that have none. It is automounted and formatted on first mount.
- The S31 loader keeps the record in a partition of its own, `calibration` (16 KiB), on ZMS settings (`lib/app_common/dts/partitions_s31.dtsi`). It does not use the FAT volume.
:::

## Calibrating a board

[rfprobe](../../../tests/bench/rfprobe/README.rst) takes the calibration and the temperature. `probe cal lte` measures, applies and stores. The show, set and clear subcommands and `probe temp` do the rest. Its "Shell" section lists the arguments.

The survey searches runs of steps 6 dB over the band's median, each from its center. Where the downlinks fill the band none stands out. In band 1 every step was 3 to 9 dB over the floor above it, in bursts. The survey then takes the strongest steps instead, which need not be a carrier's center.

A span of one step at a known center (`probe cal lte 2135 2135 50`) searches only there. The S3 board decoded a cell that way at gain 50, not at 60.

Host tools:

- **USB:** `esdr_usb temp | cal | cal-set -p ppb | cal-clear`.
- **Serial:** `esdr_serial.py PORT cal [--set PPB | --clear]`.
- **SoapySDR:** the sensors `temperature`, `corr_ppb` and `lo_residual_hz`. `SoapySDRUtil --probe` lists them.

:::{dropdown} Protocol requests
`include/esp_sdr/esdr_proto.h` defines the requests, and `lib/esdr/src/esdr_cal.c` answers them on a chip with the radio.

| Request | Content |
|---|---|
| `GET_TEMP` (0x18, in) | the die temperature in 0.1 degC, 2 bytes signed (`-ENOTSUP` without the sensor) |
| `GET_CAL` (0x19, in) | `struct esdr_cal`, the calibration state |
| `SET_CAL` (0x1a) | a calibration, its kind chosen by wValue |

- They are separate from `SET_FREQ_CORR`, the host's own correction on top.
- [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) and the [micropython](../../../apps/micropython/README.rst) radios take all of them.
- The S3 [osmosdr](../../../apps/osmosdr/README.rst) app answers `GET_CAL` only, as its README says. Its `apps/osmosdr/src/sdr.c` answers `GET_TEMP` too. A `SET_CAL` would have to wait for its worker thread.
- On the serial link every request stops a running stream for a moment, so read them between runs.

`GET_CAL` returns `struct esdr_cal`:

- the board's own crystal correction in force (the library's, under `SET_FREQ_CORR`);
- the LO residual: where it leaves the LO, whole kHz at the PLL;
- the die temperature;
- the record behind it, with its temperature points;
- whether it is stored.

| `SET_CAL` wValue | Payload |
|---|---|
| 0 | a measured crystal error (`struct esdr_cal_meas`), a point of the temperature model |
| 1 | a constant in ppb, 4 bytes signed |
| 2 | none |
| 3 | a whole record (`struct esdr_cal_rec`, as `GET_CAL` gave it) |

The calibration applies from the next tuning and is stored where the board has a store (`last_store` tells).
:::
