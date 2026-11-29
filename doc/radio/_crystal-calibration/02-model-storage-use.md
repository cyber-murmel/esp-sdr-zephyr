## Temperature model

### The sensor

`apps/common/dietemp.overlay` enables the chip's temperature sensor (`coretemp`, alias
`die-temp0`). The S3, C6, C5 and P4 have one, the classic ESP32 not. `esp_sdr_get_temp_dc()` reads
it, and keeps the reading for a second.

### Points and fit

Each calibration records the temperature and adds a point (temperature, ppb) to the record. A point
within 2 degC of an earlier one replaces it, and with eight points the oldest goes.
`esp_sdr_cal_eval()` fits them:

| Points | Fit |
|---|---|
| one | a constant |
| two | the line through them |
| three or more | a least-squares quadratic once they span 10 degC, a least-squares line before |

The model is never extrapolated more than 10 degC past the points.

### When the model applies

- The library evaluates the model at every full retune: `esp_sdr_rx_prepare()` (set_freq, stream
  starts), `esp_sdr_tx_prepare()` and the paced transmit start.
- The fast RX/TX turnarounds keep the last value (the S3 ring's 802.15.4 ACK path turns around in
  microseconds).
- A running stream keeps the correction it started with.
- `esp_sdr_set_freq_corr_ppb()` sets a constant and drops the model.

### Die vs crystal

The die temperature leads the crystal's (self heating), so the model is per board and enclosure.

## Storage

### Settings record

- `esp_sdr_cal_load()`, `esp_sdr_cal_save()` and `esp_sdr_cal_clear()` keep one record under the
  settings key `esp_sdr/cal`: the correction, how it was measured (cell, carrier, estimates,
  spread, temperature) and up to eight temperature points.
- The app picks the settings backend. `apps/common/calstore.conf` sets the file backend at
  `/FLASH:/settings`, the FAT volume name the MicroPython platforms use.
- `apps/common/calstore.overlay` puts that volume on the storage partition for apps that have none
  (automounted, formatted on first mount).
- The S31 multiapp host keeps it in a partition of its own, `calibration` (16 KiB), on ZMS settings
  (`apps/multiapp/boards/partitions_s31.dtsi`), not on the FAT volume.
- `esp_sdr_init()` applies the stored record before it first tunes.
  `esp_sdr_get_freq_corr_model()` is the record in force.

### WHY2025 badge record

The WHY2025 badge's C6 has no room for a store: its image fills SRAM block 0 beside the gapless
ring. So the badge's record lives on the P4 (`/FLASH:/esdr_cal.bin`) and goes to the C6 again
whenever an app starts the radio (`ltecal.restore()` from the GNU Radio shim).

## Using it

### rfprobe

[rfprobe](../../../apps/rfprobe/README.rst) takes the calibration and the temperature: `probe cal lte`
measures, applies and stores; `probe cal show`, `probe cal set`, `probe cal clear` and `probe temp`
complete it. Its "Shell" section lists the arguments.

### Survey tips

The survey searches runs of steps 6 dB over the band's median, each from its centre. Where the
downlinks fill the band none stands out (band 1 at the desk, 2026-11-03: every step 3 to 9 dB over
the floor above it, in bursts). It then takes the strongest steps instead, which need not be a
carrier's centre.

A span of one step at a known centre (`probe cal lte 2135 2135 50`) searches only there. The S3
devkit decoded cell 150 that way at gain 50, not at 60.

### Protocol requests

`apps/osmosdr/src/esdr_proto.h` defines the requests, and `apps/common/src/esdr_cal.c` answers them
on a chip with the radio:

| Request | Content |
|---|---|
| `GET_TEMP` (0x18, in) | the die temperature in 0.1 degC, 2 bytes signed (`-ENOTSUP` without the sensor) |
| `GET_CAL` (0x19, in) | `struct esdr_cal`, the calibration state (below) |
| `SET_CAL` (0x1a) | a calibration, its kind chosen by wValue (below) |

- They are separate from `SET_FREQ_CORR`, the host's own correction on top.
- [osmosdr_serial](../../../apps/osmosdr_serial/README.rst) and the
  [micropython](../../../apps/micropython/README.rst) radios take all of them.
- The S3 [osmosdr](../../../apps/osmosdr/README.rst) app answers `GET_CAL` only, as its README says,
  though its `apps/osmosdr/src/sdr.c` answers `GET_TEMP` too. A `SET_CAL` would have to wait for
  its worker thread.
- On the serial link every request stops a running stream for a moment, so read them between
  runs.

#### Calibration state

`GET_CAL` returns `struct esdr_cal`:

- the device's own crystal correction in force (the library's, under `SET_FREQ_CORR`);
- the LO residual: where it leaves the LO, whole kHz at the PLL;
- the die temperature;
- the record behind it, with its temperature points;
- whether it is stored.

#### Setting a calibration

| `SET_CAL` wValue | Payload |
|---|---|
| 0 | a measured crystal error (`struct esdr_cal_meas`), a point of the temperature model |
| 1 | a constant in ppb, 4 bytes signed |
| 2 | none |
| 3 | a whole record (`struct esdr_cal_rec`, as `GET_CAL` gave it) |

The calibration applies from the next tuning and is stored where the device has a store
(`last_store` tells).

### Host tools

- `esdr_usb temp | cal | cal-set -p ppb | cal-clear`
- `esdr_serial.py PORT cal [--set PPB | --clear]`
- SoapySDR sensors `temperature`, `corr_ppb` and `lo_residual_hz` (`SoapySDRUtil --probe` lists
  them)
