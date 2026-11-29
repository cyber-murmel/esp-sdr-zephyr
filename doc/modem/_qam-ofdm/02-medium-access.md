## Medium access

### CSMA/CA and ARQ

- **Carrier sense** on short captures against the measured noise floor.
- **DIFS and binary exponential backoff** in sense slots. <!-- term-ok -->
- **Stop and wait ARQ** with immediate ACKs, retries and duplicate detection.
- **Overlap.** Frames for the next transmission are built on the other CPU while the sender waits
  for the ACK.
- **PHY choice.** The MAC uses OFDM instead of QAM with `link set phy 1` on both boards (and the
  same `ofdm set` settings on both).

