# ESP32-C6 gapless 80 MS/s

<!-- nav-start -->
Previous: [ESP32-S3 ring](rings-s3.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-S31 dump-engine ring](rings-s31-dump.md)
<!-- nav-end -->

The C6 receives the whole 80 MHz band gapless, but its CPU is too slow to keep every sample, so it keeps short bursts. This page explains the ring, the burst gate and what limits a burst. It is one ring of [Gapless receive](rings.md).

## Status

| Property | Value |
|---|---|
| Mode | `ESDR_MODE_GAPLESS` (`CONFIG_ESP_SDR_GAPLESS`) |
| Rate | 80 MS/s, or 40 MS/s at half rate |
| CPU | 160 MHz rv32imac, no SIMD, no FPU |
| Cycles per sample | 2 at 80 MS/s |
| Origin | upstream's ring and h0m3us3r's eSpDR |

How to build and start it is in [osmosdr serial](../../apps/osmosdr/doc/serial.rst).

## How it works

At 80 MS/s the C6 has 2 cycles a sample and cannot touch every sample, so nothing on it can channelize the stream. The IQ estimator's windows are its only view of the band, and they see power, not frequency.

### Units, markers and the PHY-only image

- The dump engine runs as a ring that never stops while the CPU switches it between SRAM blocks 1 and 2 every 12288 samples (154 us).
- Marker words in the next block prove that each unit starts where the last one ended.
- The ring takes two blocks, so the image must fit block 0: the radio comes up without the Wi-Fi driver ([Radio without the Wi-Fi driver](chain.md#radio-without-the-wi-fi-driver)).
- The other modes (paced receive and transmit, triggered snapshots, snapshots) stay in the image.
- The run keeps the PHY in its 20 MHz mode with the widest low-pass, unless the host set a bandwidth ([Filters](../radio/filters.md)).
- `lib/esp_sdr/src/esp_sdr_gapless.c` runs with interrupts off. Everything on its path must be in IRAM (paced code, `esp_sdr_place.h`).

### Burst gating by the IQ estimator

- The IQ estimator's 10 us windows over the full band decide what is kept: windows past a threshold over the quiet baseline, with one before and one after.
- A unit is readable for about one unit only. Kept windows are copied raw into staging at once, while their block can still be read.
- They are packed to int8 later, with a shift from the window's power and DC (the DC left in and reported).
- The packed segments go into `ESDR_BLK_SEG` blocks (`esdr_seg.h`) and out over SDIO.
- Every segment keeps its index on the run's axis (80 MS/s, 40 with `ESDR_GAPLESS_F_HALF`), across the runs a request or a ring error restarts.

### Staging and whole bursts

The ring uses the lower 64 KiB of SRAM blocks 1 and 2. Their upper halves are two more staging stores, and the staging ring sits in block 3. A kept window goes to block 3 first, else to the upper half of its own unit's block, which the engine has just left.

- Canary words guard both ends of each half. A half is in service only after both blocks came back intact.
- A job in a half is packed only while the engine writes the other block.
- Admission counts only the staging a window can reach (block 3 and the smaller half), so what is admitted is never abandoned for want of room.
- A burst starts only with an eighth of that free; else it is refused.
- One cut for want of room drops its rest until a quiet window: one piece per transmission instead of scraps.
- A band that never rests starts anew after as many samples as that staging holds, once an eighth is free again.

:::{dropdown} Staging sizes
With the staging ring in block 3 the stores hold 176 KiB at the default 48 KiB ring (45056 samples, 563 us), and 192 KiB with a 64 KiB ring. The staging ring of 48 KiB covers 154 us at 80 MS/s.
:::

:::{dropdown} Why not chase the engine
Reading a block while the engine writes it, as upstream's C3 port does, is impossible on the C6. The CPU reads stale data from a block the engine owns: 0.7 % of the words matched, 55 % were its own marker words (M, [log](../dev/ring-measurements.md#c6-staging-2026-10-27)). Further levers, from a survey of the code and not built: a faster copy on the C6, its GDMA, or the dump engine's four-slot mode.
:::

## Configure

Two servos keep 5 to 10 % headroom (`ESDR_REQ_SET_GAPLESS`). The threshold rises and falls so that what is kept fills the link's budget short of it. With automatic gain, the receive gain steps so that the loudest windows' peaks stay short of full scale.

| Option | Default | Effect |
|---|---|---|
| `CONFIG_ESP_SDR_GAPLESS_THR_LINK_PCT` | 95 % | how full the link may get |
| `CONFIG_ESP_SDR_GAPLESS_THR_LOST_PCT` | 5 % | the share of kept samples the CPU may lose in a period before the threshold rises 2 dB |
| `CONFIG_ESP_SDR_GAPLESS_STAGE_KB` | 48 KiB | the staging ring (154 us at 80 MS/s) |

A share of 5 % kept more samples than a share of none (one lost sample raises the threshold) in four 20 s surveys each. That was 37.4 M against 21.3 M at 80 MS/s, and 46.1 M against 42.0 M at 40 MS/s (M, [log](../dev/ring-measurements.md#c6-threshold-servo-2026-11-04)). The link still carried only 34 % and 42 % of its budget (M, same log).

### Half rate

With `ESDR_GAPLESS_F_HALF` the dump engine runs at 40 MS/s. The pcap host tool sets it with `--survey-rate 40` (`PCAP_MODE_F_HALF`). Every index, count and window of the run is then on the 40 MS/s axis.

- A unit lasts 307 us, so the CPU has twice the time to copy a sample.
- A unit's cap is twice the samples, each twice as long, so a burst stays whole some three times as long as at 80 MS/s.
- Records got some three times longer, with a median of 70 us against 28 (M, [log](../dev/ring-measurements.md#c6-badge-survey-2026-10-26)).

The engine drops every other sample without a filter: a sender at +25 MHz showed at -15 MHz at its full level. So the run sets the low-pass to 31 MHz ([Filters](../radio/filters.md)).

- +-15 MHz stays flat; 28 MHz and narrower settings cut into +-15 MHz too.
- What lies beyond 20 MHz out folds in: a few dB down near 20 MHz, 15 to 25 dB down from 25 MHz on.
- The survey's bin at +-20 MHz, where both edges land, is left out.

### Width sorting

The C6 can replace wide signals by short records in place of their samples. That is described in [Burst gating and detection](../modem/burst-gating.md#width-sorting-on-the-c6).

## What limits a burst

The link never limited: it carried 1.4 to 4.2 MB/s of its 11 (M, [log](../dev/ring-measurements.md#c6-badge-survey-2026-10-26)). The C6's own work did. A unit of 154 us keeps only what the CPU can copy before its block is reused, about 4000 samples (the per-unit cap).

- So a burst arrives whole up to some 50 us, and 100 us when it straddles a switch (M, same log).
- The survey's records were at most 91 to 104 us long, their median 26 to 32 us (M, same log).
- The staging ring did not limit a single burst. It was then 64 KiB, which is 205 us at 80 MS/s, as built then. The default is now 48 KiB (M, same log).
- Only short packets arrived whole: a Bluetooth LE packet of up to some 25 bytes on air, no 802.15.4 frame (an ACK lasts 352 us).
- In the office, with Wi-Fi, the survey decoded no Bluetooth LE packet at all; its bursts were nearly all shorter than 64 us (M, same log).

## Pitfalls

- **Problem.** A flash cache miss of thousands of cycles on the ring's path.
- **Symptom.** Switches came late.
- **Fix.** Place everything on the path in IRAM (paced code, `esp_sdr_place.h`).
- **Check.** No separate check exists; the 120 s run under Results ended without an error.

## Results

- The ring ran 120 s, 9.6 G samples, without an error on the badge (M, [log](../dev/ring-measurements.md#c6-badge-survey-2026-10-26)).
- The CPU packs some 1000 samples a unit while kept windows come in, which is about the link's 11 MB/s (M, same log).
- The CPU's costs per sample, in cycles and measured twice, are in the log (M, same log).
- Copying a kept sample takes about 3.6 cycles on the badge and 2.5 in an undated run.
- Packing takes about 20 on the badge and 9 to 13 in the undated run.
- The two runs differ. The log gives the setup of only the badge's.

## Further reading

- **Go deeper:** [Burst gating and detection](../modem/burst-gating.md): the gate and width sorting.
- **Evidence:** [Ring measurements](../dev/ring-measurements.md): the badge surveys and servo runs.

<!-- nav-start -->
Previous: [ESP32-S3 ring](rings-s3.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-S31 dump-engine ring](rings-s31-dump.md)
<!-- nav-end -->
