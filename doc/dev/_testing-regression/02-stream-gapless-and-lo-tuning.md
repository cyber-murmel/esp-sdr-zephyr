### stream_gapless

#### Setup

- `tests/regression/stream_gapless` builds `apps/osmosdr_serial` from its own directory, as
  `ieee802154_link` does `tests/bench/wpan`. `diag.conf` of the app selects the ring for the `.c5_diag`
  image.
- It needs the C6 and a C5 on a coax link with a 30 dB attenuator between their U.FL ports, at
  2437 MHz.
- The pytest asks twister for the flashed boards, lets go of their consoles (the stream is raw)
  and drives them with `apps/osmosdr_serial/tools/esdr_serial.py`.
- For each direction (C6 to C5, C5 to C6) and for the receive rates 250 and 31.25 kS/s, one board
  transmits a tone at 125 kS/s.
- After 15 s (the transmitter's tone drifts a few ppm while it warms up) the other records 10 s.

#### What passes

- A usable link: the tone at least 30 dB over the median bin and inside the band.
- The samples the stream owes (98 %), no index jump, no overflow flag, no lost sample counted by
  the board (`rx_overflows`, `rx_ring_lost_pairs`).
- `apps/osmosdr_serial/tools/gapcheck.py` finds no gap in the tone. It tracks the tone segment by
  segment, demodulates, averages blocks of 64 samples and looks for a spike in the block phase (k
  lost samples are k * 360 * f / fs degrees) or a dip of the amplitude (zero-filled samples).
- Phase noise of the blocks is about 1 degree at the bench levels; the threshold is 30 degrees.
- The transmitter played 99.5 % of what it was given (`tx_underruns`), and the host fed it in real
  time.
- A failure carries the evidence in one line: sample count, flags, index jumps, the tone's
  frequency and level, and the board's counters.

#### Desk levels and overrides

| Setting | Desk value | Override |
|---|---|---|
| C5 receive gain index | 40, about 10 dB below full scale; from index 48 up the C5 clips | `ESP_SDR_STREAM_C5_RX_GAIN` |
| C6 receive gain index | 30 | `ESP_SDR_STREAM_C6_RX_GAIN` |
| transmit step | 2 | `ESP_SDR_STREAM_C5_TX_STEP`, `ESP_SDR_STREAM_C6_TX_STEP` |
| recording time | 10 s | `ESP_SDR_STREAM_CAPTURE_S` |

Another chip pair is another entry in the pytest's `CHIPS` and the gains, and another set of ids in
`testcase.yaml`.

#### Checked failure

The diagnostic-bus scenario was checked to fail on the bug it guards. Serving the USB FIFO once per
8 KiB ring block instead of every 2 KiB failed `c6_to_c5` at 250 kS/s with 1.55 M of 2.5 M
samples, 758 index jumps and 761 receiver overflows, while the other three streams passed.

#### gapcheck.py by hand

`gapcheck.py` also runs by hand on any recording:

```
esdr_serial.py <port> rx --out x.npy
gapcheck.py x.npy --rate 250000
```

`--selftest` checks the detector itself.

### lo_tuning

#### Setup and analysis

`tests/regression/lo_tuning` builds `tests/bench/rfprobe` from its own directory for both boards, as
`ieee802154_link` does `tests/bench/wpan`, and drives its `probe` shell:

| Command | Board | What it does |
|---|---|---|
| `probe f` | both | tunes and prints `esp_sdr_set_freq()`'s return code |
| `probe tone on`/`off` | S3 | loops a tone (loop transmit, gapless) |
| `probe rx 8192 0` | C6 | dumps 8192 samples at 80 MS/s as base64 |

- The pytest does the analysis: a Welch average of eight 1024-point FFTs, each bin compared with
  the median of the bins within 1 MHz, so the C6's uneven noise floor does not count as a tone.
- It reports the strongest tone and the level at the expected offset.
- Every filter is open: receive and transmit low-pass code 0.
- The C6 receives at fixed gain index 40 on its U.FL port, and the S3 transmits at its weakest
  step: on this desk the tones arrive 35 to 51 dB above the floor without clipping.
- Another RF path (an attenuator, antennas) may need other `RX_GAIN` and `TX_STEP` in
  `pytest/test_lo_tuning.py`.
- Before any other check the scenario measures the link at 2412 MHz, a Wi-Fi channel tuned the
  vendor's way, and stops with a "no usable link" message if the tone is missing there.

#### Pass rule

- A tone sent at TX LO + 3 MHz must show up at (TX LO - RX LO) + 3 MHz.
- It must stand at least 20 dB above the local floor and be the strongest one in the capture,
  within 150 kHz (the two crystals plus an FFT bin).
- Equal LOs alone would miss two PLLs that both land on the same wrong frequency. So each
  frequency is also checked with the boards 10 MHz apart, both ways round (the cross pairs).
- The sweeps of `tools/rfprobe.py` ([rfprobe](../../../tests/bench/rfprobe/README.rst)) pass a pair by the
  same rule.

#### Checks

- 1900 to 2610 MHz, in the divider band (PLL at 6/5) and directly tuned. Together with the pairs
  around 2210 MHz they keep the PLL between 2210 and 2651 MHz, the envelope upstream esp-sdr
  qualified on all chips.
- The switch at 2209/2210 MHz: divider on one board, direct tuning on the other.
- A 2000 MHz transmission is absent at 2400 MHz + 3 MHz, where it went out before the transmit
  path selected the divider.
- With the transmitter silent, nothing at the offset (the detector itself).
- `-ERANGE` on both boards at 1000, 1700, 3000 and 5000 MHz.
- No `-ERANGE` means the PLL locks. The S3's window edges are found by tuning MHz by MHz, from
  1880 MHz down and from 2610 MHz up, and must exist.
- At the last 3 MHz inside each end, wherever both boards tune without `-ERANGE` (the C6 8 MHz
  further in, or 16 if it reports `-ERANGE` itself), the tone must arrive. At least 2 of the 3 per
  end must tune.
- `-ERANGE` itself is conservative (`esp_sdr.h`) and is not checked for being reported too often.

The VCO window and the lock limits these checks rest on are in
[Tuning](../../radio/tuning.md#vco-window-and--erange).
