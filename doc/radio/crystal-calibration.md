# Crystal calibration

<!-- nav-start -->
Previous: [Impairments](impairments.md) · Up: [The radio](index.md) · Next: [Coexistence](coexistence.md)
<!-- nav-end -->

This page shows how the library measures a board's crystal error against an LTE base station. It follows the error over temperature, stores it and applies it to every tuning. It cures the clock offset of [Impairments](impairments.md).

```{include} _crystal-calibration/01-principle-measurement-run.md
```

```{include} _crystal-calibration/02-model-storage-use.md
```

```{include} _crystal-calibration/03-badge-bench.md
```

## Further reading

- **Use it:** [rfprobe](../../tests/bench/rfprobe/README.rst): the `probe cal` commands.
- **Go deeper:** [Modulation and coding](../modem/index.md): the receiver tasks the LTE signals serve.
- **Go deeper:** [Tuning](tuning.md): how the LO reaches a frequency and its residual.

<!-- nav-start -->
Previous: [Impairments](impairments.md) · Up: [The radio](index.md) · Next: [Coexistence](coexistence.md)
<!-- nav-end -->
