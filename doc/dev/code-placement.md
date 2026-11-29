# Code placement

<!-- nav-start -->
Previous: [Chip notes](chips.md) · Up: [Reference](index.md) · Next: [Testing](testing.md)
<!-- nav-end -->

Where a function runs from and where a buffer lives decides, on these chips, whether a paced loop
keeps up. The firmware therefore says how its code and data are used, and rules per SoC, board and
app say where that goes. Code moves by a change of the rules, one at a time, each measured.

This page follows [Chip notes](chips.md), which lists the CPU costs that placement works around.
It explains the memory regions first, then the categories and rules that pick them, then the tools
that check and measure a placement.

```{include} _code-placement/01-why-stacks-regions.md
```

```{include} _code-placement/02-categories-and-rules.md
```

```{include} _code-placement/03-tools-measuring-hot-block.md
```

<!-- nav-start -->
Previous: [Chip notes](chips.md) · Up: [Reference](index.md) · Next: [Testing](testing.md)
<!-- nav-end -->
