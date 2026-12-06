# Testing: smoke tests, CI and other tools

<!-- nav-start -->
Previous: [Testing: bench apps](testing-bench.md) · Up: [Testing](testing.md) · Next: [Writing the docs](writing.md)
<!-- nav-end -->

This page covers the smoke tests, CI and the other tools that are not gates. Read it when a CI job fails or you add one. It belongs to [Testing](testing.md).

## Smoke tests

### Builds and console boot

- Every app, sample and bench apps builds for its boards (`apps/*/sample.yaml`, `samples/*/sample.yaml`,
  `tests/bench/*/sample.yaml`); `apps/pcap` builds for both P4 boards.
- `samples/capture` also boots on the S3 and the C6 and must print `esp-sdr rx: ready` (console
  harness).
- `apps/multiapp` boots into an app from its file on the FAT volume (pytest,
  `sample.esp_sdr.multiapp.hil`, below).

### multiapp desk checks

Four `sample.esp_sdr.multiapp.*` scenarios check [multiapp](../../apps/multiapp/README.rst) on a
board on the desk. They use `scripts/twister-flash.py` and `tests/regression/hardware-map.yaml`
([Twister harness](testing-regression.md#twister-harness)).

#### hil

`sample.esp_sdr.multiapp.hil` builds the multiapp loader with `hello` as its autostart app
(`apps/multiapp/hil.conf`).

- `scripts/twister-flash.py` puts the image on the S3 with `west dfu` and, because the build has a
  FAT volume image, the volume with `west dfu --storage`.
- `apps/multiapp/pytest/test_multiapp.py` then checks that every app's file is on the volume and
  equals its built-in copy, that the boot ran `hello` from its file, and that hello's commands
  answer, its PSRAM atomics included.
- Through `CONFIG_MULTIAPP_MODULE_TESTS` it also checks calls across modules in PSRAM and internal
  RAM, a device in a module, and calls into the PHY's blobs as a module.

From the repository root, with the S3 attached:

```
west twister -T apps/multiapp -s sample.esp_sdr.multiapp.hil --device-testing \
    --hardware-map tests/regression/hardware-map.yaml \
    --flash-command "$PWD/scripts/twister-flash.py"
```

- About a minute, flashing included.
- It leaves the test image on the board: `west dfu` and `west dfu --storage` of a normal multiapp
  build afterwards.

#### `wifi.hil`

`sample.esp_sdr.multiapp.wifi.hil` is the same with `wifitest` as the autostart app
(`apps/multiapp/hil-wifi.conf`, `pytest/test_wifi.py`).

- The Wi-Fi module loads from its file, on the host's interface.
- `wifi scan` lists access points, so it needs one in range.

#### micropython.hil

`sample.esp_sdr.multiapp.micropython.hil` has `micropython` as the autostart app
(`apps/multiapp/hil-micropython.conf`, `pytest/test_micropython.py`).

- It has no built-in copy, and it takes the CDC-ACM port for its REPL. So the test works through
  that REPL and reaches the host's commands with `esdr.shell()`.
- It boots from its file with only `phy` and `sdr` (the modules it loaded are checked), USB on
  CPU 0, a heap of the spare PSRAM.
- A file is written and read back on `/FLASH:`.
- A ring runs at 250 kS/s with 0 gaps.
- A soft reset keeps the heap, and nothing crashes.
- On a board with a display it also runs `spectrum` from the launcher and checks that it draws
  with the ring gapless.

#### s31.hil

`sample.esp_sdr.multiapp.s31.hil` is the ESP32-S31-Function-CoreBoard-1 in its own configuration,
booting into `osmosdr` (`pytest/test_multiapp_s31.py`). It checks that:

- every file on the volume equals its built-in copy;
- the boot ran `osmosdr` from its file with the vendor class;
- the radio module's IRAM_ATTR code is in internal RAM and the rest in PSRAM;
- the last reset was clean;
- the network host works: DHCP gives an address, MCUmgr over UDP refuses while the gate is closed, answers after
  `mcumgr arm`, moves files of three sizes and refuses a path outside `/FLASH:/`;
- the SSH server works (needs an OpenSSH client): the host key's fingerprint is the one clients see, logins with an
  ed25519 and an ECDSA P-256 key, exec output and status, the interactive shell, unknown and RSA keys and passwords refused,
  fast session cycles, concurrent, killed and idle clients, the key file refused to change while `esdr_usb` streams (skipped
  without that tool), and the host key surviving a reboot;
- MicroPython runs (marker `switches_app`, after all other tests, as the switch reboots the board): the REPL over SSH
  and on the CDC-ACM port, Ctrl-C and Ctrl-D, `esdr.shell()` and the stack rule, flash access from Python refused, a
  calibration request, piped and pasted input; then the board returns to `osmosdr`.

The whole file is 41 tests, all passing on the CoreBoard (2026-11-27). It needs the board's USB HS port J4 on the host through a cable
with VBUS cut, the Ethernet port on a LAN with DHCP and the host on that LAN, and its hardware map
entry (id `<USB serial>`, the board on this desk). The same command with
`-s sample.esp_sdr.multiapp.s31.hil` runs it; it leaves the board as it should be.

## Continuous integration <!-- term-ok -->

### Boards and jobs

`.github/workflows/build.yml` runs on every push and pull request. It builds every app and test
for each board it allows, one job per board:

| Board | Chip |
|---|---|
| `xiao_esp32s3/esp32s3/procpu` | ESP32-S3 |
| `communicator_badge/esp32s3/procpu` | ESP32-S3 |
| `xiao_esp32c6/esp32c6/hpcore` | ESP32-C6 |
| `why2025_badge/esp32c6/hpcore` with `why2025_badge/esp32p4/hpcore` | ESP32-C6 and ESP32-P4 |
| `waveshare_esp32c5_zero/esp32c5/hpcore` | ESP32-C5 |
| `esp32s31_function_coreboard/esp32s31/hpcore` | ESP32-S31 |
| `ues31s043h800v480c_u/esp32s31/hpcore` | ESP32-S31 |
| `mch2022/esp32/procpu` | ESP32 |
| `mch2022_rp2040/rp2040` | RP2040 |

- It also builds and runs the unit tests on `native_sim` and `native_sim/native/64`.
- A GitHub runner has no boards, so the integration and regression tests and the console smoke
  test are only built there; run them on the desk as above.
- The "SoapySDR module" job also runs the host side of the transmit stream, all on the loopback: the
  module's `loopback_test.sh` (the VRT link against `vrt_sim`, the transmit stream against `tx_fake`,
  about 11 minutes, most of it fixed waits and run times; it also runs the half duplex image's cases, `vrt_sim -H` with `soapy_hdx`: detection, receive, the two streams in one device, simultaneous activation, bursts, the subscription let go of, busy) and `make -C tests/host/vrt_49_2 test`
  (the sender's unit test under AddressSanitizer and UBSan, and `vrt_tx` against `tx_fake`, about 2 minutes).
  `vrt_sim` compiles libvrt in, fetched at the revision `west.yml` pins. `MS40=info` is set there: the 40 MS/s
  cases (receive and transmit) are run and reported but never fail the job, since a shared runner stalls
  a thread for milliseconds now and then and such a case fails about one run in 30 even on a quiet host.
  Run locally without it, they are strict. The job's limit is 30 minutes.
- The twister reports of each job are kept as artifacts.

### Workspace and caches

- `.github/actions/zephyr-setup` sets up each job's workspace, SDK and ccache as Zephyr's own setup
  action does, and caches the blobs too.
- It leaves out Zephyr's compliance requirements: nothing here runs them, and one comes from
  codeberg.org, which timed out under a dozen parallel jobs.
- Only pushes to main save caches; branches, tags and pull requests restore main's.

### Coverage reports

- The unit test job also measures code coverage ([Coverage](testing-unit.md#coverage)): its summary page shows a
  table per source file, and the `coverage` artifact holds gcovr's HTML report.
- The "Host tools" job runs the host tests under coverage the same way: a table on its summary
  page, the HTML report in `host-coverage`.

### The site and the release

- The built site is in `doc/_build_sphinx/html`, with the API reference in its `doxygen/` folder.
  CI builds it with warnings as errors (`SPHINXOPTS=-W`) and publishes it.
- The build also makes the logo's favicon and PNG formats from `doc/logo/logo.svg`
  (`doc/logo/logo.py`), which needs `rsvg-convert` (librsvg; the nix dev shell has it).
- A tag `v<VERSION>` makes a GitHub release. `.github/workflows/release.yml` builds every image
  `default.nix` builds, with Nix, plus the host tools and the gateware (`releaseExtras`). The web
  flasher serves the images.

### Git hooks

`.pre-commit-config.yaml` runs the same checks locally with [pre-commit](https://pre-commit.com)
(in the nix shell); `pre-commit install` once sets up both hooks. Each check runs only when its
files are staged or pushed:

| Hook | Check | When |
| --- | --- | --- |
| `svd2md` | the register pages match `doc/registers/*.svd` | commit |
| `svdmerge` | those SVDs merge into Espressif's | commit |
| `host-tests` | the host tests of the Python tools, with coverage | commit |
| `soapy` | the SoapySDR module builds (in `build-soapy/`) | commit |
| `docs` | Doxygen and Sphinx with warnings as errors | push |
| `unit-tests` | twister on `native_sim/native/64` (the shell has no 32-bit glibc) | push |
| `build-boards` | twister `--build-only` for the boards | by hand |

- `pre-commit run --hook-stage manual <hook> --all-files` runs one on demand; `build-boards` only
  runs this way.
- `SKIP=<hook>[,<hook>] git commit` (or `git push`) skips some, for example offline.
- `docs` fetches Zephyr's intersphinx inventory, and `svdmerge` downloads Espressif's SVDs into
  `.cache/esp-sdr-zephyr/svd` in the west workspace the first time.

## Other tools

Measuring tools, not pass/fail gates; the sweep tables are under [Sweep tables](testing-unit.md#sweep-tables):

- `scripts/place/`: where code and data went and how hot it is: the build report, `place_diff.py`,
  `prof_map.py`, `hot_text.py` and `icache.py` ([Code placement](code-placement.md#tools)).
- `tests/bench/rfprobe` and its `tools/rfprobe.py`: LO pair sweeps with a tone between two boards, raw
  PLL sweeps, PLL register scans, analog register dumps and diffs, the receive noise floor.
- `tests/bench/wpan/tools/interop.py` and `iq_dump.py`: two-board interop runs and raw captures.
- The pcap bench check: `apps/pcap/tools/esdr_pcap.py -w` on the badge, then tshark, with 802.15.4 from
  `tests/bench/wpan` on an S3 (`wpan on`, `wpan set chan 25`, `wpan tx 400 20 20`). The test frames'
  bytes follow from their counter, so every wrong symbol shows.

The other pages of this set: [Testing: unit tests](testing-unit.md), [Testing: host tests](testing-host.md), [Testing: integration tests](testing-integration.md), [Testing: regression tests](testing-regression.md) and [Testing: bench apps](testing-bench.md).

<!-- nav-start -->
Previous: [Testing: bench apps](testing-bench.md) · Up: [Testing](testing.md) · Next: [Writing the docs](writing.md)
<!-- nav-end -->
