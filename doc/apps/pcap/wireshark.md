# Wireshark

<!-- nav-start -->
Previous: [pcap reference](index.md) · Up: [pcap reference](index.md) · Next: [Every channel of a wideband stream](wideband.md)
<!-- nav-end -->

Part of the reference of [pcap](../../../apps/pcap/README.rst); the other pages are [Every channel of a wideband stream](wideband.md).

## Wireshark

### Installing

`tools/esdr_pcap.py` is a Wireshark extcap and a standalone tool (pyusb). Link it into
Wireshark's personal extcap folder and the dissector into its personal Lua plugins (Help > About >
Folders shows both; on Linux typically `~/.local/lib/wireshark/extcap` and
`~/.local/lib/wireshark/plugins`):

```console
ln -s $PWD/esp-sdr-zephyr/apps/pcap/tools/esdr_pcap.py ~/.local/lib/wireshark/extcap/
ln -s $PWD/esp-sdr-zephyr/apps/pcap/tools/esdr_burst.lua ~/.local/lib/wireshark/plugins/
```

### Capturing

- Every badge is then an interface `esdr-pcap-<serial>`.
- Its dialog sets the mode, the frequencies, the gain (automatic: the C6's gain servo in the
  survey, gain 60 on the channel), the survey's rate, the channelizer, the C6's gapless threshold
  and windows, the width sorting and the decoders.
- The extcap sends the options as requests, then copies bulk IN in whole pcapng blocks
  (resynchronising after a torn read) until Wireshark stops it.
- `tools/esdr_burst.lua` dissects the burst record (`esdr_burst.*`). It reads by the record's
  header length, so later versions with more fields still parse.

### Without Wireshark

```console
esdr_pcap.py --list
esdr_pcap.py -w capture.pcapng --mode channel --channel-freq 2402
esdr_pcap.py -w - | wireshark -k -i -
```

<!-- nav-start -->
Previous: [pcap reference](index.md) · Up: [pcap reference](index.md) · Next: [Every channel of a wideband stream](wideband.md)
<!-- nav-end -->
