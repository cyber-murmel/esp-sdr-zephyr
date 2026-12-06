### The DSP chain

Per frame:

1. The window (Q15, from `esp_sdr_window()`) and a halving.
2. A radix-2 FFT that halves every stage.
3. `L = 256 log2 |X|^2` plus 512 per halving plus an offset that puts a full-scale tone at 0 dB.
4. The average `s += F(L - s)`, from a table that makes it the linear exponential average of
   `esdr.psd()`.
5. Every few frames, the columns (the max of their bins, with a start bin and step for zoom),
   scaled into a waterfall line and the trace's rows.

`model.py` is the reference, bit for bit.

#### Throughput on the badge

Measured (M) on the badge (N = 512, 30 MHz):

| | |
|---|---|
| frames per second | about 1860 (950 kS/s) |
| a full-scale tone at +fs/8 | column 200 of 320, 0.1 dB |
| radio snapshots of 16380 at 40 MS/s, WORD32 | 73 per second: capture 0.43 ms, send 13.3 ms |
| the same, IQ10P / IQ8 | 102 / 127 per second (packing 1.1 / 0.8 ms) |

- With interrupt-driven SPI (`CONFIG_SPI_ESP32_INTERRUPT`, which the driver implies) the CPU is
  free while a frame goes out.
- The FFT, not the link, limits the throughput.

### The renderer

- Two regions, a waterfall and a spectrum trace, each placed in screen pixels.
- Every pixel is a palette index: 248 colours for the waterfall, the rest for the trace and center
  line.
- The renderer writes with the host's MADCTL minus MV, so a write runs along a native panel row.
- It does one memory write per row, so the host gets the bus between any two rows when it has
  bytes queued or holds the bus (DBI flag HOLD, set by the panel controller from CASET/PASET
  against the bytes written).
- A full 320x240 screen takes about 10.5 ms; on the TE edge (88 per second on this panel) that is
  44 renders per second.

### Sample formats

`gateware/tools/bfp_eval.py` compares formats on real snapshots (`fpga dump`): eight snapshots at 16, 40
and 80 MS/s, spectra at N = 512 against the lossless 10 bits, worst case (M): <!-- term-ok -->

| Format | Bits per pair | Floor shift | Worst error, top 40 dB | Weak tone's margin lost |
|---|---|---|---|---|
| IQ10P | 20 | 0 | 0 | 0 |
| BFP8 (16 pairs share an exponent) | 16.5 | 0.28 dB | 0.41 dB | 0.1 dB |
| IQ8 | 16 | 0.73 dB | 1.20 dB | 0.1 dB |
| BFP6 | 12.5 | 3.0 dB | 3.7 dB | 1.5 dB |
| BFP4 | 8.5 | 13.1 dB | 10.8 dB | 8.8 dB |
| NVFP4 (E2M1, E4M3 scale per 16) | 9 | 13.1 dB | 10.7 dB | 8.7 dB |
| 4-bit | 8 | 17.0 dB | 16.7 dB | 7.5 dB |

Only BFP8 stays within 0.5 dB of the 10 bits, for 17 % fewer bytes. With the FFT as the limit
([Throughput on the badge](#throughput-on-the-badge)) that buys nothing, so the gateware has IQ10P
and IQ8 and no block formats.

### Fitting the UP5K

- The gateware fills 4982 of 5280 logic cells (M, build report) (all 4 SPRAMs, 18 of 30 block RAMs, 3 of 8
  multipliers) at 32 MHz.
- To fit, the FFT stops at 512 points (the screen has 320 columns), and it halves every stage
  instead of keeping a block exponent.
- The trace has no fill or grid.
- The test source (a tone generator) is gone: the ESP32 makes test samples.
- The UART probe line is a build variant (`debug`).
- New features need cells found first: `synth_ice40 -noflatten` with yosys `stat` shows them per
  module.

#### The LED

- The LED fades on the UP5K's hard PWM (`SB_LEDDA_IP`), which the driver sets up over one register
  at boot.
- Colour and brightness come from `CONFIG_ESDR_FPGA_LED_RED`, `_GREEN` and `_BLUE`.
- They stay out of the bitstream on purpose: this close to full, new constants alone moved the
  clock from 32.1 to 28.75 MHz, which fails, and the seed moves it as far (29.2 to 32.25 MHz).

### Building and loading

```sh
nix-shell shell.nix
cd gateware
python3 -m esdr_fpga.build top --out <dir>     # bitstream <dir>/top/top.bin, utilisation, fmax
python3 -m pytest tests                       # simulations against model.py
python3 -m esdr_fpga.regs > ../include/esp_sdr/esdr_fpga_regs.h
```

#### Loading the bitstream

- `CONFIG_ESDR_FPGA_IMAGE` embeds a bitstream; the driver loads it at boot (38 ms).
- Zephyr's `lattice,ice40-fpga` driver configures the FPGA at 25 MHz, the configuration port's
  limit in the data sheet; frames run at 40 MHz.
- The image goes over SPI3 with SS low.
- The board holds the FPGA in reset until a load (`creset-hold`).
- CRESET (the RP2040's register 5, bit 0) and CDONE go through a GPIO driver on the RP2040. When
  CRESET moves and CDONE is read is in
  [I2C registers and the FPGA reset](#i2c-registers-and-the-fpga-reset).

#### fpga_demo

`samples/fpga_demo` has shell commands for:

- the link (`fpga test`);
- graphics from software (`fpga gfx`);
- the DSP on samples made on the ESP32 (`fpga dsp`);
- built with `-DEXTRA_CONF_FILE=radio.conf`, the badge's radio (`fpga radio`, `fpga dump`).

#### Integration test

`tests/integration/esdr_fpga` checks loading, the link, the panel and the DSP on the badge, with the
bitstream from `ESDR_FPGA_IMAGE`. How it is deployed is in [Testing](../../dev/testing.md).

## Links to the host

[osmosdr serial](../../../apps/osmosdr/doc/serial.rst)'s blocks reach the RP2040's interface 6 in
two ways: framed on the ESP32's UART, or through the FPGA on the fast line. The port strings and
options of the host tools are in the app's README; [Host transports](../../samples/transports.md)
compares the serial links of all boards.

### The framed link

`apps/osmosdr (serial variant)`'s plain transport on the UART sends blocks of 4096 bytes whatever they hold,
has no checksum and resynchronises on a magic number. On the badge's UART, without flow control
wires, `esp_sdr/esdr_link.h` replaces it. A frame says what it is and how many came before it, and
a lost byte costs that frame, not the stream.

#### Frames

- Type, flags, sequence number, payload, CRC-32, the whole COBS encoded and ended by a zero.
- Requests and replies carry `esdr_proto.h`'s frames as they are, so the handlers did not change.
- A block goes by its length.

#### Who speaks what

- The firmware listens for both at all times. <!-- term-ok -->
- A host that says hello gets frames. A plain host opens with thousands of zeros, and 64 empty
  frames in a row go back to the plain transport.
- Nothing needs to be told or configured, and a plain host still works on either RP2040 firmware. <!-- term-ok -->
- The plan had the ESP32 ask the RP2040's registers. This way also works on any bridge, and follows
  the host rather than the firmware. <!-- term-ok -->

#### Credit

- The host grants wire bytes (16 KiB at hello, more as it reads), and the ESP32 sends a block only
  with credit for it.
- So a host that stops reading stops the sender, instead of the RP2040's 16 KiB ring overrunning.
- A new snapshot simply waits: its gap to the last is flagged, as ever.

#### Rate

- `ESDR_REQ_SET_LINK_BAUD` changes the rate, in the old rate's reply; both ends move and the host
  says hello again.
- A host that finds no answer at 2 Mbaud (its predecessor went away at 5) resets the ESP32 over USB
  and starts anew.
- On closing, a host goes back to 2 Mbaud for whoever comes next.

#### The hosts

- `FramedLink` in `apps/osmosdr/soapy/SoapyEsdr.cpp` finds the badge by itself and gives its callers
  the padded blocks they expect.
- `EsdrFramed` in `apps/osmosdr/tools/esdr_serial.py` is the other.
- Both run over libusb on interface 6.

#### UART or FPGA

- With the FPGA's link bitstream loaded, as osmosdr serial's badge image has it, blocks go through
  the FPGA ([The fast line](#the-fast-line)); else at up to 5 Mbaud on the UART.
- On the UART the limit is the ESP32's time. A snapshot takes 2 to 3 ms to capture and decimate, in
  which the UART's FIFO runs dry, and its 4 KiB take 8 ms at 5 Mbaud.
- That is some 80 snapshots a second of the 330 (2 MS/s) to 525 (125 kS/s) the library could make,
  so blocks also have a way that needs no CPU.

### The fast line

Blocks go from the ESP32 by SPI DMA into the FPGA, from there on a UART of its own to the RP2040,
which merges them onto interface 6 with what the ESP32's UART brings. The requests, replies and
text stay on that UART; the host grants credit and asks for the fast line with the same few words.

```
ESP32 --SPI3 DMA, 40 MHz--> FPGA 32 KiB FIFO --15 Mbaud--> RP2040 PIO --DMA--> 32 KiB ring --+
  |                                   ^                       |                              +--> USB
  +----- UART0 (requests, replies)    +--- ready (GPIO24) ----+  UART0 16 KiB ring ----------+
```

#### FPGA side

- `gateware/esdr_fpga/link.py` is a bitstream of its own (`link.bin`): 599 of 5280 cells, 44.87 MHz
  against the 30 asked for.
- SPI frames with opcode 0x20 (`ESDR_LINK_FPGA_OP`) go into a FIFO in one SPRAM block.
- They go out at 30 MHz / 2 = 15 Mbaud, 8N1, on pin 9.
- A low ready line on pin 6 holds it back at the next frame's end.
- Bit 1 of register CAPS says the bitstream has all this; registers count what is free, sent, lost
  and held.

#### RP2040 side

- While the line is on (`COPROC_REQ_FPGA_FASTLINK`, `uart_dma.c`), the FPGA's two UART pins change
  hands.
- GPIO25 goes to a PIO state machine at 8 times the bit rate and through DMA into a ring.
- GPIO24 is the ready line: low above 24 KiB in the ring, high again below 12 KiB.
- `bridge.c` merges the two rings at zero bytes, so that frames stay whole. A frame that does not go
  on (a boot message has no zero) gives way after 10 ms.

#### ESP32 side

- In `apps/osmosdr (serial variant)` (`CONFIG_APP_LINK_FAST`) the host's hello says it wants the line.
- The device says yes if the FPGA is loaded and has the capability. Else it stays on the UART, and
  so does a host that does not ask.
- Blocks and other frames have sequence numbers of their own, for they may overtake each other.
- The credit (32 KiB) bounds what is under way, so the FIFO cannot overflow.
- An FPGA with another bitstream on it answers no to the capability and leaves the pins to their
  UART.

## Measurements

### Link throughput

Measured (M) on the badge, the ESP32 sending and checking a counter on its UART through the firmware to the <!-- term-ok -->
host, 5 s per case (`uart_overrun` and `ring_overrun` 0 throughout; nothing lost in any case):

| rate | ESP32 to host, CDC | host to ESP32, CDC | ESP32 to host, interface 6 | host to ESP32, interface 6 |
|---|---|---|---|---|
| 2 Mbaud | 200 kB/s | 151 to 187 kB/s | 200 kB/s | 201 kB/s |
| 4 Mbaud | 400 kB/s | 152 to 188 kB/s | 400 kB/s | 400 kB/s |
| 5 Mbaud | 500 kB/s | 152 kB/s | 499 kB/s | 448 kB/s |

- A longer run, 60 s each way at 2 and 5 Mbaud on both routes, 168 MB in all, lost nothing either.
- 5 Mbaud is the ESP32's limit.
- USB alone (`COPROC_TEST_SOURCE`, a counter from the firmware to a host reading 64 KiB at a time) <!-- term-ok -->
  gives 928 kB/s (M), no word lost.
