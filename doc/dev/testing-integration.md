# Testing: integration tests

<!-- nav-start -->
Previous: [Testing: host tests](testing-host.md) · Up: [Testing](testing.md) · Next: [Testing: regression tests](testing-regression.md)
<!-- nav-end -->

This page lists the integration suites, which run under twister on a board, and what each checks. Read it when you change code a suite covers or add a suite. It belongs to [Testing](testing.md).

## Integration tests

### Suites

| Suite | Boards | Checks | On the air |
|---|---|---|---|
| `esp_sdr_rx_api` | S3, C6, C5, S31 | the receive API's contract: error codes, bounds, one real capture per supported rate | none: needs no antenna, peer or host tool, never transmits |
| `esp_sdr_diag16_api` | S31 | the gapless ring: rates, sampling phase, stops, a sink too slow for the DMA; at 80 MS/s (4+4 bit) the start-up test of the synchroniser edge, the run against a snapshot of the dump engine at its start and beside it, a refused start (no clean edge) and what it reports, the edge across a transmit run without RF (half duplex), a slab a consumer holds, the other core busy; the retries of the suite are counted and capped (a board with no clean edge for a while fails there) | none, as above |
| `esp_sdr_dumpring_api` | S31 | the ring through the dump engine alone, below | none, as above |
| `esp_sdr_diag_api` | C5 | the gapless diagnostic-bus ring: argument contract, a 10 s run's byte rate and integrity, every step of the decimation ladder, stop and restart | none, as above |
| `esp_sdr_replay_api` | C5, S31 | the loop transmit of the dump engine, below | plays all-zero words, so only the LO leaks out: keep the board on its coax link |
| `esp_sdr_tx_paced_api` | S31 | the CPU-paced transmit, below | transmits a tone at an eighth of full scale |
| `esp_sdr_chancap_api` | S3 | channelized + burst gating, below | receives whatever is on the air |
| `display_transpose` | WHY2025 badge | the turned panel, below | |
| `esdr_fpga` | MCH2022 badge | the FPGA with a bitstream from `gateware/`: loaded at boot, the SPI link, the panel behind it, the DSP chain on a tone | |

`display_transpose` checks:

- every write transposed into the framebuffer, read back pixel for pixel over sizes and positions
  (blocks 32 n + 1 rows high among them);
- both by the PPA (`integration.display.transpose`) and by the CPU (`.cpu`);
- blocks of earlier frames kept through the double buffering;
- a full screen's time in LVGL's bands: 9.3 against 26 ms.

### Ids

Each test has one id per board:

| Id | Board and variant |
|---|---|
| `integration.esp_sdr.rx_api.c6`, `.c5`, `.s3`, `.s31` | one per chip |
| `integration.esp_sdr.diag_api.c5` | the C5's 4-bit ring |
| `integration.esp_sdr.diag16_api.s31`, `.s31.zerocopy`, `.s31.hdx`, `.s31.smp`, `.s31.hdx.smp` | the S31's 16-lane ring: the bank layout, with slabs handed to a consumer, the half duplex layout, and both cores in the bank and the half duplex layout |
| `integration.esp_sdr.dumpring_api.s31`, `.s31.smp` | the S31's ring without the bus, single core and both cores |
| `integration.esp_sdr.replay_api.c5`, `.s31` | the loop transmit of the dump engine |
| `integration.esp_sdr.tx_paced_api.s31`, `.s31.smp_word`, `.s31.smp` | the S31's CPU-paced transmit: one core, SMP with the per-word path, SMP with the block path (the other core computes the words) |

### Deploying per board

`s3pty.py` in the commands below is the workspace's console bridge, not part of this repository.

#### ESP32-C5 and ESP32-C6

The C5 and the C6 both have a USB-Serial-JTAG console and are deployed the same way:

```
west twister -p waveshare_esp32c5_zero/esp32c5/hpcore -T esp-sdr-zephyr/tests/integration/esp_sdr_diag_api \
    --device-testing --flash-before \
    --device-serial-pty "python3 .claude/skills/esp32s3-console/s3pty.py <by-id port>" \
    --west-flash="--esp-device=<by-id port>" --outdir <dir> --runtime-artifact-cleanup pass
```

- The C6 is flashed directly with twister's device testing.
- Opening the C6's USB-Serial-JTAG port resets the chip, and the suite finishes before a plain
  `--device-serial` attach after the flash would see it.
- So open the console after the flash, so the reset reruns the suite (`--flash-before`), or use a
  `--device-serial-pty` script that resets the chip once it is attached.

#### ESP32-S3

- The board normally runs an app that owns the USB OTG port, so esptool cannot reset it into the
  ROM bootloader.
- The S3 variant therefore builds with sysbuild and MCUboot and has its own CDC-ACM shell and DFU.
- Deploy it with `west dfu -d <build dir> -s <usb serial>` and read its CDC-ACM console.
- The suite sleeps 10 s after boot so the host can enumerate the port first: CDC-ACM does not
  loop transmit output printed before a reader attaches.
- `esp_sdr_chancap_api` is deployed by hand the same way.

#### ESP32-S31 and VIEWE

`esp_sdr_rx_api`, `esp_sdr_diag16_api`, `esp_sdr_dumpring_api`, `esp_sdr_tx_paced_api` and
`esp_sdr_replay_api` run over the board's UART bridge, whose RTS resets it:

```console
west twister -p esp32s31_function_coreboard/esp32s31/hpcore -T esp-sdr-zephyr/tests/integration/esp_sdr_diag16_api \
  --device-testing --flash-before --device-serial-pty "python3 .claude/skills/esp32s3-console/s3pty.py <UART>" \
  --west-flash=--esp-device=<UART> --runtime-artifact-cleanup pass -j 1
```

- `esp_sdr_diag16_api` wants the 16 pads of the ring
  ([Gapless receive](../samples/rings-s31-diag.md#pads)) free on J2.
- The VIEWE board (`ues31s043h800v480c_u/esp32s31/hpcore`, its CH340 as `<UART>`) runs both the
  same way; its ring uses the panel's data lines.

#### MCH2022

- `integration.esdr_fpga` embeds a bitstream, built with
  `python3 -m esdr_fpga.build top --out <dir>` in `gateware/`
  ([MCH2022 badge](../apps/mch2022.md#building-and-loading)).
- The ESP32's console is the RP2040's first interface, whose DTR/RTS reset is unreliable after
  esptool's download reset.
- `tests/integration/esdr_fpga/mch2022_pty.py` boots the app through the RP2040's USB
  reset instead.
- The suite takes about 1.3 s after boot.

```
west twister -p mch2022/esp32/procpu -T esp-sdr-zephyr/tests/integration/esdr_fpga \
    --device-testing --flash-before \
    --device-serial-pty "python3 esp-sdr-zephyr/tests/integration/esdr_fpga/mch2022_pty.py <if00 port>" \
    --west-flash="--esp-device=<if00 port>" \
    -x=CONFIG_ESDR_FPGA_IMAGE=\"<dir>/top/top.bin\" --outdir <dir> --runtime-artifact-cleanup pass
```

### Run times and checks

#### esp_sdr_dumpring_api

It checks the S31's ring through the dump engine alone:

- the argument contract;
- a second's words against its time, with every unit's ends checked;
- the turns' cost;
- a capture refused from inside a run;
- the receiver afterwards.

The `.smp` variant also checks what a busy thread on the other core keeps.

#### esp_sdr_diag_api

It runs about 25 s and drives 8 pads as outputs, toggling at up to 40 MHz: nothing may be wired to
the C5's GPIO 0, 1, 3, 4, 5, 7, 10 and 23. Its checks are the ring's contract, not a signal:

- every byte of 40 MB/s arrives for the time of the run, to 2 %;
- no block is skipped, and the interrupt never falls behind;
- the byte count follows the system timer: a byte lost per ring wrap would be -17 ppm, and the
  bound is 5 ppm;
- the consumer's cost stays under the 6 cycles per byte the CPU has at 240 MHz;
- the receiver's noise reaches the pads (the ring is not a constant);
- each step of the decimation ladder (250 to 15.625 kS/s) has the right rate, a gapless index and
  the right count.

#### esp_sdr_replay_api

On the C5 and the S31 it checks:

- the argument contract;
- the pass time at each rate;
- the repeat count;
- restarts;
- receive afterwards.

On the S31 it also checks:

- its group left as it was;
- the CPU and timers running while it plays;
- captures and the carrier refused meanwhile.

It runs about 10 s and times the engine against the CPU cycle counter.

- A pass of n words takes n x 3 cycles at 80 MS/s and n x 6 at 40 MS/s (240 MHz CPU), plus a
  start of under 400 cycles.
- So do 255 passes in a row, which shows the passes follow back to back.
- Pointing the 40 MS/s bit at bit 15 instead of 17 fails the two 40 MS/s cases (146363 cycles for
  96000).
- On the S31 it takes under a second: 4, 8 and 16 cycles a word (320 MHz CPU), the group's 32768
  words at 20 MS/s too.
- The S31 has three cases of its own that each let the engine play while they look (20 to
  150 ms).

#### esp_sdr_tx_paced_api

It checks the S31's CPU-paced transmit:

- the argument contract;
- the vendor tone and the stream excluding each other;
- one second at 250 kS/s x4 with interrupts locked, at the exact rate with no late write;
- every interpolation factor;
- missing input counted;
- the TX DC register as it was;
- the receive floor afterwards.

With the block path (`.s31.smp`, `CONFIG_ESP_SDR_PACED_TX_BLOCK`) it also checks:

- 250 kS/s x8, 500 kS/s x4, 400 kS/s x4 and 125 kS/s x8 with no late write and no starved block,
  and a ladder up to 3.2 MHz of writes that is printed only;
- a second start refused (`-EBUSY`) and three start and stop rounds;
- a callback that blocks past the sync's 1 s (`-ETIMEDOUT`, the idle word played, a second sync
  succeeding, a clean stream afterwards);
- the caller on CPU 1 with the fill on CPU 0 (also in `.s31.smp_word`).

It runs about 2 s (about 12 s with the block path).

- Its stream, input callback and polling loop are all in IRAM. So placed, every rate keeps its
  sample count to one and no write comes a whole period late; the worst lateness is about 27
  cycles.
- The receive check takes the third lowest of nine captures before and after, within 3 dB: a
  Wi-Fi frame can cover three captures in a row.

#### esp_sdr_chancap_api

It checks the S3's channelized + burst-gated capture:

- the start contract;
- the LO plan;
- the channelizer's timing on synthetic data;
- a bench with the vector kernels checked bit for bit against the C reference;
- short live runs.

The other pages of this set: [Testing: unit tests](testing-unit.md), [Testing: host tests](testing-host.md), [Testing: regression tests](testing-regression.md), [Testing: bench apps](testing-bench.md) and [Testing: smoke tests, CI and other tools](testing-ci.md).

<!-- nav-start -->
Previous: [Testing: host tests](testing-host.md) · Up: [Testing](testing.md) · Next: [Testing: regression tests](testing-regression.md)
<!-- nav-end -->
