# Over Ethernet: the ESP32-S31 and the half duplex board

<!-- nav-start -->
Previous: [osmosdr reference](index.md) · Up: [osmosdr reference](index.md) · Next: [Transmit over Ethernet](ethernet-transmit.md)
<!-- nav-end -->

Part of the reference of [osmosdr](../../../apps/osmosdr/README.rst); the other pages are [Transmit over Ethernet](ethernet-transmit.md), [Protocol](protocol.md).

## The ESP32-S31 over Ethernet: `vrt=<address>`

`vrt=<address>[:port]` selects a third link: the ESP32-S31's VITA 49.2 stream over UDP, CS8 native. Three images
answer on the board's port 4992 (one subscriber each), and the module tells them apart when the device opens:

| Image | Device | How it is told |
| --- | --- | --- |
| the receive-only image (older build) | 1 RX channel, 0 TX | answers the state query, not a TXGO |
| the transmit-only image (older build, below) | 0 RX channels, 1 TX | answers a TXGO (and a TXPG), not the state query |
| [vrt_49_2](../../../apps/vrt_49_2/README.rst) (the half duplex image, below) | 1 RX channel and 1 TX channel, `getFullDuplex()` false | answers both |

The rest of this section is the receive side, the same for the receive-only image and `vrt_49_2`:

```console
SoapySDRUtil --probe="driver=esdr,vrt=192.0.2.10"
gqrx        # device string: soapy=0,driver=esdr,vrt=fe80::1234%eth0
```

Address forms: `192.0.2.10`, `host.name`, `192.0.2.10:4992`, a link-local IPv6
address with its interface `fe80::1234%enp3s0` (a bare IPv6 address has no port; with one,
`[fe80::1234%enp3s0]:4992`). `vrt_port=<port>` is the same as the port in the address; the
default is 4992. The board is named, not found: `--find` only echoes the arguments, nothing
is sent until the device opens. Opening asks the board for its state (a VITA 49.2 command packet with
no settings: it does not subscribe). Each address of the name is tried in turn, IPv6 (link-local, then
the others) before IPv4, with 1.5 s for each to answer; if none does, opening fails with an error
saying how many were tried.

How it works (`VrtLink` in `SoapyEsdr.cpp`, the packet words in `vrt_wire.h`):

- One UDP socket, `connect()`ed to the board and used both ways. The board answers from its
  port 4992, so no inbound firewall rule is needed. Addresses are tried IPv6 first (link-local,
  other IPv6), then IPv4. Subscription as the board's README: `VRTS` is answered `VRTC` + cookie,
  `VRTS` + cookie subscribes (`VRTK`) and is renewed every 250 ms (the board drops a host after 5 s without a renewal and, flooded, loses most of what it receives; it takes 60 datagrams a second from the subscriber; a fresh `VRTC` means a
  stale cookie or a reboot: the new one is used, the settings are sent again), `VRTX` + cookie
  when the stream stops. `VRTB` (another host has the stream) is an error at activation saying
  so; `vrt_takeover=1` in the device string sends `VRTT` + cookie at activation to take it
  over (never on a renewal: a host that was taken over is not taken back, no ping-pong). Settings
  are sent only once subscribed and repeated until acknowledged. The query at open needs no subscription. The receive buffer is the largest the system grants
  without root (`net.core.rmem_max`; the log line at open says what it got: at 20 MS/s and up,
  `sysctl -w net.core.rmem_max=134217728` as root is worth it), `SO_RXQ_OVFL` counts datagrams
  the kernel dropped.
- Frequency, gain and sample rate are the command packets of `vrt_49_2/tools/vrt_udp.c` (stream
  ID `0x5d5d0001`, frequency in Hz, gain stage 1 as the PHY's gain index or `-1` for
  automatic, sample rate), sent as execute and query state: the board applies them, answers with
  the execution acknowledge (a refusal names the fields, the log says which and what was sent),
  then with the query-state acknowledge, which carries its **settings epoch**: an 8 bit counter
  (state and event indicators, user bits 7..0) that goes up by one at every accepted change that
  restarts the ring and stays where it is for a command that changes nothing. Every run's context
  carries it. Samples count only while the last context has the epoch of the last acknowledged
  command (equal, nothing else: no frequency tolerance, no waiting time), so a retune of 1 Hz is
  told from the old run exactly, a lost command or acknowledge is sent again until it is
  acknowledged, and a reboot (epoch 0 again, the subscription renewed with a fresh cookie, or the
  link back after 5 s) makes the module send its settings again. A command is not a subscription.
  While streaming one worker thread sends the changes: the latest want wins, at most 20 commands a
  second (a drag does not queue), unless the want is exactly what the board last took (no command,
  no restart, no blackout: gqrx repeats values often). A call of the app waits at most 0.5 s
  for the board's answer; a refusal returns an error and the want is back at what the board
  has (also one that arrives later: `getFrequency()`, `getSampleRate()` and `getGain()` read
  the link's want); while the link is gone or the stream taken by another host the call only keeps
  the setting, and it goes out when the link is back. A set made during the activation is not lost.
  The board restarts its ring for a change (a gap of tens of ms: zero filled; the samples of a refused
  change are not lost).
- **The board cannot be asked for its ranges**, so the module uses the app's fixed values:
  2200 to 2900 MHz, gain index 0 to 71 (a table index, not dB) and automatic, rates 80, 40, 20, 16, 10,
  8, 5, 4, 3.2, 2.5, 2, 1.6, 1.25, 1, 0.8 and 0.64 MS/s (the nearest is taken, as on USB). At 80 MS/s the
  board's 4+4 bit mode sends one byte a sample, I in the high nibble, which the module unpacks to the same
  CS8 as the other rates (the payload format of the context says which; the nibbles are four of the receiver's ten
  bits, so a CS8 sample is a multiple of 16 and its low bits are zero). The trailer's over-range indicator is never
  set at 80 MS/s (a value beyond the 4 bit window wraps to a small one of the other sign instead of saturating, and
  the board cannot see it): the module does not use that indicator at any rate, and a host that does must not read
  its absence as headroom there. Whether the board has that mode is asked
  at open, before the subscription and without changing anything: a dry run (the action mode that applies nothing)
  with a validation acknowledge, the rate 80e6 and the 4 bit payload format. A board with the mode answers with no
  errors; one without it names the rate or the format as out of range, and the image before the probe does not
  answer a host that is not the subscriber (the open waits for it 250 ms, or twice the round trip of the state query
  before it on a slow link, at most 500 ms; the probe goes again halfway, in case a datagram was lost). 80 MS/s is
  among the rates (`listSampleRates()`, `getSampleRateRange()` and the rounding) only if the answer was clean, so
  on any other board the nearest rate of 60 MS/s is 40 MS/s and `getSampleRate()` never says 80 MS/s. A board that
  answers the probe and then refuses the rate (the refusal as out of range) is learned at the activation or while
  streaming: the module warns, drops 80 MS/s and runs 40 MS/s (a rate the app set meanwhile wins), and offers
  it again when it meets the board after a reboot or a link outage, back at what the probe said. A run that does
  not start (the board's ring gives up after refused starts, and says so in a context of that run with the Valid Data
  indicator of its state and event word enabled and clear, once a second, and sends no data) is a failure of the
  epoch the module set: at 80 MS/s it is taken like the refusal (80 MS/s dropped, 40 MS/s sent, one warning); at any
  other rate the activation fails, or `readStream()` returns `SOAPY_SDR_STREAM_ERROR` while streaming, with the
  cause in the log, until other settings are set (a failed context of another epoch is ignored). No
  transmit, no bandwidth, no frequency correction, no temperature or calibration sensors. The current
  frequency (to a whole kHz), gain and rate are read from the board at open.
- One receive thread (`recvmmsg`, 64 datagrams a call) parses each data packet (stream ID,
  trailer, time) and repacks the int8 I,Q pairs as the receive blocks the other links deliver, so
  the code after the link is shared and CS8, CS16 and CF32 work as there. The block index is the
  sample index from the packet time (seconds and picoseconds against the rate): a lost packet is a
  jump in it, which the module fills with zeros up to 1 M samples (the time axis stays unbroken,
  as on USB) and reports as `SOAPY_SDR_END_BURST` beyond. The packet count (modulo 16) is a check
  for losses the time does not show; a packet behind the time (reordered, up to 100 ms) is dropped.
  A restart on the board (time going back, a rate change in a context packet) is reported as a
  loss too. Context packets keep the rate (and the center frequency, sensor `vrt_rf_hz`).
- Nothing (no data or context packet) for 5 s means the link is gone: a warning in the log, `readStream()` keeps returning
  `SOAPY_SDR_TIMEOUT`, the renewals go on and when the board answers again the settings are sent
  again (it may have rebooted and started with its defaults).
- Counters (sensors `vrt_packets`, `vrt_lost_packets`, `vrt_lost_samples`,
  `vrt_board_dropped_samples` (the trailer's sample loss), `vrt_kernel_drops`,
  `vrt_late_packets`, `vrt_restarts`, `vrt_bad_packets`, `vrt_link_up`) and a line in the log when the stream stops.

Not done: stream timestamps (`readStream()` returns no time; the VRT time is used for the index
only), the 4-bit wire format. Transmit to the ESP32-S31 is the next section.

### gqrx over Ethernet

In gqrx, open *File, Configure I/O devices* and set:

- Device `Other`, with the device string `soapy=0,driver=esdr,vrt=fe80::1234%eth0`. The address is
  the board's IPv6 address, link-local with the host's interface, or its IPv4 address; `soapy=0`
  is needed.
- Input rate `20000000` (any rate above; gqrx also offers `40000000`).
- Decimation `None`, or more: the reduction happens in gqrx, after the whole stream has arrived.
- Bandwidth `0` (ignored) and LNB LO `0`.

On the main window the frequency must lie in 2200 to 2900 MHz. The *RF* gain slider is the PHY's
gain index 0 to 71, and *Hardware AGC* is automatic gain (`-1`).

What the stream asks of the host (IPv4, MTU 1492: 2 bytes a sample plus 66 bytes of headers per
1440 bytes):

- 20 MS/s is 40 MB/s of samples, about 28k packets/s and 340 Mb/s.
- 40 MS/s is 80 MB/s, 55.6k packets/s and 670 Mb/s. It needs a gigabit link, a large
  `rmem_max` and gqrx cores to spare: gqrx works in complex floats, so 40 MS/s is 320 MB/s inside
  the process.
- Start at 8 or 10 MS/s and go up while the log shows no `kernel dropped` and the waterfall no
  zero bursts.
- The log line when the stream stops (`esdr: vrt: ... lost ...`) says how many packets and
  samples went missing.

## Half duplex over Ethernet: the `vrt_49_2` board

[vrt_49_2](../../../apps/vrt_49_2/README.rst) is one S31 image that receives (as the receive-only image did) and transmits (as
the transmit-only one did), **one at a time**, on one port with one subscriber: `SoapySDRUtil --probe` shows `Channels: 1 Rx, 1 Tx`,
hardware `ESP-SDR vrt_49_2 (half duplex VITA 49.2 over UDP)`. Opening it takes the state query (it answers it in every mode, from any
host, two a second from a source) and a TXGO before subscribing, with the rate 0 (answered "not the subscriber", code 6: a stranger is
told that before anything else is looked at, so it starts nothing, and even the subscriber's would be refused): both answered means
this image, also when another app has the board. A TXGO answered but the query not is asked again (up to 3 times, 0.1 s
apart) before the module decides it is the transmit-only image: silence proves nothing, a lost or rate limited answer is silent too. The receive stream is what the sections above describe, the transmit stream is
the one of the [transmit-only section](ethernet-transmit.md) (the same arguments, formats and arming), and the two share the board in this way:

- **One app, one device (a GNU Radio flowgraph with a source and a sink): the transmit stream pauses the receive
  stream, and it resumes by itself.** Activating TX while RX is active makes the board stop receiving (it does that on the TXGO);
  the RX stream stays activated, `readStream()` returns `SOAPY_SDR_TIMEOUT` while the run goes on (no error: the
  flowgraph keeps running), and the log says so once. When the transmit stream is deactivated the board is heard receiving
  again and the module resumes: the first samples after the pause come with `SOAPY_SDR_END_BURST` (the discontinuity: the board's
  receive mode began again, the sample axis continues from where it was, there are no time stamps to jump). The module
  keeps the subscription during the run (no VRTX at the end of a transmit session while the receive stream is active) and its
  renewals go on, so the board goes back to receiving by itself, within a few hundred ms of the end of the run on the board.
  A setting made on the receive side meanwhile (`setFrequency()`, `setSampleRate()`, `setGain()`) is only kept: the board does
  not take settings in a run, and the module sends it when the receive mode is back (the board's ring restarts for it: a gap of
  tens of ms, zero filled as always). A setting still differing from what the board last confirmed is held back until it does confirm it, so no
  sample of the old frequency or rate is delivered after `setFrequency()` or `setSampleRate()` returned. No 5 s "link lost" is reported
  for the silence of a run that is live (not after a failed run, not in the pause between bursts: there the board is receiving, and silence
  is silence); a transmit stream that fails (the board rebooted) is a lost link for the receive stream, too (`vrt_link_up` goes down).
- **Both activated at once** (GNU Radio starts a source and a sink in their own threads, on the one cached device): the decision is
  made under one lock, in either order, any number of times; both succeed, none of them kills the other's run (`tests/soapy_hdx -X`).
  Whichever is second waits for the other's start to finish (the transmit stream's activation takes about half a second anyway: the board's
  switch of the mode).
- **The other order**: activating RX while TX is active succeeds and the stream is armed: it delivers nothing until the transmit stream
  is deactivated, then starts as above. If the transmit activation then fails (another app has the board, `-EBUSY`), the armed
  receive stream cannot start either: its next `readStream()` returns `SOAPY_SDR_STREAM_ERROR` and the log says why, it does not time out forever.
- Each `END_BURST` of the transmit stream ends its run and the board returns to receiving, **while the transmit stream stays activated**:
  the receive stream delivers again in the gap (the first samples with `SOAPY_SDR_END_BURST`) and is paused again by the next burst
  (a second or so of handshake, as in the [transmit-only section](ethernet-transmit.md)). A flowgraph with a burst sink and a source runs as it would on two
  devices, except that nothing is received during a burst (`tests/soapy_hdx -G`).
- **Letting go.** The subscription is the board's one subscriber: when both streams are gone it is let go of (VRTX), also when the last
  stream to go was the transmit stream whose own VRTX had been held back for the receive stream's sake (the module remembers it is owed),
  so another app subscribes at once and is not told VRTB (`tests/soapy_hdx -O`).
- **Another app (another process, another device instance) never pauses anything.** While one has the board, receiving or
  transmitting, the other's `activateStream()` (RX: `VRTB`; TX: `VRTB` or `TXAK` code 6) returns `-EBUSY` (-16, not a SoapySDR
  code: `SoapySDR_errToStr()` says unknown) and the log says "busy: another app has the board"; the first app is not
  disturbed. The board's switch of the mode can be slow (a second or two from the TXGO to its acknowledge): the TXGO is repeated meanwhile, the activation just takes that long. `vrt_takeover=1` is the explicit takeover, as for the receive-only image.
- A one core build (`onecore.conf`) or the injector build cannot transmit: the TXGO is answered TXAK code 8 and
  `activateStream()` of the TX stream fails with "this image does not transmit".
- `tx_rf` and the RF arming are as for the transmit-only image: RF is off unless `tx_rf=1` and `tx arm` on the board.

The numbers on the board are in "Measured on the board" of `doc/dev/txs.md`. Tests (no board): `tests/vrt_sim.c -H` is a half
duplex fake of this image and `tests/soapy_hdx.c` is the one-device test; `tests/loopback_test.sh` runs them when given
`soapy_hdx` as its sixth argument.

<!-- nav-start -->
Previous: [osmosdr reference](index.md) · Up: [osmosdr reference](index.md) · Next: [Transmit over Ethernet](ethernet-transmit.md)
<!-- nav-end -->
