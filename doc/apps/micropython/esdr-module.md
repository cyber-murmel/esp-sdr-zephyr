# The esdr module and bench scripts

<!-- nav-start -->
Previous: [GRC blocks and packet flowgraphs](grc-blocks.md) · Up: [micropython reference](index.md) · Next: [Bundled apps: Data link and Pcap](apps-datalink-pcap.md)
<!-- nav-end -->

Part of the reference of [micropython](../../../apps/micropython/README.rst); the other pages are [Launcher and apps](launcher.md), [GRC blocks and packet flowgraphs](grc-blocks.md), [Bundled apps: Data link and Pcap](apps-datalink-pcap.md), [Bundled apps: Scan](apps-scan.md), [Boards: ESP32-C5 coordinator and badges](boards-c5-badges.md), [Boards: VIEWE ESP32-S31](boards-s31.md).

## The esdr module

The C side of the `esdr` module, used by the stand-ins and useful on its own.

### Radio and receive

| Area | Calls | Notes |
| --- | --- | --- |
| Radio | `init()`, `tune()`, `rx_gain()`, `rx_bandwidth()`, `channel_bw()`, `tx_lpf()`, `temp()` | `channel_bw()` and `tx_lpf()` set the analog filters; `temp()` reads the radio chip's die temperature |
| Capture | `rx_start()` / `rx_wait()` / `rx_stop()` / `rx_stats()`, `rx_latest()`, `BURST_RATES` | capture into a buffer, int16 I/Q; `rx_latest()` gives the newest samples, for displays |
| Capture into a ring | `rx_start(wrap=True)`, `rx_count()` | capture into a ring |
| Packet rates (S3) | `PACKET_RATES` | 4 and 2 MS/s from the ring's every fourth pair, no filter, for packet captures; empty without `CONFIG_ESP_SDR_RING_BOX4` |

### Transmit and conversion

| Area | Calls | Notes |
| --- | --- | --- |
| Transmit | `tx_start()` / `tx_gen()` / `tx_scale()` / `tx_wait()` / `tx_stop()` / `tx_stats()`, `tx_loop()` / `tx_period()`, `tx_gain_max()` | transmit a generated signal or int16 I/Q from a buffer; `tx_loop()` / `tx_period()` loop one period at the DAC rate |
| Conversion and drawing | `sc16_to_fc32()`, `fc32_to_sc16()`, `psd()`, the drawing helpers | `stretch()` on every port |

### Packets and apps

| Area | Calls | Notes |
| --- | --- | --- |
| Packet modem | `fsk_rx_init()` / `fsk_rx()` / `fsk_rx_reset()` / `fsk_rx_state()`, `fsk_mod()` | `cmod/esdr_link.c` |
| Pcap | `pcap_new()` / `pcap_tune()` / `pcap_feed()` / `pcap_flush()` / `pcap_stats()`, `pcap_dissect()`, `pcapng_head()` / `pcapng_epb()` | the Pcap app's capture and file (`cmod/esdr_pcap.c`); `pcap_dissect()` gives the table's fields of a packet (`cmod/esdr_pcap_dissect.c`: `pcap_view.py`'s dissector in C) |
| Pcap engine | `pcap_start()` / `pcap_take()` / `pcap_take_pkts()` / `pcap_pending()` / `pcap_stop()`; `PCAP_RING_MIN` on the P4 | on the S3 in multiapp, the S31 and the P4 |
| Scan | `scan_hop()` / `scan_start()` / `scan_wait()` / `scan_q8()`, `RADIO` | the Scan app's |

### System and calibration

| Area | Calls | Notes |
| --- | --- | --- |
| Crystal calibration | `lte_detect()`, `iq_power()` | the LTE crystal calibration's estimator on a capture (`cmod/esdr_lte.c`). The frozen `ltecal` module measures the radio's crystal with it, keeps the record in `/FLASH:/esdr_cal.bin` and sends it to the radio again whenever an app starts it ([Crystal calibration](../../radio/crystal-calibration.md)) |
| Volumes | `claim()` / `release()`, `sd_info()` | `claim()` takes a volume away from USB while writing |
| System | `shell()`, `crash()`, `reset_reason()` | `shell()` runs Zephyr shell commands, such as `usj` and `mcuboot confirm`; `crash()` and `reset_reason()` tell why the board last restarted |
| Launcher | `next_app()`, `home()` | the app the next soft reset starts, whether the knob ended the app |

### Other ports' modules

| Port | Module | Calls of its own |
| --- | --- | --- |
| ESP32-C5 | `cmod/esdr_c5.c`; its docstring lists it | the radio part for packet flowgraphs, `rx_lsb()`, `fsk_frames()` and `first_start()` |
| WHY2025 and MCH2022 badges | `cmod/esdr_radio.c`; its docstring lists it | the same calls for a radio behind a link or capturing snapshots, `radio_state()`, the triggered snapshots (`trig_start()`, `trig_get()`, `channelize()`, `fb_image()`) |
| The WHY2025 badge's P4 | `cmod/esdr_radio.c` | the gapless stream and its channelizer (`gapless_start()`, `chan_power()`, `chan_bursts()`, `chan_spectrum()`) and `usb_to_c6()` |

## Bench scripts

`tools/bench/` holds scripts for boards on the desk, run by `tools/bench/bench.py PORT
SCRIPT [NAME=VALUE ...]`. The settings go in front of the script; each run starts with a soft
reset.

```console
tools/bench/bench.py /dev/ttyUSB0 egg_sliders.py EGG='"bursts"' SECS=10 SLIDERS=0
tools/bench/bench.py /dev/ttyACM0 burst_capture.py > burst.txt
tools/bench/burst_analyse.py burst.txt
```

### The scripts

| Script | What it runs and reports |
| --- | --- |
| `egg_sliders.py` | a bundled app (`EGG='"spectrum"'`) for a few seconds, imported as the launcher does, with every slider moved part way through its range (floats, as the knob gives them; `SLIDERS=0`: none, a smoke run), and the frames its bands drew |
| `waterfall_grid.py` | the Waterfall egg's picture through a retune and back, every rate of its chooser, the grid's spacings and what a redraw costs (`HOLD=1`: also that what is on the air stays on its frequency) |
| `datalink_auto.py` | the Data link egg in auto mode on two boards at once (start both), then the node's counters: `acked` against `msgs` |
| `trig_snapshots.py` | triggered snapshots (the WHY2025 and MCH2022 badges), channelized: how many came, how many broke, what `channelize()` costs; with `F2` also how many come per half second after retuning there and back |
| `burst_capture.py`, then `burst_analyse.py` | `burst_capture.py` on one board while another sends bursts, then `burst_analyse.py` on its output on the host: the envelope, where the burst lies, its frequency and what the Data link's GFSK receiver decodes (it found truncated bursts and a DC tracker that followed the signal) |

<!-- nav-start -->
Previous: [GRC blocks and packet flowgraphs](grc-blocks.md) · Up: [micropython reference](index.md) · Next: [Bundled apps: Data link and Pcap](apps-datalink-pcap.md)
<!-- nav-end -->
