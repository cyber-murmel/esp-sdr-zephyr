## How to read the tables

Each value ends with a grade and a link to its source. The grades are {term}`measured`, {term}`derived` and {term}`stated`, written M, D and S and defined in the [Glossary](../../glossary.md).

- **not measured**: the docs hold no figure. The open ones are listed under "Open measurements" in [Sample rates per board](../../samples/rates.md#open-measurements).
- **N/A**: cannot apply. Examples are no transmit on the ESP32 of the MCH2022 badge, no Ethernet on a chip without a port, or a mode the chip lacks.

A cell line reads **path: instantaneous rate / average rate**. The instantaneous rate is the rate a path moves samples while it runs. The average rate counts the samples delivered over a whole run, gaps included, per second.

Rates are in MS/s, millions of complex samples a second. 8+8 is 8 bits of I plus 8 of Q. Where two sources disagree the cell shows both. The conflict is listed under "Conflicting figures" in [Sample rates per board](../../samples/rates.md#conflicting-figures), which also holds the per-board tables, the tuning ranges and the derivations.
