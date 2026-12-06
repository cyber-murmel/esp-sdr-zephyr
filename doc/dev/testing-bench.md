# Testing: bench apps

<!-- nav-start -->
Previous: [Testing: regression tests](testing-regression.md) · Up: [Testing](testing.md) · Next: [Testing: smoke tests, CI and other tools](testing-ci.md)
<!-- nav-end -->

This page lists the apps in `tests/bench/`, which measure and bring up boards on the bench. They are no gate: nothing in them passes or fails a release. Read it when you need a measuring tool. It belongs to [Testing](testing.md).

## What it is

- Each directory is a Zephyr application with a `sample.yaml`. Twister builds all of them in CI
  (`build_only`), so they keep compiling. Two are also the board under test of a regression test:
  `rfprobe` in `lo_tuning` and `wpan` in `ieee802154_link` ([Testing: regression tests](testing-regression.md)).
  The others only build.
- They are not released: the images of a release come from `apps/` only, and the
  [Web flasher](../apps/flasher.md) does not list these. Build one yourself as its README says.
- Their host tools sit in `tests/bench/<app>/tools/`, next to the app. The release's tools
  tarball carries them: the C program `udp_tx` in `bin/`, the Python tools as files in their
  directory layout (`nix/tools-readme.txt`).

## The apps

| Directory | Chips | What it measures | Docs |
| --- | --- | --- | --- |
| `rfprobe` | ESP32-S3, C6, C5, S31 | The radio itself: tuning, tones, registers; the analysis runs in `tools/rfprobe.py` | [README](../../tests/bench/rfprobe/README.rst), [reference](../apps/rfprobe/index.md) |
| `rxbench` | ESP32-S31 | How fast UDP reaches the gigabit Ethernet through the MAC driver's receive hook; host sender `tools/udp_tx.c` | [README](../../tests/bench/rxbench/README.rst) |
| `ptp_chain` | ESP32-S31 | The offset between the IEEE 1588 clocks of two boards on a direct link, from MAC timestamps | [README](../../tests/bench/ptp_chain/README.rst) |
| `wpan` | ESP32-C6 | An IEEE 802.15.4 test shell and sniffer; `tools/` has the interop run and the Wireshark extcap | [README](../../tests/bench/wpan/README.rst) |
| `c6_selftest` | ESP32-C6 on the ESP32-P4-Function-EV-Board | That the C6's ESP-IDF bootloader starts a Zephyr image; no README | `sample.yaml` |

`rfprobe` and `wpan` also run as [multiapp](../../apps/multiapp/README.rst) extensions, built from
the same sources.

## Against the other tiers

| Tier | Difference to `tests/bench/` |
| --- | --- |
| [Unit](testing-unit.md) | Host only, ztest, pass/fail. Bench apps need a board. |
| [Integration](testing-integration.md) | ztest on one board, pass/fail. Bench apps reports numbers a person reads. |
| [Regression](testing-regression.md) | Twister runs it on boards and pytest decides. A regression test decides pass or fail; of the bench apps only `rfprobe` and `wpan` serve as the board under test. |
| [Host](testing-host.md) | The Python tools' own tests; some of them test the bench tools, not the app. |
| `samples/` | Code to copy, one API each ([Code samples](../apps/index.md#code-samples)). Bench apps measures. |

<!-- nav-start -->
Previous: [Testing: regression tests](testing-regression.md) · Up: [Testing](testing.md) · Next: [Testing: smoke tests, CI and other tools](testing-ci.md)
<!-- nav-end -->
