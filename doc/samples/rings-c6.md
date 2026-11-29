# ESP32-C6 gapless 80 MS/s

<!-- nav-start -->
Previous: [ESP32-S3 ring](rings-s3.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-S31 dump-engine ring](rings-s31-dump.md)
<!-- nav-end -->

This page is one of the rings of [Gapless receive](rings.md); the others are [ESP32-S3 ring](rings-s3.md), [ESP32-S31 dump-engine ring](rings-s31-dump.md), [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md) and [ESP32-S31 diagnostic-bus ring](rings-s31-diag.md).

`ESDR_MODE_GAPLESS` (`include/esp_sdr/esp_sdr_gapless.h`, `CONFIG_ESP_SDR_GAPLESS`, after
upstream's ring and h0m3us3r's eSpDR) receives the whole 80 MHz gapless. How to build and
start it is in [osmosdr_serial](../../apps/osmosdr_serial/README.rst).

The C6's CPU is a 160 MHz rv32imac (no SIMD, no FPU). At 80 MS/s it has 2 cycles a sample and
cannot touch every sample, so nothing on it can channelize the stream. The IQ estimator's windows
are its only view of the band, and they see power, not frequency.

## Units, markers and the PHY-only image

- The dump engine runs as a ring that never stops while the CPU switches it between SRAM blocks 1
  and 2 every 12288 samples (154 us).
- Marker words in the next block prove that each unit starts where the last one ended.
- The ring takes two blocks, so the image must fit block 0: the radio comes up without the Wi-Fi
  driver ([Radio without the Wi-Fi driver](index.md#radio-without-the-wi-fi-driver)).
- The other modes (paced receive and transmit, triggered snapshots, snapshots) stay in the image.
- The run keeps the PHY in its 20 MHz mode with the widest low-pass, unless the host set a
  bandwidth ([Filters](../radio/filters.md)).
- `lib/esp_sdr/src/esp_sdr_gapless.c` runs with interrupts off. Everything on its path must be in
  IRAM (paced code, `esp_sdr_place.h`), since a flash cache miss of thousands of cycles made
  switches late.

## Burst gating by the IQ estimator

- The IQ estimator's 10 us windows over the full band decide what is kept: windows past a threshold
  over the quiet baseline, with one before and one after.
- A unit is readable for about one unit only, so kept windows are copied raw into staging at once,
  while their block can still be read.
- They are packed to int8 later, with a shift from the window's power and DC (the DC left in and
  reported), into `ESDR_BLK_SEG` blocks of segments (`esdr_seg.h`), and sent over SDIO.
- Every segment keeps its index on the run's axis (80 MS/s, 40 with `ESDR_GAPLESS_F_HALF`), across
  the runs a request or a ring error restarts.

The CPU's costs for this were measured twice; the sources give the setup of only one:

| Activity | Undated measurement | WHY2025 badge, 2026-10-26, from the P4's MicroPython |
|---|---|---|
| Copying a kept sample into staging | 2.5 cycles | about 3.6 cycles |
| Packing to int8 | 9 to 13 cycles a sample | about 20, with its slice overheads |
| Window readings with their decisions | 300 to 450 cycles | estimator windows 18 % of the CPU |
| Markers into the next block | 2000 cycles a unit | 9 % of the CPU |

## What limits a burst

Measured on the badge on 2026-10-26, from the P4's MicroPython:

- The link never limited: 1.4 to 4.2 MB/s of its 11 at thresholds from 1.25 to 5 times the
  baseline.
- The C6's own work did. A unit (154 us) keeps only what the CPU can copy before its block is
  reused, about 4000 samples (the per-unit cap).
- So a burst arrives whole up to some 50 us, 100 us when it straddles a switch. The survey's
  records were at most 91 to 104 us long, their median 26 to 32 us.
- The staging ring (64 KiB of raw words, 205 us at 80 MS/s, as built then) did not limit a single
  burst. Today `CONFIG_ESP_SDR_GAPLESS_STAGE_KB` defaults to 48 KiB (154 us).
- So only short packets arrived whole: a Bluetooth LE packet of up to some 25 bytes on air, no
  802.15.4 frame (an ACK lasts 352 us).
- In the office, with Wi-Fi, the survey decoded no Bluetooth LE packet at all; its bursts were
  nearly all shorter than 64 us.

## Staging and whole bursts

On 2026-10-27 the question was how to raise the maximum burst length.

### Spare staging

- The ring uses the lower 64 KiB of SRAM blocks 1 and 2. Their upper halves are two more staging
  stores: with the staging ring in block 3 that is 176 KiB in all at the default 48 KiB ring
  (45056 samples, 563 us), 192 KiB with a 64 KiB ring.
- Canary words guard both ends of each half; a half is in service only after both blocks came back
  intact.
- A kept window goes to block 3 first, else to the upper half of its own unit's block, which the
  engine has just left.
- A job there is packed only while the engine writes the other block.

### Whole bursts or nothing

- Admission counts only the staging a window can reach (block 3 and the smaller half), so what is
  admitted is never abandoned for want of room.
- A burst starts only with an eighth of that free; else it is refused.
- One cut for want of room drops its rest until a quiet window: one piece per transmission instead
  of scraps.
- A band that never rests starts anew after as many samples as that staging holds, once an eighth
  is free again.

### Chasing the engine

- Reading a block while the engine writes it, as upstream's C3 port does, is impossible on the C6.
- The CPU reads stale data from a block the engine owns: 0.7 % of the words matched, 55 % were its
  own marker words.
- Further levers, from a survey of the code and not built: a faster copy on the C6, its GDMA, or
  the dump engine's four-slot mode.

## Threshold and gain servos

- Two servos keep 5 to 10 % headroom (`ESDR_REQ_SET_GAPLESS`).
- The threshold rises and falls so that what is kept fills the link's budget short of it.
- With automatic gain, the receive gain steps so that the loudest windows' peaks stay short of full
  scale.

### Kconfig limits

The threshold servo's limits are Kconfig options (2026-11-04):

- `CONFIG_ESP_SDR_GAPLESS_THR_LINK_PCT`: how full the link may get (95 %).
- `CONFIG_ESP_SDR_GAPLESS_THR_LOST_PCT`: the share of the kept samples the CPU may lose in a period
  before the threshold rises 2 dB (5 %).
- That share used to be none: a single lost sample raised the threshold, so the CPU's limit held it
  long before the link's.

At 5 % against none, four 20 s surveys each, taking turns:

| | Samples kept | Abandoned | Bluetooth LE packets |
|---|---|---|---|
| 80 MS/s, none | 21.3 M | 0.98 % | 0 |
| 80 MS/s, 5 % | 37.4 M | 1.11 % | 0 |
| 40 MS/s, none | 42.0 M | 0.14 % | 237 (185 to 285) |
| 40 MS/s, 5 % | 46.1 M | 0.17 % | 289 (254 to 319) |

The link still carries only 34 % and 42 % of its budget: it does not limit, and the 95 % is never
reached.

## Half rate

- With `ESDR_GAPLESS_F_HALF` (`PCAP_MODE_F_HALF`, the pcap host tool's `--survey-rate 40`) the dump
  engine runs at 40 MS/s, by its rate bit (DUMP_CTRL bit 15).
- A unit then lasts 307 us, the CPU has twice the time to copy a sample, and every index, count and
  window of the run is on the 40 MS/s axis.
- A unit's cap is twice the samples, each twice as long, so a burst stays whole some three times as
  long as at 80 MS/s. Records got some three times longer (median 70 us against 28).

The engine drops every other sample without a filter: a sender at +25 MHz showed at -15 MHz at its
full level. So the run sets the low-pass to 31 MHz ([Filters](../radio/filters.md)):

- +-15 MHz stays flat; 28 MHz and narrower settings cut into +-15 MHz too.
- What lies beyond 20 MHz out folds in: a few dB down near 20 MHz, 15 to 25 dB down from 25 MHz on.
- The survey's bin at +-20 MHz, where both edges land, is left out.

## Width sorting

The C6 can replace wide signals by short records in place of their samples. That is described in
[Burst gating and detection](../modem/burst-gating.md#width-sorting-on-the-c6).

## Measured

- On the badge the ring ran 120 s (9.6 G samples) without an error.
- The CPU packs some 1000 samples a unit while kept windows come in, about the link's 11 MB/s.

<!-- nav-start -->
Previous: [ESP32-S3 ring](rings-s3.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-S31 dump-engine ring](rings-s31-dump.md)
<!-- nav-end -->
