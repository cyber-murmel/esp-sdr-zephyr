## MicroPython burst receiver

The packet flowgraphs of [micropython](../../../apps/micropython/README.rst) receive GFSK bursts with `digital/_fsk.py`, in C in `cmod/zsdr_fsk.c`. The receiver works in four steps:

1. **Discriminator.** A discriminator and its sum over a symbol.
2. **Access code search.** Per sampling phase, a search for the access code's last 32 bits against the mean of that phase's last 32 symbols.
3. **Phase choice.** Around a hit, the phase that correlates best with the whole code wins.
4. **Offset and deviation.** The code gives the carrier offset and the deviation and is sliced again against that offset (at most `threshold` errors).

Limits:

- **Tolerance.** Carrier offsets of the order of the deviation are fine (tens of kHz between two boards' crystals). Real GNU Radio's `gfsk_demod` wants the offset well inside the deviation.
- **No tracking.** No lock-in time beyond the code, no timing tracking (frames up to 255 bytes).

How to choose the access code and pad packets for `gfsk_mod`, and the data link's 2-GFSK parameters and frame, are in the micropython README.
