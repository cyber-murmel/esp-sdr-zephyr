## Single-carrier QAM

### PHY

- **Modulation.** QPSK to 4096-QAM, Gray coded per axis.
- **Pulses.** Raised cosine (roll-off 0.35) at 4 samples per symbol (20 Mbaud, `CONFIG_APP_SPS`).
- **Frame.** A preamble (twice the same 64 QPSK symbols), a 32 symbol QPSK header with a CRC-16,
  and a payload of error correction units ending in a CRC-32.
- **Transmit.** Frames are built cyclic and loop-transmitted by the DAC, so any capture window holds one
  whole copy.
- **Receiver.** It finds the preamble (Schmidl-Cox), times it against the known symbols,
  estimates the carrier offset and derives the sample clock offset from it, trains an 11 tap
  equalizer by least squares and tracks phase and taps decision directed.

### Loop-transmitted frames

Copies of a loop-transmitted frame are not phase coherent: phase noise over one loop transmit period makes them
differ in phase ([Impairments](../../radio/impairments.md#phase-noise)). The two receivers handle
it differently:

- **QAM** measures the phase step at the wrap from the overlap of two copies (`j->r.wrap` in
  `qam.c`).
- **OFDM** decodes one contiguous copy (hardware notes). The whole-window reading of
  [Frames of a whole window](#frames-of-a-whole-window) instead reads a slot one period earlier,
  turned by the phase the window's overlap with itself measures.

### Coding units and frame pairs

- **Codes.** Error correction per frame: RS(255,223), extended Hamming (128,120), or none
  ([Error correction](../fec.md)).
- **Short last unit.** Full frames fill the whole capture window with a short last unit (a
  shortened RS codeword, fewer Hamming blocks).
- **Pairs.** Two half length frames loop-transmitted together. The receiver decodes them on both CPUs and
  answers with one ACK.

### Measured

Setup: two XIAO ESP32S3 boards cabled through a 30 dB attenuator, TX step 4, RX gain 32, widest
receive filter (`bw 0`), PHY in its 40 MHz mode (`cbw 2`), 50 us TX/RX turnaround, 5 s per run.
The MER is in [MER ceilings](#mer-ceilings).

| Mod | FEC | pairs (`-w 2`) | single (`-w 1`) |
| --- | --- | --- | --- |
| 64-QAM | RS | 1.29 Mbit/s | 1.19 Mbit/s |
| 64-QAM | Hamming | 1.41 Mbit/s | 1.28 Mbit/s |
| 64-QAM | none | 1.54 Mbit/s | 1.40 Mbit/s |
| 256-QAM | RS | 1.69 Mbit/s | 1.47 Mbit/s |
| 256-QAM | Hamming | 1.44 Mbit/s | 1.35 Mbit/s |
| 256-QAM | none | 0.89 Mbit/s | 0.60 Mbit/s |

The link is bound by the receiver's decode time (about 2.3 us per symbol per CPU), not by
airtime.

