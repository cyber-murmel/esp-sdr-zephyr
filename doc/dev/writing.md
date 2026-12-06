# Writing the docs

<!-- nav-start -->
Previous: [Testing: smoke tests, CI and other tools](testing-ci.md) · Up: [Reference](index.md) · Next: [Code placement](code-placement.md)
<!-- nav-end -->

This page holds the rules every page of these docs follows: who each page is for, which detail may stand where, and how the checks enforce it. Read it before you write or review a page.

## Two readers, four depth levels

The docs serve two tracks. The SDR user wants to run an image, pick an app and know the limits. The developer wants mechanism, evidence and the code behind a number. A reader on the first track must reach every answer from the [README](../../README.rst) within two clicks, without meeting an address or a register field.

| Level | Holds | Lives in |
|---|---|---|
| L0 route | what it is, where to go, headline numbers | `README.rst`, `doc/index.rst`, the part indexes |
| L1 main path | concept, use, per chip, limits, headline results | guide pages, app READMEs |
| L2 mechanism | register and field names, blob functions, bit fields, limit tables, "why not" | a collapsed block on a guide page; internals and design pages |
| L3 evidence | addresses, flash offsets, ROM offsets, bench logs, dates, serials, setups, history | the Reference part only |

Where each kind of token may stand:

| Token | L0, L1 text and cells | Collapsed block | Reference |
|---|---|---|---|
| Memory address, flash offset, ROM address, board serial, commit hash | no | no | yes |
| `block:reg[bits]`, analog block number, bit field | no: name the field and link it | yes | yes |
| Register or field name, blob symbol | at most one per sentence, linked | yes | yes |
| Hex count or protocol constant (a sample count, a sync word) | yes, line marked `hex-ok` | yes | yes |
| Measured value | value, unit, grade, link to its log | same | full entry with date and setup |
| Date, setup, chronology | no | no | yes |

## The rules

"Test" means `tests/host/test_doc_style.py` (or the older `test_doc_limits.py` and `test_doc_terms.py`). "Ledger" means `doc/facts.py`. "Review" means a reviewer reads the diff.

### R1 Opener

At most 60 words before the first section heading: what the reader learns and what they need first. A reader decides from it whether to go on. Checked by test.

### R2 No addresses

On L0 and L1 pages, and in their cells, no memory addresses, flash offsets, ROM addresses, serials or hashes, and no `block:reg[bits]`, analog block numbers or bit fields (see the table above). Code spans count; fenced code is exempt. Link targets (the URL part of `[text](target)`) are exempt, so an anchor may carry an address. Detail belongs where only the reader who wants it looks. Checked by test.

### R3 Results

Grade every result with the scale defined in the glossary: these grades, defined in the [Result grades](#result-grades) section. The qualifiers are in the same section. Dates and serials stay out of the main path (test); link targets are exempt; the rest is review. A results table holds one quantity.

This scale grades results on guide pages. The five confidence levels of the register pages (measured, working, upstream, decompile, speculative, see [Reference](index.md#confidence-levels)) grade reverse-engineered register statements. Do not mix them.

### R4 Current state

Guides describe today's design. Chronology goes to a design note, and notes about where documentation moved are deleted. A pitfall keeps its symptom and its fix. Conflicting values have one home that names the disagreement. Checked by review.

### R5 Sentences

On L0 and L1 pages, outside tables: at most 30 words, one parenthesis and three code spans per sentence. Long sentences hide the verb. Checked by test.

### R6 Blocks

A paragraph has at most 90 words, a list item at most 60, a description cell at most 100 characters (command cells are exempt). Aim for about six columns per table. Wide blocks are skimmed, not read. Lengths are checked by test; column count is guidance.

### R7 One home per number

A number has one home page. Elsewhere, link to it and quote only a headline value. Every number in the README or a part index occurs on a page it links to. Two copies drift apart. Checked by review; the ledger (`doc/facts.py`) only stops a number from vanishing without a moves entry.

### R8 Further reading

The last section before the closing nav block, with its format given [below](#markers-collapsed-blocks-and-further-reading). Route pages have none. Checked by test.

### R9 Figures

Use a figure for five or more values, or three or more intervals, of one quantity on one axis, when the message is extent, overlap, gap or slope. Use a table for lookups and mixed units. A figure has one axis, marks that show the result grade, alt text and a caption that states the takeaway. The page or its log holds the same data as a table. Checked by review.

### R10 Collapsed blocks

Use `:::{dropdown}` on Markdown pages only, titled by its content ("Register fields", "Limits per chip", "Why not ..."). It holds no headings and no link targets, and it counts toward the 600-line rendered page limit. RST READMEs have no dropdown: they put such detail in an "Internals" section before "See also", or link the app's internals page. Checked by test.

### R11 Terms

One term per concept, as in the [Glossary](../glossary.md). A legend inside a page becomes a glossary link. Checked by test (`test_doc_terms.py`).

### R12 Stable URLs

No guide page is renamed or moved. A linked heading keeps its text, or its links change in the same commit. Checked by the Sphinx build with warnings as errors.

## Page kinds

Every source file has one kind. Slots are optional; the order is fixed. The main-path kinds are route, concept, chip, howto, matrix and app. The others are Reference-level: addresses, dates and logs may stand in their body.

- **route**: `README.rst`, `doc/index.rst` and the part indexes: opener, "Start here" links, page list, one table. No Further reading.
- **concept**: opener, Concept (with figure), Use it, Per chip, Limits, Results, collapsed blocks, Further reading.
- **chip**: status table, How it works, Configure, Pitfalls (Problem, Symptom, Fix, Check), Results, Further reading.
- **howto**: Goal, Before you start, Steps, Check, Troubleshooting, Further reading.
- **matrix**: how to read it, the table with headline cells, a Details list, Further reading.
- **app**: Overview, Hardware, Build and flash, Usage, Output format, Results, Limitations, See also.
- **internals**, **design**, **roadmap**: mechanism, a design or a plan. Design and roadmap start with a Status line.
- **log**: a summary table, then dated entries.
- **lookup**: a table or reference list that ends with "Taught in" backlinks.
- **glossary**: one entry per term, in A to Z order.
- **generated**: the register pages and their fragments. Do not edit them by hand.
- **other**: files no other kind fits: opener and See also only. Hardware READMEs count as design, and test and sample READMEs as app. A new page gets its kind in `KIND_TABLE` or the path rules of `tests/host/conftest.py`.

## Markers, collapsed blocks and Further reading

Two markers exempt a line from a check. Write `<!-- term-ok -->` at the end of a Markdown line, or a comment line `.. term-ok` before an RST paragraph, to allow a word from the term list. Use `hex-ok` the same way (`<!-- hex-ok -->`, `.. hex-ok`) to allow a hex count or protocol constant on L0 and L1.

A collapsed block starts with `:::{dropdown} Title` and ends with `:::`. It keeps mechanism on the page without reading it first:

:::{dropdown} Example of a collapsed block
This block is the build test for the syntax. A real block holds the register fields, the limits per chip or the reasons for a design that the page's main text only names.
:::

A guide page is a Markdown page of kind concept, chip, howto or matrix. All four end with the section. Further reading is the last section, headed exactly `## Further reading`, before the nav block. Each bullet starts with one bold group label with the colon inside the bold, such as `**Use it:**`, then one link and a clause of at most 12 words. The groups appear in this fixed order, each optional: **Use it**, **Go deeper**, **Evidence**, **Look up**. A page has at most six bullets, and none repeats its Previous, Up or Next link.

~~~markdown
## Further reading

- **Use it:** [Snapshots](snapshots.md): take and read one capture.
- **Go deeper:** [Gapless receive](rings.md): how a ring avoids lost samples.
- **Evidence:** [Tuning bench](../dev/tuning-measurements.md): the logs behind each range.
- **Look up:** [ESP32-S3 registers](../dev/registers-esp32s3.md): fields and sources.
~~~

App READMEs (RST) end with a "See also" section instead: a free list of at most six links.

## Result grades

The glossary defines each grade once:

- {term}`measured` (M): a run gave the value.
- {term}`derived` (D): computed from measured values.
- {term}`stated` (S): a datasheet or vendor says so.
- {term}`not measured`: no run exists yet.

The qualifiers are {term}`at least`, {term}`disputed` and {term}`simulated`: a simulator run gives "D (simulated)", never M. Write the grade next to the value, as in "2128 to at least 2856 MHz (M)". The letter is enough on guide pages. Link the first use on a page to the glossary.

## Running the checks

Run these in the dev shell (`nix-shell shell.nix`), from the repository root:

```
python3 doc/nav.py            # rewrite the Previous, Up and Next lines
python3 doc/nav.py --check    # fail if one is stale
pytest -q tests/host -k "doc_ or register_pages"
python3 doc/facts.py --check  # the number ledger
```

The tests are `test_doc_limits.py` (file and page size), `test_doc_terms.py` (the term list) and `test_doc_style.py` (R1, R2, R3, R5, R6, R8 and R10). A full site build is `cd doc && doxygen && make html`.

## Reader questions

The docs must answer these. Each SDR user answer is within two clicks of the [README](../../README.rst).

SDR user:

1. Which chips can transmit and which only receives?
2. Which chip tunes to 5.8 GHz?
3. What is the highest receive rate to a host over USB on the XIAO ESP32S3?
4. Which board streams 80 MS/s to a host, and over which link?
5. Which commands put multiapp on a XIAO ESP32S3 and start osmosdr?
6. What may a device that ran one of these images no longer be used for?
7. How do I connect two boards for development without radiating?
8. Which app do I use with gqrx or GNU Radio?
9. Which frequencies can the XIAO ESP32S3 tune to on air?
10. How do I flash an image without building it?

Developer:

1. Which Kconfig options enable the library?
2. What does the tuning call return when the frequency is outside the PLL's lock range?
3. What changes in the S3's LO chain below 2210 MHz?
4. Where is the field that holds the VCO capacitor code documented?
5. What do the result grades measured, derived and stated mean?
6. How does a snapshot differ from gapless receive?
7. Which sample paths run without the Wi-Fi driver?
8. Where is the bench log behind the S3's tuning range?
9. Which test tiers run without hardware?
10. How do I build the site locally?

<!-- nav-start -->
Previous: [Testing: smoke tests, CI and other tools](testing-ci.md) · Up: [Reference](index.md) · Next: [Code placement](code-placement.md)
<!-- nav-end -->
