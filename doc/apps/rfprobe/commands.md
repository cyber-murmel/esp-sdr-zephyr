# Shell command details

<!-- nav-start -->
Previous: [Shell benches](benches.md) · Up: [rfprobe reference](index.md) · Next: [tx_tone](../../../samples/tx_tone/README.rst)
<!-- nav-end -->

Part of the reference of [rfprobe](../../../tests/bench/rfprobe/README.rst). Read it for the arguments, limits and side effects of the `probe` commands that the README's tables only name.

## Tuning, filters and gain

- `probe f <MHz>`: tunes through the library's plan and prints the return of `esp_sdr_set_freq()`. A return of -34 is -ERANGE: the VCO left its window.
- `probe raw <PLL MHz> [kHz]`: programs the PLL directly and stops retuning around captures and transmissions. The LO divider stays as the last `probe f` left it (on below 2210 MHz: LO = PLL / 1.2).
- `probe cbw <0..2>`: 0 is 20 MHz and 2 is 40 MHz, applied by retuning. The analog filters open to about +-18 MHz.

## Tone, captures and registers

- `probe tone on <Hz> [amp] [rate 0|1]`: on the S3, loops a tone at the LO + Hz on the DAC at 80 or 40 MS/s, gapless, until `probe tone off`. The radio is held meanwhile.
- `probe rx [n] [rate 0..6]`: one capture, printed as base64 lines (`d ...`) of the raw little-endian words, then `end`. The rates by chip: S3 0, 1 and 6; C6 0 only (80 MS/s); C5 and S31 0 to 5 (80 to 4 MS/s).

## Transmit (ESP32-C5, ESP32-S31)

- `probe tx replay <Hz> [amp] [rate 0|1|2] [passes] [n] [power] [extra] [scale]`: a whole-cycle tone played by the DAC reader at 80 or 40 MS/s (on the S31 also 20). Passes 0 loops until `probe tx stop`. Otherwise it prints the cycles the passes took and holds the radio for `probe tx rearm`.
- `probe tx dc <rate> <Hz> [ms] [amp] [interp] [power]`: the paced TX DC path fed from a tone table on the chip. It reports the rate kept and the lateness. The table takes about a second to build before the tone starts.
- `probe tx carrier <i> <q> [rx]`: a constant TX DC value until `probe tx stop`. The rx bits turn receive parts back on: 1 power, 2 clock, 4 pbus work mode.
- `probe tx gap <reg|0> <ms> [chain] [iram]`: the longest gaps between cycle-counter reads in a loop storing to reg (0: none). The loop runs with the transmit chain on (chain 1), from IRAM (iram 1) or from flash. It shows where a paced loop's stalls come from.

## Waterfall painting

`probe tx paint run <row ms> [amp] [rate 0|1|2] [n] [scale] [gap ms]` plays the image until `probe tx stop`:

- It plays a row at a time, the bottom row first (a waterfall scrolling down shows it upright).
- Every set pixel is a tone, with column j at (j - w / 2) x rate / n: 125 kHz for n 320 at 40 MS/s, 3125 Hz for n 12800.
- The transmitter stays off for gap ms after each pass.

<!-- nav-start -->
Previous: [Shell benches](benches.md) · Up: [rfprobe reference](index.md) · Next: [tx_tone](../../../samples/tx_tone/README.rst)
<!-- nav-end -->
