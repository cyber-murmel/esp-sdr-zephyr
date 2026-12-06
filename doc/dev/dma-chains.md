# DMA chains for I/Q

<!-- nav-start -->
Previous: [ZigBit reference](zigbit.md) · Up: [Reference](index.md) · Next: [DMA chains: the answer and the four levers](dma-chains-levers.md)
<!-- nav-end -->

Status: roadmap with two built pieces, the S3 gather and the S3 backup DMA's register lists. Can descriptor lists become one project-wide way of moving I/Q samples? Read this page to see how each chip moves samples today and which experiments decide each lever.

## Overview

This page is a roadmap, with two built pieces (the S3 gather, [below](dma-chains-experiments.md#the-s3-layer-as-built), and the S3 backup DMA's register lists, [below](dma-chains-experiments.md#the-s3-backup-dma-register-lists)). It asks whether descriptor lists
(GDMA chains, rings and re-linking, REGDMA) can become one project-wide way of moving I/Q samples.
It says how each chip moves samples today, ranks the four places where a list would replace a CPU
copy, sketches one common layer (`esp_sdr_dma`) and lists the experiments that decide each lever.
It sits in the reference part because it plans work; the guides of Part 2 describe what exists.

Only the S3 layer is built, and its sections give the numbers measured on the DevKitC. The S31's transmit-side
measurements of 2026-11-25 (lever 4 and [the BitScrambler section](dma-chains-experiments.md#the-s31-bitscrambler-repack)) were taken
with a probe that is not in the tree: `rfprobe`'s `probe dma31`, kept at the git tag `archive/s31-dma` and not built by
main. Nothing else here is measured, except where a figure cites a file or a page. Estimates are
marked **(estimate)** and claims not yet checked against the code or a board are marked
**(check)**. Hal paths are relative to `modules/hal/espressif/components/`.

## Subpages

The page has these subpages:

- [DMA chains: the answer and the four levers](dma-chains-levers.md): the answer, the status of the levers, how each chip moves I/Q today, the four levers and the common layer.
- [DMA chains: what was built and the experiments](dma-chains-experiments.md): the S3 layer as built, the S3 backup DMA, the S31 BitScrambler repack, starting and stopping, the experiments and the open questions.

```{toctree}
:maxdepth: 1
:hidden:

dma-chains-levers
dma-chains-experiments
```

<!-- nav-start -->
Previous: [ZigBit reference](zigbit.md) · Up: [Reference](index.md) · Next: [DMA chains: the answer and the four levers](dma-chains-levers.md)
<!-- nav-end -->
