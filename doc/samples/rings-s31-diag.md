# ESP32-S31 diagnostic-bus ring

<!-- nav-start -->
Previous: [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md) · Up: [Gapless receive](rings.md) · Next: [Transmit](transmit.md)
<!-- nav-end -->

The S31 streams gapless through the modem's diagnostic bus, at up to 80 MS/s. This page shows how it works, which pads to use and how it guards against a bad sampling phase. It is one ring of [Gapless receive](rings.md).

## Status

| Property | Value |
|---|---|
| Library call | `esp_sdr_diag16_*()` (`esp_sdr_diag16.h`, `CONFIG_ESP_SDR_DIAG16`) |
| Source | the diagnostic bus: the top 8 of the 10 bits of each I/Q value |
| Path | 16 pads into PARLIO, then an AXI GDMA ring in TCM |
| Rates | 40, 20, 10 and 5 MS/s; 80 MS/s with `cfg.wide4` |
| Wide mode | `CONFIG_ESP_SDR_DIAG16_WIDE4`, 4 bits each of I/Q |

Lower rates are every n-th sample, so 10 and 5 MS/s alias under a 13 MHz floor of the low-pass ([Filters](../radio/filters.md)).

## How it works

The modem's diagnostic bus carries the top 8 of the 10 bits of each I/Q value. They loop through 16 pads into PARLIO and into an AXI GDMA ring in TCM.

### Into USB blocks

- The ring's nodes leave a 16-byte hole for a block header, with snapshot 16.
- A frame ends mid-ring: its length field holds 65535 bytes, less than the ring, and nothing is lost there.
- In [osmosdr](../../apps/osmosdr/doc/s31.rst) the nodes are blocks of the wire format with the header left out.
- The app writes the header into the hole in front of the samples and copies eight blocks at a time into the memory USB reads.

### Pads

The pads are GPIO 20 to 25, 36 to 40, 42 to 44, 47 and 48. Upstream's GPIO 33 and 34 instead of 47 and 48 are USB-Serial-JTAG's, so that port would go away while streaming. Do not use 35, 45, 46 or 49: lines on them come out mixed with others, so Q's rms reaches 2.5 times I's whatever the phase.

## Configure

| Option | Effect |
|---|---|
| `CONFIG_ESP_SDR_DIAG16` | the ring at 40, 20, 10 and 5 MS/s |
| `CONFIG_ESP_SDR_DIAG16_WIDE4` | the 80 MS/s 4+4 bit mode (`cfg.wide4`) |
| `CONFIG_ESP_SDR_DIAG16_RING_BURST` | `esp_sdr_diag16_ring_burst()`, off by default, for tests and bring-up |
| `cfg.phase_required` | makes a failed phase check return `-EIO` |

## The 80 MS/s mode

`cfg.wide4` streams one byte a sample at 80 MB/s: I[lsb+3:lsb] in the high nibble and Q[lsb+3:lsb] in the low one. PARLIO's 16 data lines at 40 MHz take each bit twice, through two stages of the GPIO input synchroniser, so memory holds the stream in time order. The pads' drive stays at 0, because stronger lines couple into the receiver.

- The synchroniser has two clock edges, and after each boot exactly one of them is clean.
- A start tries them with dump engine snapshots. 3 clean windows make an edge, and 2 with a wrong sample unmake it.
- No clean edge fails the start with `-EIO`, and a caller tries again. The wrong edge shows 900 to 1200 wrong samples of 2048 in each window it matches in at all.
- The start then checks the run once against a snapshot, before the consumer sees a byte (`stats.mode.verified`). The half duplex layout has no group for it, so `verified` is false there.
- There is no phase search and no DC servo in this mode (`dc_correct` is `-EINVAL`).
- A real transmit run with the chain on was not tried, so what the chain does to the edge is not measured.

`esp_sdr_diag16_ring_burst()` takes a snapshot beside the running ring. It takes group 1 from every other user for about 15 us.
Do not use it in an app whose receive mode keeps stacks or frames a MAC reads there, unless the app holds them still.

:::{dropdown} Why a start can be refused
In 24 boots at 80 MS/s, 22 were clean and 2 not, both half duplex with one core (M, [log](../dev/ring-measurements.md#s31-diag16-wide4-mode-2026-11-30)). Such boots are 6 of some 90 in all, in both half duplex variants and the bank one. A refused start is `-EIO` and the next one can succeed. Why this happens, and whether the board's temperature or the pads' wiring has a part, is open. The log holds the windows, timings and counters.
:::

## Pitfalls

### Sampling phase

Upstream does not handle this problem.

#### Problem

PARLIO's clock comes from 160 MHz and the bus runs at 80 MHz. About one start in two therefore samples the bus on its edge, at every rate and on either clock edge.

#### Symptom

- Some lines take the next sample's bit, Q's bits 5 and 3 above all.
- Under signal Q's rms reaches 2.5 to 12 times I's, and a value crossing zero comes out around +-34 and +-42.
- Restarting the divider nearly always lands on the same phase. One period of the divider plus one comes 6.25 ns late, half a bus period, which moves it about every other time.

#### Fix

`esp_sdr_diag16_run()` looks for the fault itself, first with the receiver off and then with it on.

- With the receiver off, the ADC gives its noise alone, under a step rms, whatever is on the air.
- Only Q's zero crossings show the fault, about 85 % of them.
- At LO 2403 the DC is near zero. There 8160 pairs on a wrong phase show 1235 to 3289 values of 32 and up, and the right phase shows none, at every gain tried.
- The DC depends on the LO, though (-2.0 on I and +0.85 on Q at 2437), and a look with Q on one side of zero proves nothing.
- So it then looks with the receiver on, at gains where Q crosses, in moments with nothing on the air: a Wi-Fi frame hides the wrong values.
- 16 crossings with at most 2 large values decide. I's crossings do not count.

#### Check

Over 15 LOs from 2300 to 2800 MHz the check took 5 of 16 starts. 4 passed; one ended in `stats.phase_bad` and passed on osmosdr's restart (M, [log](../dev/ring-measurements.md#s31-diag16-sampling-phase-check)). On its own, as it was at first, the look on air gave up on 3 starts in 24 on a busy channel (M, same log).

### The VIEWE board

- **Problem.** GPIO 41 is not bonded. The library's default pads are the RS485 transceiver, the touch controller and the ADC keys here. With GPIO 47 and 48 (the amplifier's enable, the codec's MCLK) Q's top two bits come out late, 1.6 % of them wrong, and no clean phase was found.
- **Symptom.** A bad Q on the default pads.
- **Fix.** Use GPIO 2 to 17, the panel's data lines. They are clean: `esp_sdr_diag16_api` 11 of 11, 20 MS/s over USB gapless, which leaves the panel dark (M, [log](../dev/ring-measurements.md#s31-viewe-board-pads)).
- **Check.** `esp_sdr_diag16_api` passes.

### The ring or the panel

- **Problem.** Every run resets the whole AXI GDMA group. That takes the panel's channel off the LCD, leaves the ring's pads undriven and, on these pads, drives the panel's data lines.
- **Symptom.** The panel gets no pixels until a reboot.
- **Fix.** `esp_sdr_diag16.c` refuses to build with the panel driver. Use the [dump ring](rings-s31-dump.md) there.
- **Check.** The build fails with the panel driver on.

Lines 12 to 15 of the ring would also leave on `LCD_DATA_OUT_PAD_OUT0..3`, the panel's blue bits. This was not tried.

## Results

- 60 s at each of 40, 20, 10 and 5 MS/s: no skips, no gaps, 0 ppm against the system timer (M, [log](../dev/ring-measurements.md#s31-diag16-sampling-phase-check)).
- At 80 MS/s over 15 boots every run was 3 s at 80 MB/s with 0 to 2 ppm/100 against the timer, no gap, no skip (M, [log](../dev/ring-measurements.md#s31-diag16-wide4-mode-2026-11-30)).
- 1837 snapshots in a 3 s run left the ring as it was in every layout (M, same log).

## Further reading

- **Go deeper:** [ESP32-S31 dump-engine ring](rings-s31-dump.md): the ring without the bus.
- **Evidence:** [Ring measurements](../dev/ring-measurements.md): the phase check and 4+4 bit runs.
- **Look up:** [Filters](../radio/filters.md): the low-pass floors.

<!-- nav-start -->
Previous: [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md) · Up: [Gapless receive](rings.md) · Next: [Transmit](transmit.md)
<!-- nav-end -->
