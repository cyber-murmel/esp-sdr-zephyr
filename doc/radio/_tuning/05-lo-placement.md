## LO placement

### Why the LO sits off the channel

The DC offset, the LO leakage and the 1/f noise sit at the LO ([The radio](../concepts.md#direct-conversion)). Apps that need a clean channel tune the LO beside it and move the channel where they want it in software.

![Schematic of three spectra on a frequency axis, not to scale. First, the LO on the channel: the LO leakage, the DC offset and the 1/f noise lie inside the channel. Second, the LO 4 MHz below the channel: the leakage sits at the LO, the channel 4 MHz above it, clear of the leakage. Third, after a software shift by minus 4 MHz: the channel at DC and the leakage 4 MHz below it.](lo-placement.svg)

*Schematic: an LO 4 MHz below the channel keeps the leakage and the DC offset out of it; a software shift then puts the channel at DC.*

### Offset tuning

The common placement puts the LO 4 MHz below the channel:

- The 16 MS/s ring mixes the stream by -4 MHz, a quarter of its rate, which brings the channel to DC ([Gapless receive](../../samples/rings.md)).
- The LO leakage, the DC offset and the 1/f noise then stay out of the channel.
- The LO is whole MHz plus a kHz PLL offset. A rotation of the output removes the rest, so the center is exact to the Hz, after the crystal correction.

### Placement per app

| App or driver | LO | Effect | Details |
|---|---|---|---|
| IEEE 802.15.4 driver | 4 MHz below the channel | its leakage and the DC offset stay out of the band | [IEEE 802.15.4](../../modem/ieee802154.md) |
| osmosdr, offset tuning (default, `SET_OPTIONS` bit 0) | 4 MHz below the center, the ring mixes the stream down | the leakage and the 1/f noise stay out of the band; the center exact to the Hz | [osmosdr](../../../apps/osmosdr/README.rst) |
| ubertooth | 4 MHz below the wanted channel | the channel at DC in the stream | [ubertooth internals](../../apps/ubertooth-internals.md) |
| micropython snapshots on the VIEWE S31 board | 5 MHz below the center | out of the band with the receiver's DC and its noise | [micropython](../../../apps/micropython/README.rst) |
| osmosdr serial (paced receive) | on the center: no offset tuning | the LO leakage stays at the center | [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) |
| chancap | between two channels (filter bank) or off the grid's center (decimator bank) | the leakage falls on a channel edge | [Channelizer](../../modem/channelizer.md) |

