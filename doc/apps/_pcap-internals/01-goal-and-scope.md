## Goal and scope

### In scope

- Bursts in the 2.4 GHz band as the badge receives them.
- Best-effort demodulation and decoding on the P4.
- pcapng written by the image.
- A Wireshark extcap that only copies the stream and sets the badge up.
- A Lua dissector for the burst record.

### Out of scope

- Hopping beyond the survey's span (80 MHz, or 40 at 40 MS/s).
- Following connections across hops.
- LE Coded.
- Bluetooth BR/EDR decoding: its bursts come as burst records.
- Transmit.

## The P4 pipeline

The P4 has two cores at 360 MHz. The pipeline's threads and their CPUs:

```
C6 --SDIO--> sdio_reader (2, CPU 0) --blocks--> stream thread (5, CPU 1)
                                          survey: esdr_pfbq -> esdr_detq -> assembler
                                          channel: power detector (narrow.c)
                                              |  closed bursts (PSRAM pool)
                                              v
                                          decoder (8, CPU 0): BLE, 802.15.4, wideband
                                              |  unclaimed bursts      \
                                              v                         v
                                          generic (14, CPU 0)      packets, metadata
                                              |                         |
                                              v                         v
                                          pcapng (output.c) -> USB bulk IN (7, CPU 0)
host: tools/esdr_pcap.py (extcap) sets up, starts, copies; Wireshark, tools/esdr_burst.lua
```

### Threads and cores

- The WHY2025 badge (`boards/why2025_badge_esp32p4_hpcore.conf`) runs Zephyr SMP with pin-only
  scheduling, so a thread nobody pins stays on CPU 0.
- CPU 1 runs the stream thread. At the lowest priority it also runs a second generic analysis
  worker, which takes the time the stream leaves.
- The worker count is `CONFIG_APP_PCAP_GEN_WORKERS`. The second worker is in use on the P4 (see
  [the second-worker study](#a-second-analysis-worker-2026-11-03)).
- CPU 0 runs the reader, USB, the decoder, the generic analysis, the control queue, the shell and
  logging. It also takes every interrupt and the tick.
- The cores are chosen by `CONFIG_APP_PCAP_STREAM_CPU` and `CONFIG_APP_PCAP_DECODE_CPU`.
- With the decoders on CPU 1 instead, the reader (which preempts the stream) and the stream
  overloaded CPU 0 at 40 MS/s. Radio blocks dropped, USB starved, and a third fewer Bluetooth LE
  packets were decoded ([Both cores](#both-cores-2026-10-27)).

#### PIE and pinning

- The stream thread is created suspended and pinned before it starts.
- PIE is switched on per core. Its vector, accumulator and loop registers are not saved on a
  context switch.
- A PIE thread that moved would trap on the other core or carry on with its registers. The rule is
  in [Chip notes](../../dev/chips.md).

#### Shared cache and cycle counters

- The cores share the L1 data cache: bursts change cores without cache maintenance.
- `mcycle` is per core, so the cycle statistics come from pinned threads.
- The EV board stays on one core. MicroPython on the badge runs both
  ([ESP32-P4: two CPUs](#esp32-p4-two-cpus)).

### Burst pool and access addresses

#### The pool

- `CONFIG_APP_PCAP_BURSTS` buffers of 128 KiB in PSRAM: 128 on the badge (16 MiB), 32 on the EV
  board.
- The survey's 40 channels hold one each while open, and the channelizer can keep the decoder
  waiting for some 12 ms, during which a busy band opens a few dozen bursts.
- 48 buffers lost a quarter of the survey's bursts; 128 lose about 1 %.

#### Access addresses

The Bluetooth LE access addresses the decoder looks for:

- the advertising one;
- the host's (`PCAP_REQ_ADD_AA`);
- those of CONNECT_IND PDUs seen, with their CRCInit, the four newest.

So connections set up in view are followed while their hops land in view.

## Survey at 40 MS/s

The C6's side of the 40 MS/s survey is in [Gapless receive](../../samples/rings.md): spare staging,
admission, the rate bit and the 31 MHz low-pass ([Filters](../../radio/filters.md)). It was added on
2026-10-27. On the P4:

- The P4 runs half the channels (decimation 20 for 40, [Burst gating and detection](../../modem/burst-gating.md)), so that
  they keep their 2 MHz spacing and 4 MS/s.
- 16 channels would be decimation 8, which the bank does not have: the start is refused.
- The survey decoded Bluetooth LE for the first time: 139 to 241 packets in 15 to 20 s, every CRC
  good, against none at 80 MS/s.
- 802.15.4 data frames (over a millisecond) still arrive cut.
- The P4 is the limit there. The C6 keeps twice the pairs (2.2 M a second).
- The filterbank takes some 100 cycles a pair (62 % of the CPU), and 15 % of the bursts find no
  buffer.

## Following 802.15.4

The follow mode (`PCAP_MODE_F_FOLLOW`, `src/follow.c`, the survey's decoder in `src/decoder.c`)
takes the capture to the channels where the survey sights 802.15.4 preambles. How preamble symbols
make a sighting, and how often noise makes one, is in [Burst gating and detection](../../modem/burst-gating.md).

### Stays

- The capture starts in the survey.
- After `survey_ms` at least (a sighting wakes the control thread) it goes to the channel with the
  most sightings. Among equals it takes the newest.
- A channel other than the last one followed goes first, so several networks take turns.
- A stay ends `channel_ms` after the last burst that showed a preamble, or at 4 times `channel_ms`
  however busy the channel: the survey's turn.
- Both times default to a second.
- Bursts of the other mode still queued after a switch do not count.

#### Requirements

- It needs the 802.15.4 decoder and 40 channels: `PCAP_REQ_START` fails otherwise.
- It tunes by the survey it runs: +-40 MHz around the center, the whole of 802.15.4 with the
  default 2440 MHz, or +-20 MHz at 40 MS/s.

The measurements of the follow mode are in [the log](#following-802154-2026-11-04).

## USB

- A vendor interface (class 0xFF) with one bulk IN endpoint, 512-byte packets at high speed
  (`src/usb_pcap.c`).
- The CDC-ACM shell and DFU of `lib/app_common/src/app_usb.c`.
- The USB IDs and product string are in [pcap](../../../apps/pcap/README.rst). How the P4's FIFOs are
  sized so that two bulk IN endpoints come up is in [Host transports](../../samples/transports.md).
- The image carries the repository's `VERSION`, as MicroPython does: MCUboot refuses a downgrade,
  so neither may fall behind the other.

### Vendor requests

- `esdr_proto.h`'s requests below 0x40 go to the C6. Frequency and gapless settings are kept and
  applied at the start; `ESDR_REQ_SET_CHANNELIZER` sets the bank.
- The app's own start at 0x40 (`src/pcap_proto.h`): `START`, `STOP`, `SET_TIME`, `SET_DECODERS`,
  `GET_STATS`, `ADD_AA`, `SET_MODE`.
- The host leaving (interface disabled) stops the capture.
