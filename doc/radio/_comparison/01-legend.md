## Legend

Each value ends with a tag and a link to its source:

- **(M)** measured: a run on a board.
- **(D)** derived: arithmetic on other figures.
- **(S)** stated: a limit given by the code or a page, not a run.
- **TBD**: the docs hold no figure. The open ones are listed under "Open measurements" in
  [Sample rates per board](../../samples/rates.md#open-measurements).
- **N/A**: cannot apply (no transmit on the ESP32 of the MCH2022 badge, no Ethernet on a chip
  without an Ethernet port, a mode the chip does not have).

A cell line reads **path: instantaneous rate / average rate**. The instantaneous rate is the rate at
which a path moves samples while it runs; the average rate counts the samples delivered over a whole
run, gaps included, per second. "nm" means not measured.

Rates are in MS/s, millions of complex samples a second; 8+8 is 8 bits of I plus 8 of Q. Where two
sources disagree the cell shows both, and the conflict is listed under "Conflicting figures" in
[Sample rates per board](../../samples/rates.md#conflicting-figures). The per-board tables, the
tuning ranges and the derivations stay on that page.
