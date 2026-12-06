# Error correction

<!-- nav-start -->
Previous: [QAM and OFDM](qam-ofdm.md) · Up: [Modulation and coding](index.md) · Next: [Apps](../apps/index.md)
<!-- nav-end -->

The frames of [link](../../apps/link/README.rst) carry their payload under an error correcting code, or under the CRC-32 alone. This page lists the codes, how they are decoded and how to choose one. Read [QAM and OFDM](qam-ofdm.md) first: its frames carry these codes.

## Concept

Each frame names its code in the header, 4 bits. How the code units fill a frame is on the PHY's page: for single-carrier QAM in [Coding units and frame pairs](qam-ofdm.md#coding-units-and-frame-pairs), for OFDM in [Frame](qam-ofdm.md#frame).

### Codes in use

The user bytes are those of the 80 MS/s OFDM frame of 3213 payload bytes (D).

| Code | What it is | Corrects per block | User bytes | Grade |
| --- | --- | --- | --- | --- |
| `rs` | Reed-Solomon RS(255,223), 12.5 % parity | 16 byte errors per 255 | 2791 | D |
| `bch1-8` | a Hamming code of 56 data bits per 64 | t = 1 bit error | 2803 | D |
| `bch2-128` | BCH with 20 parity bits per 1024, 2.3 % | t = 2 bit errors | 3121 | D |
| `bch2-256` | BCH with longer blocks | t = 2 bit errors | 3168 | D |
| `bch4-64` | BCH with shorter blocks | t = 4 bit errors | 2954 | D |
| `none` | the CRC-32 alone | nothing | 3209 | D |

- `rs` suits raw error rates up to a few 1e-3. Both PHYs use it.
- Single-carrier QAM frames can also carry extended Hamming (128,120).
- The BCH codes are `bch<t>-<bytes>`: binary codes on contiguous blocks of up to 64, 128 or 256 bytes. <!-- term-ok -->
- They correct t = 1 to 4 bit errors per block, with m t parity bits; t is the first number in the name.

:::{dropdown} Fields of the BCH codes
- The code is `src/bch.c`. The blocks work over GF(2^9), 2^10 and 2^11 for 64, 128 and 256 bytes.
- The receiver checks the CRC-32 first, four bytes per lookup step (slicing by 4).
- Only a frame that fails it is decoded, block by block. The remainder register is a reflected CRC with the code's generator, also four bytes per step while r <= 32; the sender's parity is the same register.
- For a block whose remainder is not zero the decoder computes the syndromes, runs Berlekamp-Massey and a Chien search.
:::

### Decoding cost

Reed-Solomon decoding takes about 49 us for a clean codeword, 220 us with 2 errors and 400 us with 10 (M). With many corrections it dominates a receiver. On the sender, BCH coding is faster than RS ([Sender](qam-ofdm.md#sender)).

The blocks are not interleaved. A 1024-bit block already spans every subcarrier twice, and a symbol that goes wrong as a whole would sink an interleaved frame of t-error blocks just the same.

## Use it

Choose the code with `link client ... -f <code>`; the shell option is in the [link](../../apps/link/README.rst) README.

### Choosing a code

With the sample clock drift corrected, the 64-QAM payload arrives with a raw bit error rate around 3e-6 (M). That is at an MER of 26 to 27 dB, about one bit error in five long frames. So RS(255,223) carries far more protection than the channel needs.

The simulator `tools/ofdm_sim.c` (`FRAME=1 FEC=<code>`, 64-QAM, 26 MHz) gives the frames decoded of 20:

| Code | 24 dB | 27 dB | 30 dB | Grade |
| --- | --- | --- | --- | --- |
| rs | 20 | 20 | 20 | D (simulated) |
| bch1-8 | 5 | 20 | 20 | D (simulated) |
| bch2-128 | 0 | 20 | 20 | D (simulated) |
| bch2-256 | 0 | 20 | 20 | D (simulated) |
| bch4-64 | 20 | 20 | 20 | D (simulated) |
| none | 0 | 8 | 20 | D (simulated) |

- `bch2-256` carries 13.5 % more than `rs` where the link runs (D): the board's MER is about the simulator's 27 to 30 dB.
- `bch4-64` keeps RS's margin at 24 dB with 6 % more (D).
- A Hamming code of 64-bit blocks costs what RS costs and corrects far less.

### Reed-Solomon parity

The default is 32 bytes per unit, `RS(255,223)` with 16 corrections, set by `CONFIG_APP_RS_PARITY`. The unit needs about 4.7 corrections at an MER of 23.5 dB and twice that at 22.3 (M). The MER drifts that much within a session: in one bench series it fell from 23.6 to 22.2 dB (setup and offsets in the [QAM and OFDM measurements](../dev/qam-ofdm-measurements.md)).

- 24 parity bytes carry 3.6 % more payload (D). They cut the FEC stage to 1.3 to 1.9 ms (M, [Per frame](qam-ofdm.md#per-frame)).
- At 23.5 dB that is a better link; at 22.3 dB it loses half the frames (M).
- 16 parity bytes lose a fifth of the frames at 23.5 dB (M).

:::{dropdown} Blind stream by parity and MER
[Blind stream](qam-ofdm.md#blind-stream), 64-QAM, 26 MHz: received Mbit/s and frames lost, by parity bytes and MER.

| Period | 32, 23.5 dB | 24, 23.5 dB | 32, 22.4 dB | 24, 22.3 dB | Grade |
| --- | --- | --- | --- | --- | --- |
| 7000 us | 3.00, 0 | 3.11, 0 | 2.98, 0.4 % | 1.57, 47 % | M |
| 6500 us | 3.10, 3.7 % | 3.34, 0.2 % | | | M |
| 6000 us | 3.04, 12.5 % | 3.46, 4.1 % | 3.10, 10.7 % | 1.19, 66 % | M |
:::

## Limits

- **Edge carriers.** The edge carriers (19 to 20 dB) produce most of the errors.
- **Bit loading.** A model on the measured SNR gives a static 16-QAM zone on the outer carriers, or bit loading in general. It gains only 4 % over flat 64-QAM at equal error rate (D), so neither is built.
- **Lower MER.** What it needs is 16-QAM, 2.3 Mbit/s loss-free in the same state (M): a rate adaptation, not more parity.

## Further reading

- **Use it:** [Link](../../apps/link/README.rst): the shell options, including the code.
- **Evidence:** [QAM and OFDM measurements](../dev/qam-ofdm-measurements.md): the bench runs behind these values.

<!-- nav-start -->
Previous: [QAM and OFDM](qam-ofdm.md) · Up: [Modulation and coding](index.md) · Next: [Apps](../apps/index.md)
<!-- nav-end -->
