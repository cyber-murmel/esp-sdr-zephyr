# Crystal calibration

<!-- nav-start -->
Previous: [Impairments](impairments.md) · Up: [The radio](index.md) · Next: [Coexistence](coexistence.md)
<!-- nav-end -->

This page shows how the library measures a board's crystal error against an LTE base station,
follows it over temperature, stores it and applies it to every tuning. It is the cure for the clock
offset of [Impairments](impairments.md) and closes Part 1.

The measurement uses LTE's synchronization and reference signals;
[Modulation and coding](../modem/index.md) introduces the receiver tasks they serve.

```{include} _crystal-calibration/01-principle-measurement-run.md
```

```{include} _crystal-calibration/02-model-storage-use.md
```

```{include} _crystal-calibration/03-badge-bench.md
```

<!-- nav-start -->
Previous: [Impairments](impairments.md) · Up: [The radio](index.md) · Next: [Coexistence](coexistence.md)
<!-- nav-end -->
