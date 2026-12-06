# Every channel of a wideband stream

<!-- nav-start -->
Previous: [Wireshark](wireshark.md) · Up: [pcap reference](index.md) · Next: [pcap internals](../pcap-internals.md)
<!-- nav-end -->

Write one pcapng with every Bluetooth LE and 802.15.4 channel of a 20 MS/s stream, on the host. You need a stream from osmosdr on an ESP32-S31, or a recording of one, and the dev shell.

## Goal

`tools/esdr_gr_pcap.py` writes the same records as the [pcap](../../../apps/pcap/README.rst) app, for every channel of the stream at once. The stream comes from [osmosdr](../../../apps/osmosdr/doc/s31.rst) (an ESP32-S31, through the esdr SoapySDR module) or from a recording of one.

## Before you start

- Enter the dev shell: its `python3` (`default.nix`) has GNU Radio and the SoapySDR module.
- A stream of 20 MS/s never holds two channels 24 MHz or more apart, advertising channels 37 and 38 among them.
- Have a 20 MS/s stream, or record one with `esdr_usb` (below).
- Pick a center. The default, 2409 MHz, holds advertising channel 37, data channels 0 to 6 and 802.15.4 channels 11 to 13, none of them at DC.

## Steps

1. Capture live into a file, or into Wireshark:

   ```console
   python3 esp-sdr-zephyr/apps/pcap/tools/esdr_gr_pcap.py -f 2409M -w capture.pcapng
   python3 esp-sdr-zephyr/apps/pcap/tools/esdr_gr_pcap.py -f 2409M -w - | wireshark -k -i -
   ```

2. Or record the stream once and decode the recording:

   ```console
   esdr_usb rx -f 2409000000 -r 20000000 -t 10 -o rec.cs8
   python3 esp-sdr-zephyr/apps/pcap/tools/esdr_gr_pcap.py --file rec.cs8 -f 2409M -w rec.pcapng
   ```

3. Add `--no-merge` to write what each channel saw, and `--edge` to narrow the band.

The generic analysis runs up to `--analyses` times a second (1000). The other bursts go out as their detector's numbers.

:::{dropdown} What the tool does with the channels
GNU Radio cuts each Bluetooth LE and 802.15.4 channel within 8 MHz of the center out of the stream. Each channel gets a frequency translating filter (4 MS/s, flat to 1 MHz, 50 dB down from 1.6 MHz).

Each channel goes through this app's detector and decoders: the Pcap egg's capture core (`apps/micropython/cmod/esdr_pcap_core.c`). It is built with the host compiler on the first run and cached in `$XDG_CACHE_HOME/esdr-pcap`.

What the channels see of each other is sorted out before the write:

- an access address a CONNECT_IND taught one channel is followed on all of them;
- a burst record of a packet another channel decoded goes: the two grids' channels are 1 MHz apart where they meet, and an 802.15.4 frame reaches into channels 3 MHz away;
- of two channels' records of one signal (at one frequency, or between them from the same moment) the one nearest its channel's center stays, the stronger where neither was analyzed;
- a wide signal (Wi-Fi) becomes one wideband record over its span and time.

A weak wide signal lifts the channels it covers over their floors unevenly and in pieces of some 30 us. Records that three channels, or two far apart, start at once open it. The pieces within its span join it until it has been quiet for 100 us.
:::

## Check

The first run builds the capture core. Each value below is {term}`measured` (M); the log is in [pcap internals](../pcap-internals.md):

- Ten channels kept up with the stream, with no gap and nothing dropped in 30 s (M).
- At 2427 MHz, 30 s gave 3868 Bluetooth LE packets on advertising channel 38, every CRC good (M).
- In the same run, 92 frames of the 802.15.4 network on channel 15 came, Thread MLE and ZigBee among them (M).
- On a recording the same ten channels decode 1.8 times as fast as the stream comes (M).
- GNU Radio's filters take most of the time of that decode, each on a core of its own (M).

The channels closed 127 000 bursts, which went out as 16 962 records:

| Class | Records | Grade |
| --- | --- | --- |
| wideband (Wi-Fi) | 12 222 | M |
| unknown | 3763 | M |
| CW | 629 | M |
| 2-FSK | 318 | M |
| OOK | 29 | M |
| BPSK | 1 | M |

## Troubleshooting

- **Symptom:** a channel in the outer 2 MHz shows signals that are not on its frequency. **Cause:** that edge may show what the analog low-pass lets through from beyond 10 MHz, folded. **Fix:** narrow the band with `--edge`.

## Further reading

- **Use it:** [pcap](../../../apps/pcap/README.rst): the app whose records this tool writes.
- **Go deeper:** [Burst gating and detection](../../modem/burst-gating.md): detectors, classification and decoders.
- **Look up:** [osmosdr on the ESP32-S31](../../../apps/osmosdr/doc/s31.rst): the source of the 20 MS/s stream.

<!-- nav-start -->
Previous: [Wireshark](wireshark.md) · Up: [pcap reference](index.md) · Next: [pcap internals](../pcap-internals.md)
<!-- nav-end -->
