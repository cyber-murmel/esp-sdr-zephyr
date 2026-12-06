## Single-carrier QAM

### PHY

- **Modulation.** QPSK to 4096-QAM, Gray coded per axis.
- **Pulses.** Raised cosine with roll-off 0.35 at 4 samples per symbol. That is 20 Mbaud, set by `CONFIG_APP_SPS`.
- **Frame.** A preamble of twice the same 64 QPSK symbols, a 32 symbol QPSK header with a CRC-16, and a payload of error correction units ending in a CRC-32.
- **Transmit.** Frames are built cyclic and loop-transmitted by the DAC, so any capture window holds one whole copy.
- **Receiver.** It finds the preamble with a Schmidl-Cox search and times it against the known symbols. It estimates the carrier offset and derives the sample clock offset from it. It trains an 11 tap equalizer by least squares, then tracks phase and taps decision directed.

### Loop-transmitted frames

Copies of a loop-transmitted frame are not phase coherent. Phase noise over one loop transmit period makes them differ in phase, as [Impairments](../../radio/impairments.md#phase-noise) explains. The two receivers handle it differently:

- **QAM** measures the phase step at the wrap from the overlap of two copies.
- **OFDM** decodes one contiguous copy. The whole-window reading of [Frames of a whole window](#frames-of-a-whole-window) instead reads a slot one period earlier, turned by the phase the window's overlap with itself measures.

:::{dropdown} Where the wrap is measured
The QAM receiver keeps the phase step at the wrap in `j->r.wrap`, in `qam.c`.
:::

### Coding units and frame pairs

- **Codes.** Each frame uses `RS(255,223)`, extended Hamming `(128,120)` or no code, as [Error correction](../fec.md) describes.
- **Short last unit.** Full frames fill the whole capture window with a short last unit. That is a shortened RS codeword or fewer Hamming blocks.
- **Pairs.** Two half length frames are loop-transmitted together. The receiver decodes them on both CPUs and answers with one ACK.

### QAM throughput

Unique bytes ACKed per second, {term}`measured` (M) in every row. The [log](../../dev/qam-ofdm-measurements.md#qam-link) has the setup. Frame pairs use `-w 2`, single frames `-w 1`. The MER is in [MER ceilings](#mer-ceilings).

| Mod | FEC | Pairs | Single | Grade |
| --- | --- | --- | --- | --- |
| 64-QAM | RS | 1.29 Mbit/s | 1.19 Mbit/s | M |
| 64-QAM | Hamming | 1.41 Mbit/s | 1.28 Mbit/s | M |
| 64-QAM | none | 1.54 Mbit/s | 1.40 Mbit/s | M |
| 256-QAM | RS | 1.69 Mbit/s | 1.47 Mbit/s | M |
| 256-QAM | Hamming | 1.44 Mbit/s | 1.35 Mbit/s | M |
| 256-QAM | none | 0.89 Mbit/s | 0.60 Mbit/s | M |

The receiver's decode time, about 2.3 us per symbol per CPU (M), bounds the link, not airtime.
