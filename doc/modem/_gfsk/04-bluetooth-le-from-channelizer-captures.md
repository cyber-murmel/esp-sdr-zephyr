## Bluetooth LE from channelizer captures

`tools/ble_pcap.py` of [chancap](../../../apps/chancap/README.rst) decodes the captures of the BLE
grid ([Channelizer](../channelizer.md)) on the host:

- it demodulates LE 1M;
- it finds the advertising access address, or the one given with `--aa`, with `--crc-init`;
- it dewhitens with the channel's index;
- it checks the CRC, using `apps/ubertooth/tools/le_ref.py` for the link layer bits.

The output (link type and radio header fields) and the command lines are in the chancap README.

