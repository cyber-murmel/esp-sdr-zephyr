## Regression tests

### Scenarios and ids

Four scenarios, all pytest through twister's harness. Three use two boards, each with its own pair
of images; `vrt_49_2` is one board and the host:

| Scenario | Boards | What it checks |
|---|---|---|
| [`tests/regression/ieee802154_link`](#ieee802154_link) | C6, S3 | 802.15.4 frames between the C6's native radio and the S3's software radio |
| [`tests/regression/lo_tuning`](#lo_tuning) | S3, C6 | tones from the S3 to the C6 at overlapping LO frequencies, through the 5/6 divider and directly tuned; guards the transmit divider and `-ERANGE` |
| [`tests/regression/stream_gapless`](#stream_gapless) | C6, C5 | a tone streamed between the C6 and the C5 through a coax link, both ways, with no gap in the recording |
| [`tests/regression/vrt_49_2`](#vrt_49_2) | S31 CoreBoard, the host | `apps/vrt_49_2` over Ethernet, RF off: `vrt_udp` receive and `vrt_tx` and the SoapySDR module's TX stream clean at 20 MS/s, the one-socket receive/transmit/receive cycles, busy both ways, the module's probe and its one device with two streams; receive at 80 MS/s (4+4 bit items) with `vrt_udp` and the module, rate switches 20 <-> 80, on the SMP image (the one core image has no 80 MS/s mode: the scenario asserts its refusal) |

- Each has three ids: `regression.esp_sdr.<test>.c6` and `.s3` only build the two images
  (`build_only`).
- `regression.esp_sdr.<test>` runs `pytest/` on both boards (`required_devices` and
  `required_applications`).
- `stream_gapless` has the C6 and two C5 images: `.c5`, the receive paced by the CPU through the
  IQ estimator, and `.c5_diag`, from the diagnostic-bus ring.
- It has a scenario for each: `regression.esp_sdr.stream_gapless.c6_c5` and `.c6_c5_diag`.

### Running

Run them with both boards attached:

```
esp-sdr-zephyr/scripts/run-regression-tests.sh -O <output dir>
```

- For each scenario the script builds the two images (the scenario id builds none of its own),
  puts them on the boards and runs the tests, a few minutes in all.
- `-s regression.esp_sdr.lo_tuning` picks one.
- A relative `-O` is relative to the repository root.
- What is specific to a desk is in `tests/regression/hardware-map.yaml`: change the serial
  numbers for another desk. The radio levels of `lo_tuning` are the exception
  ([Setup and analysis](#setup-and-analysis)).

### Twister harness

Four pieces make twister cope with these two boards.

#### twister-flash.py

- `scripts/twister-flash.py` is passed as `--flash-command`. Twister calls it once per board with
  that board's build directory and its id from the map.
- An MCUboot image (the S3) goes on with `west dfu -s <id>`, anything else with `west flash` to
  the port of that id.
- Twister's own `west flash` (esptool) cannot reset an S3 whose app owns the USB OTG port.
- Both boards flash at once.
- Afterwards `/tmp/esp-sdr-tty/<id>` points at the board's port, found by serial number alone.
- The map names the S3's port by this link, because its `/dev/serial/by-id` name carries the USB
  product string of whichever scenario's image is on it.

#### flash_before

`flash_before: true` in the map opens the console after the flash, because the C6 resets when its
port is opened, and the S3's port goes away and comes back during the DFU update.

#### pytest_dut_scope and timeouts

`pytest_dut_scope: module` and a generous `timeout` in each scenario: both boards are flashed once
for all tests, and the flashing counts against the timeout.

#### conftest Ctrl-C

- `tests/regression/conftest.py` presses Ctrl-C on each shell before twister looks for the
  prompt.
- Twister presses Enter with a bare LF, which a Zephyr shell swallows after a CR (`process_nl()`
  in `subsys/shell/shell.c`), and `west dfu` ends its lines with CR LF. So the S3 would never
  show a prompt.
- Pytest loads this conftest for both scenarios because twister runs it from its own working
  directory (the repository root with the script). With no pytest ini file in the tree, that
  directory becomes pytest's rootdir.

### -Werror and the CDC-ACM log

- Twister compiles with `-Werror`; a plain `west build` does not.
- With CDC-ACM as console and shell, `usbd_cdc_acm.c` turns its own logging off with a
  `#warning`, which is fatal under twister.
- Every S3 app with a CDC-ACM shell therefore sets `CONFIG_USBD_CDC_ACM_LOG_LEVEL_OFF=y` itself.

### ieee802154_link

#### Build

`tests/regression/ieee802154_link` builds `tests/bench/wpan` from its own directory.

- `src/main.c` is built by path, and `APPLICATION_CONFIG_DIR` and `KCONFIG_ROOT` point Zephyr's
  config lookup there. So `prj.conf`, `socs/`, `boards/`, `Kconfig` and the placement rules
  (`place.h`) are the app's own and cannot drift.
- Only `sysbuild.conf` is a copy, because sysbuild looks it up before the image's
  `CMakeLists.txt` runs.

#### What passes

- On channels 11, 15, 20 and 25, in both directions, 100 test frames of 100 bytes at 5 ms spacing.
- Every frame the transmitter completed must arrive, none corrupt or twice.
- A transmitter may fail up to 3 of the 100 itself. The S3's DAC generator fills a block late
  about once in 400 frames and cuts the frame (`-EIO`), and the C6 now and then reports a tx error
  of its own.
- That is not a receive loss, which is what the test is for, so it is bounded loosely and the
  receiver is held to what the transmitter reports as sent.
- The ACK check sends 20 frames with an ACK request from the S3 to the C6 and allows 2 to fail or
  go unanswered.
- When a check fails, the message carries `wpan status` of both boards.

#### Other desks: DevKitC and chip antenna

- `regression.esp_sdr.ieee802154_link.devkit` runs the same tests with an ESP32-S3-DevKitC
  (N16R8) in place of the XIAO S3 (`.s3_devkit` builds its image, `tests/bench/wpan/boards/` gives it
  the 8 MB PSRAM overlay) and the C6 on its chip antenna (`.c6_chip`).
- The XIAO C6's RF switch is driven only by the board's `board.c` with
  `CONFIG_XIAO_ESP32C6_EXT_ANTENNA`; without it the radio is nearly deaf (LQI 5-7). `.c6_chip` sets
  `CONFIG_XIAO_ESP32C6_EXT_ANTENNA=n` and `CONFIG_WPAN_C6_CHIP_ANTENNA=y`, so that `tests/bench/wpan`
  powers the switch and selects the chip antenna itself.
- First run, 2026-11-23, the two boards side by side on the desk: the sniffer cases, the ACK case
  and every C6 to DevKitC direction passed; DevKitC to C6 lost 7, 1, 0 and 2 of 100 frames on
  channels 11, 15, 20 and 25 (RSSI -67 to -78 dBm). By hand, 7 to 12 % of the 111-byte frames
  and about 3 % of 31-byte ones, at 5 or 10 ms spacing, with the sniffer built in or out. So it
  is this desk's radio link, which `test_frames_both_ways_no_loss` allows nothing for: its
  limits come from the XIAO S3 desk with coax.
- The DevKitC has its own entry in `hardware-map.yaml`. To run only this scenario:

```
esp-sdr-zephyr/scripts/run-regression-tests.sh -O <output dir> \
    -s regression.esp_sdr.ieee802154_link.devkit
```

#### Sniffer case

`pytest/test_sniffer.py` runs in both pytest scenarios, in either order relative to `test_interop.py`.

- On channel 15 one board sniffs (`sniffer start`) while the other sends 100 frames of 20 bytes,
  10 ms apart; then the roles swap.
- Every capture line must parse with the Wireshark extcap's own code
  (`tests/bench/wpan/tools/wpan_sniffer.py`), which also builds a pcap in pytest's tmp dir; with `tshark`
  installed every frame's FCS must be ok.
- The capture holds every test frame the sniffer's `wpan status` counted, and `sniffer stats` has
  `drop=0` and `enq` equal to the frames captured.
- The transmitter may fail 3 frames, as above.
- Afterwards both radios are back to `wpan on`, promiscuous mode off and their addresses.

#### Bugs it guards against

The test guards against the two bugs that only ever showed as lost frames between real boards,
frames the sender had sent that never arrived:

- the Wi-Fi MAC interrupt inside the ring
  ([Gapless receive](../../samples/rings-s3.md#interrupts-inside-the-ring));
- the sample ring generation race (`lib/ieee802154/ieee154_esp_sdr.c`).

#### interop.py by hand

`tests/bench/wpan/tools/interop.py --native <C6> --sdr <S3> --channels 11,15,20,25` runs a similar
exchange by hand. It has its own defaults (200 frames of 16 bytes, 10 ms apart) and, when a
direction fails completely, the I/Q inversion fallbacks.
