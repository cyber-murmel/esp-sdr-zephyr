# GRC blocks and packet flowgraphs

<!-- nav-start -->
Previous: [Launcher and apps](launcher.md) · Up: [micropython reference](index.md) · Next: [The esdr module and bench scripts](esdr-module.md)
<!-- nav-end -->

Part of the reference of [micropython](../../../apps/micropython/README.rst); the other pages are [Launcher and apps](launcher.md), [The esdr module and bench scripts](esdr-module.md), [Bundled apps: Data link and Pcap](apps-datalink-pcap.md), [Bundled apps: Scan](apps-scan.md), [Boards: ESP32-C5 coordinator and badges](boards-c5-badges.md), [Boards: VIEWE ESP32-S31](boards-s31.md).

## GRC blocks

A flowgraph either receives (one `soapy.source`, an optional `head`, sinks), transmits (one
chain from a signal source through `throttle`, `multiply_const_cc` or `head` to
`soapy.sink`), or is a packet flowgraph ([Packet flowgraphs](#packet-flowgraphs)).

Not yet: other signal processing blocks (filters, demodulators, ...), the other qtgui sinks
(accepted, not drawn).

### Radio source

`soapy.source` (any `driver=`) is the board's receiver:

- continuously at `esdr.RATES` (the S3: 500 kS/s and its halvings to 15.625 kS/s; offset
  tuning);
- or at the native 80, 40 or 16 MS/s in bursts of 16380 samples, contiguous within a burst
  (wideband displays, short captures);
- 40 and 80 MS/s open the analog filters to +-18 MHz; displays there stream without a gap where
  the radio can (see [WHY2025 badge](boards-c5-badges.md#why2025-badge));
- other rates are rounded to the nearest;
- one RF gain index: any gain name sets it, as the host plugin `driver=esdr` does, except that
  GRC's HackRF block's `AMP`, `LNA` and `VGA` add up, the amp counting 11.

### Radio sink

`soapy.sink` (any `driver=`) is the board's transmitter:

- A periodic signal (a `sig_source_c` tone that fits a loop within 1 Hz, a repeating vector or
  file of up to 16380 samples at the DAC rate) loops at the DAC's own 40 MS/s (80 MS/s for a
  rate of 80 MS/s) with the analog filters at +-18 MHz: any tone in the band, no CPU, changes
  applied at once.
- Anything else goes through the interpolating DAC stream, gapless up to 500 kS/s (a generated
  signal streams at up to 500 kS/s whatever the flowgraph's rate).
- Rates divide 40 MS/s or are 80 MS/s (others are rounded).
- One transmit gain step from 0 (weakest, the default) to 17, which any gain name sets (clamped,
  as with `driver=esdr`).
- A centre within 500 Hz of the frequency asked for.
- Transmitting holds the radio: no receive flowgraph meanwhile.

[Burst capture](../../samples/bursts.md), [Gapless receive](../../samples/rings.md)
and [Transmit](../../samples/transmit.md) describe the sample paths behind these blocks.

### Signal and file blocks

| In the export | On the board |
| --- | --- |
| `analog.sig_source_c` | generated in C (sine table, 16 bits); frequency, amplitude, offset and waveform change at once while transmitting; square, triangle and sawtooth are real (Q is zero) |
| `blocks.file_source` (`gr_complex` or `short*2` items), `vector_source_c` | read into memory before the transmission starts (the PSRAM heap: about a million samples); host paths are looked up under `/SD:`, then `/FLASH:` |
| `blocks.throttle`, `blocks.multiply_const_cc` (a real constant) | in a transmit chain: throttle passes samples through (the radio sets the pace), multiply_const scales them, also while transmitting |
| `blocks.head`, `blocks.null_sink` | as in GNU Radio |
| `blocks.file_sink` (`gr_complex` or `short*2` items) | buffered in PSRAM during the capture and written to the SD card when the flowgraph stops; host paths are placed under `/SD:` (`/tmp/rx.fc32` -> `/SD:/tmp/rx.fc32`), readable with `numpy.fromfile()` |

### Qt GUI sinks

`qtgui.freq_sink_c`, `waterfall_sink_c`, `time_sink_c` and `const_sink_c` are drawn on
the board's display (LVGL canvases filled by C helpers), placed as the export's layouts place
them.

- Colours: the board's (`modules/dusk.py`, derived in OkLab by `tools/dusk.py`). A waterfall
  uses its heat scale, dark purple through orange to near white, whatever colour map the export
  sets.
- Waterfall grid: GRC's Grid switch (`enable_grid()`) gives a waterfall fine and coarse lines
  for frequency and time, spaced to suit the radio's real rate and the plot, and named on its
  title row. Frequency lines sit at multiples of their spacing, time lines scroll with their
  rows.
- `waterfall_sink_c.set_grid_spacing(freq_fine, freq_coarse, time_fine, time_coarse)` (Hz and
  seconds, not in GNU Radio; `None`: automatic, 0: off) sets them.
- Frequency plot grid: the same switch gives the same frequency lines
  (`freq_sink_c.set_grid_spacing(freq_fine, freq_coarse)`) and lines every 10 and 20 dB where
  they fit, none when it is off.
- The MCH2022 badge's FPGA draws its plots without these grids.
- `set_fft_size()` changes a sink's FFT while it runs. GRC has no callback for it, so a
  flowgraph's FFT chooser needs a Python Snippet to connect the two
  (`eggs/waterfall/waterfall.grc`).
- Where the channelizer draws the rows (40 and 80 MS/s, gapless) its 125 kHz bins set the
  resolution instead.

### Widgets and layouts

QT GUI Range, Chooser (combo box and radio buttons), Check Box, Push Button, Label and Entry
(shown, not editable) become LVGL widgets.

- The rotary encoder moves between them (turn), its switch edits or presses the selected one,
  and the export's setters run.
- A frequency variable retunes: a waterfall's picture moves with it, showing 0 power where it
  has no history, and comes back when tuned back; on the FPGA it stays put; a new sample rate
  clears it.
- On a Range of more than 100 steps a fast turn takes bigger steps (n detents between two
  display updates move n * n steps).
- A value the flowgraph refuses, such as a frequency outside the range the PLL locks over (about
  1.8 to 2.8 GHz, it varies from chip to chip; see [Tuning](../../radio/tuning.md)),
  stops the slider at the last value that works.

`QVBoxLayout`, `QHBoxLayout`, `QGridLayout` (GUI hints `row, col, rowspan, colspan`) and
`QTabWidget` (GUI hint `tab@n`) are placed on the board's screen. A tab widget shows one page
at a time; a scroll area does not scroll.

### Stand-ins

| In the export | On the board |
| --- | --- |
| The rest of a Qt GUI export (`PyQt5`, `sip`, settings, styling) | accepted, does nothing. `QApplication.exec_()` runs the display until Ctrl-C (or the knob held for 1.5 s), which calls the export's own SIGINT handler; when the loop ends, the window closes as on a desktop (the export's `closeEvent()` stops the flowgraph) |
| `signal`, `threading.Event`, `argparse`, `eng_notation`, `firdes`, `fft.window`, `pmt` | stand-ins for what every export imports |

### Packet and message blocks

| In the export | On the board |
| --- | --- |
| `digital.gfsk_mod` | as GNU Radio's (Gaussian filter, frequency modulator), in C, a packet at a time |
| `digital.gfsk_demod` with `digital.correlate_access_code_bb_ts` | a burst receiver in C ([Packet flowgraphs](#packet-flowgraphs)) that delivers what the correlator does: the payload after the access code and the two lengths of `header_format_default`, up to 255 bytes |
| `digital.protocol_formatter_bb` (`header_format_default`), `blocks.tagged_stream_mux`, `blocks.repack_bits_bb` | on each packet of a packet flowgraph |
| `pdu.pdu_to_tagged_stream`, `pdu.tagged_stream_to_pdu` (byte items) | a PDU becomes a burst on the air; a received frame a PDU, with `snr` (dB), `rssi` (dBFS), `freq_offset` (Hz) and `errors` (access code bit errors) in its metadata |
| Message ports and connections, `blocks.message_strobe`, `message_debug`, `msg_pair_to_var`, QT GUI Msg Push Button, embedded Python blocks with message ports only | messages pass as in GNU Radio, queued and handed over in order by the Qt GUI loop; a strobe fires from that loop; an embedded Python block runs as it is |

## Packet flowgraphs

A flowgraph with the packet blocks shares the radio between a receive chain and a transmit
chain; either may be missing, the rest are message blocks (`modules/gnuradio/_link.py`). It
runs in the Qt GUI loop (a Qt GUI export).

| Chain | Blocks |
| --- | --- |
| Receive | `soapy.source` -> `gfsk_demod` -> `correlate_access_code_bb_ts` -> (`repack_bits_bb` ...) -> `tagged_stream_to_pdu` |
| Transmit | `pdu_to_tagged_stream` -> (header and payload through `protocol_formatter_bb` and `tagged_stream_mux`) -> `gfsk_mod` -> (`multiply_const_cc`) -> `soapy.sink` |

### Half duplex

- The radio receives or transmits, never both (half duplex, as the host plugin).
- It receives into a ring in memory, which the receiver reads at every pass of the loop (on the
  C5 the radio engine runs the receiver itself).
- A PDU into `pdu_to_tagged_stream` becomes a burst: the receiver stops, the packet is
  modulated, the burst plays at `soapy.sink`'s frequency and gain, the receiver starts again,
  about 20 ms plus the burst later.
- A burst waits while a frame comes in (up to 0.3 s) and for 40 ms after one (the peer turns
  round: the C5 listens again some 25 ms after its burst).
- Waiting bursts go out newest first (a reply before what waited).

### Carrier following

- The receiver follows the peer's carrier: a frame's carrier offset moves the receive tuning
  (not the transmitter's, so that two boards do not chase each other), at the receiver's next
  start.
- Two boards' crystals differ by up to some 10 ppm (25 kHz between the bench's S3 and C5),
  which leaves one tone at the edge of the C5's receiver and costs it bits
  ([Impairments](../../radio/impairments.md)).
- The `freq_offset` a PDU carries is the peer's carrier against the frequency set.

### Rates and restarts

- A receive run that keeps losing samples starts again when idle (`rx_stats()`: `gaps`).
- Continuous receive rates only (250 kS/s down), the same rate both ways, up to 500 kS/s.

### Access codes and padding

The receiver (`digital/_fsk.py`, in C in `cmod/esdr_fsk.c`) is described in
[GFSK and Bluetooth LE](../../modem/gfsk.md). For flowgraph authors:

- Put a preamble in the access code (`0101...`, 32 bits) and keep the code balanced (as many
  ones as zeros): the receiver measures the offset over the code.
- GNU Radio's `gfsk_mod` holds a packet's last few bits in its filter until the next packet
  comes: end packets with a couple of padding bytes when the flowgraph is to run in GNU Radio as
  well (the board flushes the filter).

<!-- nav-start -->
Previous: [Launcher and apps](launcher.md) · Up: [micropython reference](index.md) · Next: [The esdr module and bench scripts](esdr-module.md)
<!-- nav-end -->
