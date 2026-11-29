## How the PHY works

### O-QPSK as MSK

The receiver treats half-sine O-QPSK as MSK: each chip period the carrier phase turns by plus or
minus 90 degrees. A one-chip phase-difference detector therefore recovers the chips without
carrier recovery, and a carrier offset only biases the phase step slightly.

### Receive chain

Per sample at 4 MS/s (2 samples per chip):

1. **DC removal.** A running mean (time constant 256 samples) is subtracted. It updates only while
   both trackers are hunting, because MSK has energy at DC.
2. **Discriminator.** `d = Im(x[n] * conj(x[n-2]))`, two multiplies and a subtract. Its sign is
   one hard decision per chip.
3. **Two phase trackers.** Samples alternate between tracker 0 and tracker 1. One sees
   chip-aligned phase steps; the other sees half-aligned steps and mostly fails. Whichever decodes
   a valid frame first wins and resets the other.
4. **Preamble hunt.** A 32-bit shift register is compared to the symbol-0 reference by XOR and
   popcount. Four hits exactly 32 chips apart (at most 6 chip errors each) give symbol alignment.
5. **SFD, PHR, PSDU.** Further symbols are decided by minimum distance over all 16 references (at
   most 10 errors). The state machine expects more zeros, then symbols 7 and 10 (SFD 0xA7), the
   length byte, then the PSDU, low nibble first.
6. **Frame check.** CRC-16 (reflected polynomial 0x8408, initial value 0). On success the callback
   gets the PSDU and an LQI from the mean chip-error count.

### Differential references and chip tables

- **Why the references are differential.** The discriminator measures the change between
  adjacent chips, not the chips themselves. The reference for each symbol is therefore
  `c ^ (c << 1) ^ MSK_MASK`: the XOR of neighbouring chips plus a fixed parity pattern.
- **Masked bit.** The last bit of each symbol depends on the next symbol's first chip, so it is
  masked out of every comparison (`DMASK = 0xFFFFFFFE`).
- **Chip tables.** Only symbol 0 is stored (`0xD9C3522E`, chip c0 in the MSB). Symbols 1 to 7 are
  rotations by 4 chips each; symbols 8 to 15 are symbols 0 to 7 with the odd chips inverted. This
  matches the 802.15.4 2450 MHz table and avoids a hand-typed table.

### Transmit modulator

- `ieee154_phy_modulate()` turns each chip into a 4-sample half-sine pulse (0, 0.707, 1, 0.707).
- Even chips go on I and odd chips on Q; because chip k starts at sample 2k, Q is automatically
  one chip (2 samples) behind I.
- The output is a full frame buffer, at most 17,028 complex samples for a 127-byte PSDU.
- The driver does not use it on the air ([Transmit](#transmit)); it is the reference for the host
  tests and for calibrating `MSK_MASK`.

### Sign convention

The noiseless calibration test (`test_calibration_noiseless`) decides `MSK_MASK`: of the four
candidates only `0xAAAAAAAA` decodes (PER 0%), the other three lose every frame. It is the default
in the source and is confirmed on the air against the C6.

