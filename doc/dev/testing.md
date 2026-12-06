# Testing

<!-- nav-start -->
Previous: [wpan sniffer measurements](wpan-sniffer-measurements.md) · Up: [Reference](index.md) · Next: [Testing: unit tests](testing-unit.md)
<!-- nav-end -->

Every pass/fail test of the image is a twister test. All but the S3 variant of
`esp_sdr_rx_api` and `esp_sdr_chancap_api` also run end to end under twister; those two are
deployed by hand ([ESP32-S3](testing-integration.md#esp32-s3)). The Python tools have host tests of their own (pytest).

This page goes from the tests that need no board to those that need two, then to CI and the
measuring tools that are not gates. [Code placement](code-placement.md) describes the placement
tools that the lints and the build report check.

## Test tiers

| Tier | Where | Runs on | Scope |
| --- | --- | --- | --- |
| [Unit](testing-unit.md#unit-tests) | `tests/unit/` | host (`native_sim/native/64`), no board | portable code as ztest suites |
| [Host](testing-host.md#host-tests) | `tests/host/` | host (CPython), no board | the Python tools that run in builds and CI, and the host tools of the apps |
| [Integration](testing-integration.md#integration-tests) | `tests/integration/` | one real board | ztest on the radio itself |
| [Regression](testing-regression.md#regression-tests) | `tests/regression/` | two real boards, or one board and the host | pytest through twister's harness |
| [Bench](testing-bench.md#the-apps) | `tests/bench/` | one or two real boards | measuring and bring-up apps, built in CI, not a gate |
| [Smoke](testing-ci.md#smoke-tests) | `apps/*/sample.yaml`, `samples/*/sample.yaml` | build, and one board | every app builds; boot checks on the board |

The MCH2022 badge's FPGA gateware has simulations of its own, run with pytest in `gateware/`
([MCH2022 badge](../apps/mch2022.md#building-and-loading)).

The page has these subpages:

- [Testing: unit tests](testing-unit.md): the unit test suites, running them, UBSan, coverage and the sweep tables.
- [Testing: host tests](testing-host.md): the host tests of the Python tools (pytest).
- [Testing: integration tests](testing-integration.md): the hardware integration suites, ids, deploying per board and the run times and checks.
- [Testing: regression tests](testing-regression.md): the regression scenarios, the twister harness, ieee802154_link, stream_gapless, lo_tuning and vrt_49_2.
- [Testing: bench apps](testing-bench.md): `tests/bench/`, the measurement and bring-up apps that is built in CI but no gate and not released.
- [Testing: smoke tests, CI and other tools](testing-ci.md): the smoke tests, CI, the git hooks and the measuring tools that are not gates.

```{toctree}
:maxdepth: 1
:hidden:

testing-unit
testing-host
testing-integration
testing-regression
testing-bench
testing-ci
```

<!-- nav-start -->
Previous: [wpan sniffer measurements](wpan-sniffer-measurements.md) · Up: [Reference](index.md) · Next: [Testing: unit tests](testing-unit.md)
<!-- nav-end -->
