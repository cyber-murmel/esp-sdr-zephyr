# Code placement

<!-- nav-start -->
Previous: [Code style for C sources](code-style.md) · Up: [Reference](index.md) · Next: [Chip notes](chips.md)
<!-- nav-end -->

Status: in use. The rules and tools below describe the current build.

Where a function runs from and where a buffer lives decides whether a paced loop keeps up on these chips. Read this page to place code or data, or to check a placement.

## Overview

The image says how its code and data are used, and rules per chip, board and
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
Previous: [Code style for C sources](code-style.md) · Up: [Reference](index.md) · Next: [Chip notes](chips.md)
<!-- nav-end -->
