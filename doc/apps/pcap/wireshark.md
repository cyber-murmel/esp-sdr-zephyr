# Wireshark

<!-- nav-start -->
Previous: [pcap reference](index.md) · Up: [pcap reference](index.md) · Next: [Every channel of a wideband stream](wideband.md)
<!-- nav-end -->

Capture the pcap app's stream in Wireshark, or write it to a file without Wireshark. You need a badge running the pcap app, Wireshark with extcap support and the repository checkout.

## Goal

`tools/esdr_pcap.py` is a Wireshark extcap and a standalone tool (pyusb). It reads the app's pcapng stream from USB. The dissector `tools/esdr_burst.lua` shows the burst records in Wireshark.

## Before you start

- Flash the badge with the [pcap](../../../apps/pcap/README.rst) app.
- Find Wireshark's personal folders: Help > About > Folders shows both.
- On Linux they are typically `~/.local/lib/wireshark/extcap` and `~/.local/lib/wireshark/plugins`.

## Steps

1. Link the tool into the extcap folder and the dissector into the Lua plugins folder:

   ```console
   ln -s $PWD/esp-sdr-zephyr/apps/pcap/tools/esdr_pcap.py ~/.local/lib/wireshark/extcap/
   ln -s $PWD/esp-sdr-zephyr/apps/pcap/tools/esdr_burst.lua ~/.local/lib/wireshark/plugins/
   ```

2. Every badge is then an interface `esdr-pcap-<serial>`.
3. Open the interface's dialog and set the options. They are the mode, the frequencies, the gain and the survey's rate.
4. The same dialog sets the channelizer, the C6's gapless threshold and windows, the width sorting and the decoders. The gain is automatic by default: the C6's gain servo in the survey, gain 60 on the channel.
5. Start the capture. The extcap sends the options as requests, then copies bulk IN in whole pcapng blocks, resynchronising after a torn read, until Wireshark stops it.

Without Wireshark, the same tool writes a file or feeds Wireshark through a pipe:

```console
esdr_pcap.py --list
esdr_pcap.py -w capture.pcapng --mode channel --channel-freq 2402
esdr_pcap.py -w - | wireshark -k -i -
```

## Check

The dissector shows a burst record as `esdr_burst.*` fields. It reads a record by its header length, so later versions with more fields still parse.

## Further reading

- **Use it:** [pcap](../../../apps/pcap/README.rst): modes, output format and shell.
- **Go deeper:** [Burst gating and detection](../../modem/burst-gating.md): detectors, classification and decoders.

<!-- nav-start -->
Previous: [pcap reference](index.md) · Up: [pcap reference](index.md) · Next: [Every channel of a wideband stream](wideband.md)
<!-- nav-end -->
