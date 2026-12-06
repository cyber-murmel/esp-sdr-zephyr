# Modulation and coding

<!-- nav-start -->
Previous: [Host transports](../samples/transports.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Receiver tasks](receiver-tasks.md)
<!-- nav-end -->

This part turns the samples of [Samples in and out](../samples/index.md) into packets, and packets back into samples. You learn how the code finds signals in a band, demodulates them, finds their frames and corrects their errors, and which chip runs which technique.

## Start here

- New to demodulation: [Receiver tasks](receiver-tasks.md) names the tasks every receiver solves.
- Watch many channels at once: [Channelizer](channelizer.md) splits a wideband stream into channels.
- Receive or send IEEE 802.15.4: [IEEE 802.15.4](ieee802154.md) is a software O-QPSK radio.
- Demodulate Bluetooth LE: [GFSK and Bluetooth LE](gfsk.md) covers the Ubertooth and MicroPython receivers.
- Classify bursts in a stream: [Burst gating and detection](burst-gating.md) detects, decodes and analyzes them.
- Run a packet link: [QAM and OFDM](qam-ofdm.md) and [Error correction](fec.md) describe the PHYs and their codes.
- Run an app: [Apps](../apps/index.md) describes the apps that use these pages.

## Techniques per chip

| Chip | Techniques | Pages |
|---|---|---|
| ESP32-S3 | polyphase filter bank, 802.15.4, Ubertooth GFSK, QAM and OFDM link, codes | [Channelizer](channelizer.md), [IEEE 802.15.4](ieee802154.md), [GFSK and Bluetooth LE](gfsk.md), [QAM and OFDM](qam-ofdm.md), [Error correction](fec.md) |
| ESP32-P4 | fixed-point filterbank, burst detectors and decoders | [Channelizer](channelizer.md), [Burst gating and detection](burst-gating.md) |
| ESP32-C6 | the P4's radio, width sorting | [Burst gating and detection](burst-gating.md) |
| MicroPython boards | GFSK burst receiver, detector and decoders | [GFSK and Bluetooth LE](gfsk.md), [Burst gating and detection](burst-gating.md) |
| Host | Bluetooth LE from captures, every channel of a stream | [GFSK and Bluetooth LE](gfsk.md), [Burst gating and detection](burst-gating.md) |

## Pages in this part

1. [Receiver tasks](receiver-tasks.md): the tasks every receiver solves and the ideas behind them.
2. [Channelizer](channelizer.md): many channels from one wideband stream, with power gates that cut out one capture per packet.
3. [IEEE 802.15.4](ieee802154.md): a software O-QPSK radio, its driver and its ACKs.
4. [GFSK and Bluetooth LE](gfsk.md): the Ubertooth demodulator, LE 1M from channel captures, and the MicroPython GFSK receiver.
5. [Burst gating and detection](burst-gating.md): detectors, decoders and the generic analysis that turn a stream into classified bursts.
6. [QAM and OFDM](qam-ofdm.md): a packet link with two PHYs and a MAC, and where its time goes.
7. [Error correction](fec.md): the link's codes, their decoders, and how to choose one.

```{toctree}
:maxdepth: 1
:hidden:

receiver-tasks
channelizer
ieee802154
gfsk
burst-gating
qam-ofdm
fec
```

<!-- nav-start -->
Previous: [Host transports](../samples/transports.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Receiver tasks](receiver-tasks.md)
<!-- nav-end -->
