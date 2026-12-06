# lora internals

<!-- nav-start -->
Previous: [lora](../../apps/lora/README.rst) · Up: [Apps](index.md) · Next: [usb_bulk_iq](../../samples/usb_bulk_iq/README.rst)
<!-- nav-end -->

The mechanisms and measurements behind the [lora](../../apps/lora/README.rst) app: boards and build options, the capture path, memory use, the dump frame, the live receiver, the packet error rate tool and the SX1280's air interface quirks. Addresses, dates and bench setups stand here, not in the README.

## Boards and build options

Two boards, one source: the T3-S3 (`t3_s3_sx1280pa/esp32s3/procpu`) has the SX1280 (shell
`slora sx ...`) and can also record; a XIAO ESP32S3 (`xiao_esp32s3/esp32s3/procpu`, 8 MB octal
PSRAM, U.FL antenna port) has no SX1280 and is the receiver of the bench (RF switch load port 5
behind 30 dB, the T3-S3's SX1280 on DUT port 6). An ESP32-S3-DevKitC N16R8
(`esp32s3_devkitc/esp32s3/procpu`) builds the same receiver. The SX1280 code sits under
`DT_HAS_ALIAS(lora0)`; the ring, the capture and the dump build on any ESP32-S3. The DevKitC
takes `boards/esp32s3_devkitc_procpu.overlay` (PSRAM size) and `.conf` (octal PSRAM, 6 MiB
capture buffer, 4 MS/s `s16` by default); the XIAO takes the same `.conf` settings in
`boards/xiao_esp32s3_procpu.conf` (its board devicetree already sizes the PSRAM). The CDC shell devicetree is
`socs/esp32s3_procpu.overlay` for every S3 board. A ring run that ends at its radio window
(`ESP_SDR_RING_WINDOW`, return 0) or is refused (`-EBUSY`) ends the capture with
`-ECANCELED` or `-EBUSY` and a message; neither is retried.

The S3 transmits only with `CONFIG_APP_LORA_TX` (DevKitC, see [S3 transmit](#s3-transmit)); the T3-S3 keeps `CONFIG_ESP_SDR_TX` off and nothing there calls a transmit function. The SX1280 sends only when a shell command says so, at the power fixed by
`CONFIG_APP_SX_POWER_DBM` (default -18 dBm, no shell argument sets it; the board's devicetree
clamps to 3 dBm, the external PA's rated input).

The shell is a CDC-ACM port on the USB OTG port (`ESP-SDR LoRa`), with MCUboot and DFU as the other S3 apps. Zephyr's own `lora` shell is left out: its tx-power argument would set the drive.

## Shell details

What the shortened cells of the README's shell table leave out:

- `slora sx ext <implicit> <len> <crc> <iq> <sync>`: implicit header (0 or 1) and its payload length, CRC (0 or 1), inverted I/Q (0 or 1), the 16 bit sync word (default 0x1424).
- `slora tune <MHz> [gain|auto]`: the gain index defaults to `CONFIG_APP_RX_GAIN` and is clamped to the table. The LO sits 4 MHz below the center (the ring's fs/4 mix).
- `slora level`: 16 bursts of 16380 raw samples at 16 MS/s: mean (DC removed) and peak power in dBFS (0 dBFS is a full scale complex tone), max `|I|`, `|Q|` of the 10 bit samples, `clip=1` at 511 or more. Wideband: the whole front end, not just the channel.
- `slora cap <ms> [send <hex>]`: with `send`, the SX1280 sends `CONFIG_APP_CAP_TX_DELAY_MS` (5 ms) after the first sample, from CPU 0 while the ring runs on CPU 1.
- `slora rx start <sf> <bw> [cr] [--fs 2|4] [--gain q8|auto] [--cfo hz] [--sync 0x12] [--inv 0|1] [--fe 0|1] [--dec 0|2]`: the live receiver, below. `slora rx stop` ends it.
- `slora cal show|run <n> <timeout_s>|set <ppb>|clear`: the crystal correction, see [Crystal correction](#crystal-correction).
- `slora trace [on|off|clear|n]`: the event trace holds 512 events in PSRAM, is off by default, and its pos restarts at 0 after a GAP.
- `slora sx <MHz> ...` has subcommands (`ext`, `send`, `sendn`, `show`) next to its own arguments. A `cap` or `level` brings the PHY up on first use (at `CONFIG_APP_RX_FREQ_MHZ`); nothing transmits at boot.
- The shell takes lines of up to 255 characters and has a 512 byte receive ring. The host tool still sends one short line at a time and checks the echo.

## Capture path

The ring runs on CPU 1 (decimation by 4 with the -fs/4 mix, every fourth pair; the sums of
four with `CONFIG_APP_RING_SUMS`), 2048 pair units, and stages its output in SRAM bank 2
(`esp_sdr_ring_stage.h`): 16240 samples, 4.06 ms at 4 MS/s, touched from IRAM only. The shell
thread, pinned to CPU 0, copies the stage into the PSRAM buffer. A hole in the stream (a restarted
ring, a lapped reader) is counted and its place noted (`gaps`, `first_gap`).

PSRAM write rate and the time 1536 KiB hold: `s16` at 4 MS/s 16 MB/s, 98 ms; `s8` at 4 MS/s and
`s16` at 2 MS/s (default) 8 MB/s, 197 ms; `s8` at 2 MS/s 4 MB/s, 393 ms.

The XIAO's 8 MB octal PSRAM records `s16` at 4 MS/s gapless (160 ms, 2026-12-04); the DevKitC's
is untested there.
Measured on the T3-S3 (PSRAM at 40 MHz, quad): `s16` at 4 MS/s (16 MB/s) loses about half of the
samples. `s16` at 2 MS/s and `s8` at 4 MS/s were gapless in the first captures, and
`lora_cap.py` defaults to 2 MS/s `s16`. Whether 80 MHz PSRAM (Kconfig `SPIRAM_SPEED_80M`)
would take 16 MB/s is not tried. The stage's 4 ms are the slack; the run reports `lapped`,
`bad` and `gaps` when the copy falls behind. Use `slora fmt s8` or `slora fmt s16 2` then.

## Memory

DevKitC: 8 MiB octal, `APP_CAP_KB` 6144 (`.ext_ram` bss ends at 0x3c640000, heap at 0x3c650000;
ext_dram_seg 6464 KB with the 256 KiB the linker keeps below it), 384 ms of `s16` at 4 MS/s.
Both builds (2026-12-04): DRAM image end 0x3fca7d50 (T3-S3) and 0x3fca7c48 (DevKitC), below
0x3fcb0000, dram0_0_seg 34 %. T3-S3: PSRAM, 2 MiB (2097152 bytes), quad. `APP_CAP_KB` 1536 KiB (1572864 bytes) as a static array
(`.ext_ram.bss`) and `ESP_SPIRAM_HEAP_SIZE` 64 KiB (the default 1 MiB would not fit next to
it; nothing allocates from it): 458752 bytes left. A build assertion keeps both under the size
less 16 KiB; `slora mem` prints the real `.ext_ram` sizes. The Kconfig range (to 7600 KiB, for the DevKitC)
is the most the budget allows.

Internal RAM (the image ends at 0x3fca7d50 on the T3-S3, 0x3fca7c48 on the DevKitC): three 64 KiB dump memory banks,
bank 2 as the stage, so the DRAM image has to end below 0x3fcb0000. In it: the 16128 byte heap
(copied from wpan, to trim after `slora mem`), shell 3072, logging 1536, main 1536, USB 2048,
DWC2 1280, CDC-ACM 1024, ISR 1024 and idle 512 per CPU, the shell's 512 and 1024 byte rings,
about 31 KiB of what is named; the ring and send thread stacks (2 x 2048) go above the banks
(`ESP_SDR_HIGH`). There is no network stack, which wpan has.

## Dump frame

Little endian, after the line `dump: bytes=<n>` and before `dump: end`:

Header (44 bytes): magic `LCAP`; version (1) and header length (44), u16 at 4 and 6; data bytes
and samples, u32 at 8 and 12; sample rate in Hz and center in kHz, u32 at 16 and 20; gain index i16
at 24 (-1 auto); format (0 `s16`, 1 `s8`) and flags (bit 0: gaps), u8 at 26 and 27; gap count
and first gap's sample index (0xffffffff: none), u32 at 28 and 32; CRC-32 (zlib) of the data and of
bytes 0 to 39, u32 at 36 and 40.

Data: I/Q pairs. `s16` is in the ring's box4 counts (full scale 8192).

## S3 transmit

`apps/lora/src/s3tx.c` (`CONFIG_APP_LORA_TX`, selects `ESP_SDR_TX`, `ESP_SDR_LORA`) feeds `lora_tx_render()` (`lib/lora/lora_tx.c`) into the gapless ring:

- Rate 5 MS/s (40 MS/s over 8, linearly interpolated by the DAC player with the PIE vector routine `esp_sdr_pie_interp8`, about 34 cycles per 8 output samples, checked at boot and shown by `slora tx dac`). LO = floor(channel MHz) - 1, IF = channel - LO in [1, 2) MHz, so the carrier leak of the LO is outside the channel; `lora_tx_init()` refuses `|IF + cfo| + BW/2 >= 0.45 fs` (BW 1625 needs the channel under 0.43 MHz above a whole MHz).
- Amplitude: `slora tx opt ... <amp>` is the peak of the DAC words (of 511, default 100 as in `samples/tx_tone`). The generator renders `amp * 64` as int16, and the DAC takes `int16 >> 6`.
- Per frame: gain step set and read back (at most `APP_LORA_TX_GAIN_MAX`, default 0), `esp_sdr_tx_start()` (LO offset 0), zeros of the prebuffer plus a chunk (`ESP_SDR_TX_DAC_PREBUF_MS`, 1 ms on the DevKitC: the player waits for it), the frame, 1 ms of zeros, wait until the ring is empty plus 3 ms, `esp_sdr_tx_stop()`, receiver LO and gain restored (`rx_set`).
- The renderer runs in the shell's thread at priority 6 (the DAC's fillers are 5, the leader on CPU 1), so no stack in the full internal RAM. It keeps at most `TX_QUEUE_MAX_SAMPLES` queued (11776 of the 16384 on the DevKitC: the ring less the DAC's staged blocks and a chunk). Frames of up to `APP_LORA_TX_PRERENDER_KB` (256 KiB, 65536 samples, 13 ms) are rendered before the radio comes on. `slora tx bench` prints the renderer's cycles per sample against the 48 cycle budget of one CPU.
- `late` is the DAC's under-runs and restarts at the end of the frame's last write (the zeros after it are not counted); `drop` the input samples it dropped, late fills included.
- The channel, and the image of the LO (2 LO - channel), must lie inside 2400 to 2483.5 MHz, so the lowest channels (below about 2403 MHz) are refused.
- Memory: the generator state (5.2 kB), a 512 sample chunk and the pre-rendered frame are in the PSRAM, the DAC's input ring is 16384 samples (64 KiB) in SRAM bank 0 (`ESP_SDR_TX_DAC_RING_BANK0`), the bank the receive ring reserves, so a TX stream is refused with -EBUSY while the receive ring runs. The ring in the PSRAM was too slow: a block's read cost about 120k cycles at 40 MHz octal. Image sizes without and with TX (bytes): DevKitC dram0 128976 to 138896, iram0 83576 to 85148, flash 285636 to 353732, ext_dram 6400 KB to 6983 KB. The XIAO keeps TX off: the DAC's stacks and staging buffer (about 7 KiB) would need the internal RAM its receiver fills (`APP_LORA_RX_DRAM_KB` 10 would drop to 2). The T3-S3 does not get TX either.

### On-air check

`lora_cap.py txper` (and `tests/host/test_lora_txper.py`, gated on the ports) drives the DevKitC's soft TX and the T3-S3's SX1280 in receive (`slora sx rx`) through the RF switch (load 5). The SX1280 needs inverted I/Q (`--sx-iq 1`, the default) against the S3's `--tx-inv 0`.

Result on 2026-12-09, gain step 0, 2475 MHz, 50 frames of 16 bytes each, no CFO compensation (PER, mean SNR in dB, RSSI about -44 dBm everywhere):

| SF | BW 203 | BW 406 | BW 812 | BW 1625 |
|----|--------|--------|--------|---------|
| 5  | 100 %  | 100 %  | 100 %  | 100 %   |
| 6  | 100 %  | 100 %  | 100 %  | 100 %   |
| 7  | 100 % (CRC) | 0 %, 13.8 | 0 %, 13.8 | 0 %, 12.7 |
| 9  | 100 % (CRC) | 0 %, 12.5 | 0 %, 11.4 | 0 %, 10.3 |
| 11 | 100 %  | 0 %, 8.6 | 0 %, 8.9 | 0 %, 7.6 |
| 12 | 100 %  | 0 %, 6.5 | 0 %, 6.0 | 0 %, 5.1 |

BW 203 fails on the carrier offset of the S3: with `--cfo -53500` (`+53500` receives nothing) BW 203 receives 20 of 20 at SF7, 9, 11 and 12 (SNR 13.5, 10.6, 7.2, 5.3). The SNR falling with SF is therefore not the offset. SF5 and SF6 failed at every bandwidth until the two extra symbols after the SFD were sent as value 1, the value the SX1280 itself sends. With that fix, SF5 and SF6 at 203, 812 and 1625 kHz receive 20 of 20 each, at gain step 0 with `--cfo -53500` on 2475 MHz. The SNR is 9.3 at SF5 and 10.4 to 11.1 at SF6.

## Crystal correction

The S3's crystal error shifts the whole carrier: the DevKitC's transmit (53.5 kHz off at 2475 MHz) needed `slora tx opt ... -53500` and the XIAO's receiver a prior of -17000. The library already corrects it in ppb: `esp_sdr_tune()` asks the PLL for f / (1 + ppb) (`lib/esp_sdr/src/esp_sdr.c`) on every `esp_sdr_set_freq()`, including the start of each TX ring stream, so receive and transmit move alike. The ppb in force comes from, in this order:

1. The stored calibration (settings key `esp_sdr/cal`, applied by `esp_sdr_init()`), if there is one.
2. The board's starting value `CONFIG_ESP_SDR_FREQ_CORR_DEFAULT_PPB` (`apps/lora/boards/<board>.conf`): 21300 on the DevKitC (`txcal`, below), 6900 on the XIAO (17 kHz low at 2450 MHz, its sign not yet checked on air). Both are measured against the bench T3-S3's SX1280. The T3-S3 has none (0): its 52.7 ppm is beyond `ESP_SDR_FREQ_CORR_MAX_PPB` (50000), so it keeps `--cfo-ppm` and the default 0.
3. 0 (the option's default, so the other apps are unchanged).

With a correction in force `--cfo -53500` is no longer needed; `slora tx opt` `cfo_hz` and `slora rx start --cfo` stay as per run overrides in both directions, both default to 0.

Storage: `apps/lora/calstore.conf` and `calstore.overlay` (DevKitC and XIAO) put the settings on ZMS in the storage partition (192 KiB at 0x3b0000, present in the MCUboot layout of all three boards; the T3-S3 does not store). Not the FAT file of `lib/app_common/calstore.conf`: its flash disk keeps a 4 KiB cache in the DRAM image, which left the XIAO's image 4888 bytes over the start of the ring banks.

`slora cal`:

- `show`: `cal: applied_ppb=<n> source=stored|board default|none|set by hand this boot, not stored`, the source being what is applied ("applied at radio start" is added while `esp_sdr_init()` has not run, the radio coming up on first use), and the stored record (ppb, spread, carrier, estimates).
- `run <n 3..64> <timeout_s>`: with `slora rx start` running on the channel of one transmitter, it collects the carrier offset (`cfo_hz`) of `n` frames with a good CRC, prints `n`, mean, sd, min and max, stops the receiver, applies the new correction and stores it. Restart the receiver afterwards. It changes nothing when fewer than `n` frames arrive in time, when the standard deviation exceeds 1000 ppb of the LO (2.4 kHz at 2.45 GHz: frames of one transmitter agree to a few bins; more means two transmitters, decodes on noise or a crystal still warming up) or when the result is beyond +-50000 ppb.
- `set <ppb>`: apply and store by hand; `clear`: delete the record and go back to the board's value. Both refuse while the receiver runs (a ring run holds the radio).

With `CONFIG_ESP_SDR_CALSTORE` on, `-ENOTSUP` from the store means ZMS refused the storage partition (it holds foreign data, such as an old FAT volume), and `cal` reports `store failed`. Recovery: erase the partition (192 KiB at 0x3b0000) and reset, the next store formats it as ZMS:

```
esptool --chip esp32s3 erase-region 0x3b0000 0x30000
```
`run` takes the PLL's whole-kHz rounding into account: `esp_sdr_get_lo_residual_hz()` is the LO's offset above the frequency asked for, so the frames' offset (transmitter minus LO) is too low by that much and the residual is added to the mean before the update (printed as `residual_hz`). Without it, repeated runs would not converge to the same value.

The sign (`apps/lora/src/cal.c`): the PLL runs e ppb high, so the LO sits at f (1 + e - ppb) and a ppb equal to e puts it on f. The receiver reports a frame's carrier offset as transmitter minus LO, so with `old` in force the mean is -f (e - old), and `new = old - mean * 1e9 / f_lo` (f_lo is the LO, 4 MHz below the center). A transmitter 17 kHz below the LO at 2450 MHz gives +6939 ppb. The SX1280 is the reference (the three boards' values against it differ: 21600, 6900 and 52.7 ppm, so part of every measured error is its own crystal). The arithmetic is in `apps/lora/src/cal_math.c` with `tests/unit/lora_cal`.

The DevKitC has no soft receiver, so the host calibrates its transmit: `lora_cap.py txcal` (ports as for `txper`, gain 0, cfo 0) sends `--n` frames (10 to 256, default 30), takes the SX1280's frequency error of each good frame (the `SXFEI seq=<idx> hz=<n>` line of `slora sx rx`, read after the frame with the chip in standby), reads `slora cal show` and `residual_hz` of `slora tx show` (the TX LO's PLL residual, LO minus asked, whole kHz, latched when the last frame had played out, before the stop, `none` before the first frame: the RX LO's retune after the frame does not touch it) and prints the mean, spread and `new_ppb = old + (FEI_SIGN * mean - residual_hz) * 1e9 / f`. The 1 MHz DAC IF is clocked from the same crystal, so about if_hz*e (~21 Hz, ~9 ppb) folds into the stored ppb as a constant. FEI_SIGN is -1: a carrier below the SX1280's gives a positive FEI. Bench 2026-12-09 (DevKitC at 2475 MHz, SF7/BW203, gain 0, `--sx-iq 1`): applied 21600 ppb gave a mean FEI of +292 Hz (sd 26, n=30), applied 26600 ppb (carrier about 12.4 kHz lower) gave +13232 Hz (sd 23); with -1 the two runs give 21482 and 21254 ppb, the 560 Hz difference being the whole-kHz PLL residual that was not yet removed. At the board default 21600 SF7/BW203 decodes 20/20 without `--cfo`. The sign is established for `--sx-iq 1` only: with `--sx-iq 0`, `--store` needs `--fei-sign` given. Only with `--store` it sends `slora cal set` and needs a `cal: saved` line and reads `slora cal show` back, which must say `source=stored` and the value (any `cal:` error line fails it); `slora cal set` replaces any temperature model (points=0). It refuses with fewer than 10 good frames or a spread over 1000 ppb. `test_board_txcal` (gated like `test_board_txper`, never stores) checks the direction: the mean FEI at `--cfo 5000` (the sign-test option, `--store` needs 0) must sit `FEI_SIGN * 5000` Hz from the one at `--cfo 0`, within 1 kHz. On air with b69a510: the sign test passed (+587 Hz, then -4702 Hz), `--store` stored 21322 ppb (the printed residual +372 Hz was the RX LO's, not the TX LO's), a rerun gave 21342 (RX LO residual -314 Hz), and SF7 and SF12 at BW203 decoded 20/20 without `--cfo`. With cc23cad (TX LO residual, DevKitC just reflashed): `--store` ran at 21322 ppb (mean FEI +1177 Hz, residual -250 Hz) and stored 20947 ppb, then runs at 20947 ppb (residual -178 Hz) 1 to 3 min apart gave a mean FEI of +63, +485 and +624 Hz (20993, 20823, 20767 ppb). The drift, up to about 170 ppb a minute, is far above the spread within a run (about 12 ppb), so one store after a reset is good to a few hundred ppb. Open: a longer drift study (from a cold start, `txcal` without `--store` every minute for 30 min or more, and against temperature) to tell the S3's drift from the SX1280's and pick when to store.

## Live receive

The XIAO build (`CONFIG_APP_LORA_RX=y` in `boards/xiao_esp32s3_procpu.conf`, which selects
`ESP_SDR_LORA`) runs the portable receiver `lib/lora` (`include/esp_sdr/lora_phy.h`) on the
ring's output, as `lib/ieee802154` runs its PHY: the ring on CPU 1 fills the stage, one PHY thread
pinned to CPU 0 reads the stage in place and calls `lora_phy_feed()` in blocks of 1024 samples,
frames go to a `k_msgq` of `CONFIG_APP_LORA_FRAMES` (128, in PSRAM; a full queue drops its
oldest, `q_drop`) that `slora frames` empties. `lib/lora` is compiled `-O3` (its
`sources.cmake`). A `cap` or `level` is refused while the receiver runs.

```console
slora tune 2450 8
slora rx start 7 812 --fs 2
rx: running sf=7 bw_hz=812500 fs=2000000 gain_q8=2987 auto=1 rms_in_x10=1031 mem=19534 in=int cfo=0 sync=0x12 inv=1
slora frames
RX n=0 len=16 crc=1 sf=7 cr=1 cfo=-12 snr=11.8 data=00000203...
slora stats
slora rx stop
```

Defaults are the bench's: `--fs 4` (2 halves the stage's rate and the cycles; BW 1625 needs 4),
`--gain auto`, `--cfo` `CONFIG_APP_LORA_CFO_HZ` (0: the crystal correction, below, takes out the offset the XIAO needed -17000 for), `--sync 0x12` (the byte of the SX1280's 0x1424, `lora_cap.py`'s default), `--inv 1`
(`iq_inverted`: the SX1280's standard I/Q falls in the S3's baseband), a DC remover of 2^14 samples.
`--fe 1` (default with SMP) runs the front end (15 to 25 cycles a sample) in the ring loop's idle polls on CPU 1
(`esp_sdr_ring_set_idle()`) into a 1024 sample SPSC ring (`lora_phy_fe_*`; an epoch counter keeps a reset from
mixing old and new samples) that the receiver on CPU 0 pumps; `--fe 0`: in the receiver's thread. `--dec 2` (default when BW/2 + max(50 kHz, abs(CFO prior) + 25 kHz) <= 0.2156 of `--fs`: BW 1625 at 4 with a prior up to 25 kHz; an explicit `--dec 2` that does not fit is an error) puts a 23 tap halfband filter and every second sample in front of the front end (`fe_decim`: the NCO, ring, resampler and positions run at fs/2; 34 dB against the fold, 0.35 dB ripple), `--dec 0` without. The coding rate argument is accepted and ignored: the explicit header carries it. `auto` measures
the rms per component over the first 40 ms of stream (DC taken out) and sets the digital gain with
`lora_phy_gain_for(rms_in x 5.6, 3000)` (15 dB of headroom for a frame over the noise, capped at
`CONFIG_APP_LORA_GAIN_MAX_X` = 30x); a number is the Q8 gain (256 is 1.0).

`slora bench <sf> <bw> [--fs 2|4] [--dec 0|2] [--frame]` (`CONFIG_APP_LORA_BENCH`, needs the receiver stopped)
feeds synthetic noise (or one frame) through the receiver with the CCOUNT profiling hooks of
`lib/lora` (`CONFIG_ESP_SDR_LORA_PROF`) and prints `bench:` lines: cycles per input sample in total
and by part (front end, window, FFT, peak search, rest), the share of real time and the budget (60 cycles
per sample at 4 MS/s, 120 at 2 MS/s), and windows per symbol by state (1 in DETECT). `front_parts`
splits the front end into the conditioning (`fe`: DC, gain, carrier offset, I/Q) and the resampler
(`rs`). `slora pietest` runs the vector kernels of `lib/lora/lora_pie.S` against their C
models (`lib/lora/lora_pie_model.c`, which the host build runs too) and prints PASS or FAIL (all
diffs 0) and the cycles of each.

The S3 build runs the hot loops on the vector unit (PIE; `CONFIG_ESP_SDR_LORA_PIE_FFT` for the FFT,
`CONFIG_ESP_SDR_LORA_PIE_KERN` for the kernels, `CONFIG_ESP_SDR_LORA_IRAM` puts the hot code in IRAM): the front
end on blocks of 8 samples, the resampler, the window's interpolator and dechirp, the history copy of `--fe 1`, the
power sum and the strongest bin of the peak search; input and chip ring are planar. The host build (and
`tests/unit/lora_phy`) runs bit exact C models of the kernels; interrupts are off while vector registers are live.

`slora stats` prints `stats:` lines of `key=value`: `frames ok crc_fail bad_header bad_sync
too_long overrun` (the receiver's own counters, kept over stream restarts), `q_drop`, `gaps lost
lapped` (holes in the ring's output and the samples they cost, times the stage was lapped), the
ring's `ring_runs ring_abandoned ring_lost_pairs`, the last frame's `cfo` (Hz) and `snr` (dB),
`rms_in` (LSB, at start), `cyc_per_sample_x100` and `rt_pct_x10` (the CCOUNT cycles of the
`lora_phy_feed()` calls per input sample, and those cycles at the input rate as a share of the
CPU's 240 MHz; a higher-priority thread or interrupt inside a call counts too).

From SF9 the thread calls `lora_phy_ingest()` and `lora_phy_work()` (one window a call) in the order
`lora_phy_slack()` allows, so the frame start's 25 windows do not stall the input; between the chunks of a window (128
chips) `lora_phy_set_yield()`'s hook drains the stage too, while the slack covers a block. Real time is not
guaranteed: when the PHY falls behind, the 16240 sample stage (4 ms at 4 MS/s) is lapped. The receiver counts it
(`gaps`, `lost`, `lapped`), restarts its stream with `lora_phy_reset()`, sleeps 1 ms and carries on; the thread
runs one step above the shell: the shell runs while the PHY waits for samples, every lap sleeps 1 ms.

Memory: `lora_phy_mem_size()` (13 to 90 KiB for SF5 to SF9, 160 at SF10, 470 at SF11, 885 at SF12) plus
`struct lora_phy` (7.5 KiB, always in DRAM). The internal pool is `CONFIG_APP_LORA_RX_INT_KB` (25 KiB, in the high
SRAM above the bank: the DRAM image may not reach the ring banks). The pool is split in six regions placed in the order
of `slora place` (default h history, t taps, f FFT buffer, w twiddles, c cold tables, r ring): the first ones that fit
go internal, the rest to the PSRAM pool (`in=` letters in the `rx:` line; `CONFIG_APP_LORA_RX_PSRAM_KB`, 1024
KiB). On the XIAO a second internal pool (`CONFIG_APP_LORA_RX_DRAM_KB`, 10 KiB freed by a 4 KiB heap) comes before the
PSRAM, and 64 byte data cache lines speed the PSRAM streams. BW 1625 at 4 MS/s needs both CPUs (warning with
`--fe 0`).

## Packet error rate

`tools/lora_cap.py per` measures the packet error rate with the T3-S3 as sender (settings read back, power guard, as `cap`):

```console
tools/lora_cap.py --tx-port /dev/ttyACM_T3 --rx-port /dev/ttyACM_XIAO --switch /dev/ttyACM_C5 \
    per --sf 7 --bw 812 --n 50 --len 16
tools/lora_cap.py --tx-port ... --rx-port ... --switch ... per --matrix --csv per.csv
```

Per configuration it tunes the receiver to `--freq` (2450 MHz, `--gain` 8), arms `slora rx start`, has the
SX1280 send `--n` frames (at most 128) with `slora sx sendn` (payload: a big endian sequence number, then a
counting fill; `--hex` sends that fixed payload n times instead), `--gap` ms apart (50), reads `slora frames`
and `slora stats` and prints one row: SF, BW, fs, sent, ok (CRC good and the payload one that was sent, each
sequence once), CRC fail, PER, mean CFO and SNR of the ok frames, cycles per sample and percent of real time.
`--matrix` runs SF5, 7, 9 and 12 at 203, 406, 812 and 1625 kHz plus SF6 and SF11 at 812 (`tmp/lora/matrix3.sh`'s
list) at 2 MS/s up to BW 812 and 4 above, and writes `lora_per_<date>.csv` (the columns above plus
`bad_header bad_sync overrun gaps lapped q_drop gain_q8`). A configuration takes `--n` times its airtime plus the
gap: SF12 at 203 kHz is about 47 s for 50 frames.

## Host tool

`tools/lora_cap.py` (pyserial) drives the shell without resetting the board and sends one short line at a time,
checking each echo. Whatever transmits first reads `slora show` back and aborts on any difference or on a power
above `--max-power`.

```console
tools/lora_cap.py level --tune 2425
tools/lora_cap.py cap --sx 2425 812 7 1 --hex 0102030405 --ms 60 --out run1 --decode
tools/lora_cap.py decode run1.json --cfo-ppm 52.7
```

Two boards, the T3-S3 sending and the DevKitC recording (`--switch` is the C5 coordinator's
MicroPython REPL, opened with DTR and RTS low; it selects `rfswitch.select(dut="lora", load=5)`
and reads the path back, expecting (6, 5)):

```console
tools/lora_cap.py --tx-port /dev/ttyACM_T3 --rx-port /dev/ttyACM_DEVKIT --switch /dev/ttyACM_C5 \
    cap --sx 2475 812 7 1 --hex 0102030405 --ms 100 --out run2 --decode
```

The receiver is armed for `--ms`, the SX1280 sends `--tx-delay` ms (30) later, then the report
and dump come from the receiver.

It writes `run1.cs16` and `run1.json`; `--decode` calls `lora_ref.py`. Host tests:
`tests/host/test_lora_cap.py` and `tests/host/test_lora_ref.py`.

## Quirks of the SX1280 air interface

Measured (M) on 38 recordings of this board (T3-S3, -18 dBm, 2475 MHz, 2026-11-24): SF 5 to 12,
bandwidth 203 to 1625 kHz, coding rate 4/5 and 4/8, 16 byte payload 0x30 to 0x3f, explicit
header, CRC on, sync word 0x12, preamble 12.

- **I/Q sense.** The SX1280 setting `iq=0` ("standard", register 0x40) sends *falling* chirps in
  the S3's baseband, which `lora_ref.py` calls `iq_inverted=True`. `iq=1` ("inverted")
  sends rising ones, which is standard LoRa (`iq_inverted=False`). `lora_cap.py` passes
  `iq_inverted = not iq` and keeps the fallback that tries both senses.
- **SF5 and SF6.** The first interleaver block is at full rate (SF words, not SF-2), and two
  extra symbols sit between the 2.25 symbol SFD and the payload (12 of 12 recordings decode with
  exactly that, 0 of 12 with any other combination). Both are upchirps of value 1 in all 12
  recordings. The modulator sends that, the demodulator skips them, and the time on air counts
  them (`Quirks.sf56_sfd_gap`, default 2). The SX1280 does not receive frames whose two extra
  symbols are 0. It fills the unused nibbles of the last interleaver block with values that are
  not 0 (SF5: A, 3, 8, D; SF6: 3). The modulator sends 0 there, and the SX1280 receives that.
- **Carrier offset.** The S3 sees the SX1280 about 52.7 ppm low at every frequency from 2405 to
  2480 MHz (about -130 kHz at 2475 MHz; which chip is off is not known). The receiver reaches
  only +-BW/4. The default path (no option) decodes 21 of 38 recordings; the 17 that fail are
  BW 203 and 406 kHz (and SF10 at 406). `--cfo-ppm 52.7` (or `--cfo -130400`) gives 38 of 38,
  and so does `--cfo-search 150000`, which needs no prior knowledge: it tries offsets spaced
  BW/4 around 0 until a frame decodes with header and CRC, and is slower. `--cfo-ppm` defaults
  to 0, so nothing is assumed about a link unless asked. False alarms: every hypothesis (7 at
  BW 203 kHz, 3 from 406 kHz up) and every I/Q sense is another draw for a false header; 40 noise
  captures each for SF7 and SF9 at BW 203 and SF7 at BW 812 gave 0 (a small sample, not a rate).
- **Not covered** by these recordings: implicit header, CRC off, other sync words, long
  interleaving, and SF10 to 12 at narrow bandwidth (SF12 only at BW 1625 kHz, with gaps in
  that recording).

<!-- nav-start -->
Previous: [lora](../../apps/lora/README.rst) · Up: [Apps](index.md) · Next: [usb_bulk_iq](../../samples/usb_bulk_iq/README.rst)
<!-- nav-end -->
