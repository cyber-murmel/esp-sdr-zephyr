# vrt_49_2 internals

<!-- nav-start -->
Previous: [Shell on the UART](shell.md) · Up: [vrt_49_2 reference](index.md) · Next: [vrt_49_2 measurements](measurements.md)
<!-- nav-end -->

The mechanism behind the [vrt_49_2](../../../apps/vrt_49_2/README.rst) app: the control port, the mode owner, memory and cores, the MCUboot reset path, the build variants, the host tools and where the code came from. Read it to change the app or to find the code behind a behavior.

## The control port: two modes, one subscriber

The control port is UDP 4992 (`CONFIG_APP_VRT_PORT`). There is one bind per address family, one datagram path (`src/net.c`), one cookie protocol (`src/ctlproto.c`) and one subscriber for both directions.

- `VRTS` and the cookie: the handshake of `vrt_udp`, `vrt_tx`, the GNU Radio source and the Soapy module. The host becomes the subscriber, the receive mode starts and streams to it (`VRTK`). Nothing else needs to be sent.
- `TXGO` from the subscriber, with its cookie: the receive mode stops (the ring, the receive threads, and the MAC has sent what it held). Then the transmit run starts as the transmit-only image did: `TXAK`, the samples to UDP 4994 through the receive hook, `TXST` statuses, `TXEN`. The wire is unchanged (see the [txs wire](../../dev/txs.md)).
- The transmit run ends by `TXEN`, by the deadman or by an error. It also ends after 150 ms with no sample packet at all after the start (`PRE_WAIT_MS`, `tx_stream.c`). Once it plays, 200 ms without data ends it (the hang rule, drained to zeros). If the subscription is still live (renewals every second), the board goes back to the receive mode by itself.
- `VRTX`, five seconds without a renewal, or the loss of the address it was sent to end whatever runs (a transmit run drains first). The board is then idle.
- Another host: busy, both ways (user decision, 2026-11-29). While host A is subscribed (receiving, or running its transmit run), a second socket B gets `VRTB` to its `VRTS`, as the receive-only image did. Its `TXGO` or `TXEN` gets the `TXAK` code 6 ("not the subscriber", with a valid cookie). Its pings are ignored, and its VITA 49.2 commands may only ask for the state (ten answers a second in all).
- The explicit takeover `VRTT` keeps its meaning: a deliberate replacement of the subscriber, whatever it runs. A transmit run drains and the new subscriber's receive mode follows.
- `vrt_tx` subscribes, which starts the receive mode, and ignores the data packets that arrive until its `TXGO` stops them. Then it sends `TXGO`. `vrt_udp` and `vrt_tx` are two sockets, so one cannot take the board while the other has it. Both say "busy" and exit 3.
- Arming (`tx arm`), the deadman, the RF limits and the budgets of the TX messages are those of the transmit-only image (`net.c` and `vrt_disp.c` here). RF stays off unless `vrt_tx --rf` is armed by `tx arm`.

The decisions of the port are plain C (`vrt_disp.c`: what a datagram is, who may do what). They are tested on the host with fake effects (`tests/unit/vrt_49_2`); `net.c` is the effects.

## The mode owner

One thread, `vrt_mode` (`src/mode.c`, CPU 0, priority 5, stack in PSRAM), owns every transition. The control code (`net.c`, the shell) reports facts and asks for a transmit start. A fact is a subscriber that came or went, a stream that says its run ended, or `vrt rx stop`. The control code never touches the ring, the receive threads or the DAC.

The machine that says what the owner does next is `src/vrt_mode.c` (plain C, on the host in `tests/unit/vrt_49_2`). It works on levels, not edges, so the order of the events does not matter.

| state | what runs | groups 1 and 2 |
|---|---|---|
| idle | nothing | nobody's |
| rx | the ring (group 2), the consumer (CPU 0), the sender (CPU 1), the staging cells (group 1) | the receive mode's |
| tx | the dump engine, the flip thread (CPU 1) | the DAC banks |

- idle to rx: the library is up (`esp_sdr_init()` and the first tune run once at boot, in this thread). The group 1 canary is filled, the consumer and the sender are created and pinned, and the radio is enabled. Nothing of the receive mode's data survives a transmit run, so everything is made again here.
- rx to tx: `radio_enable(false)` ends the ring and both threads are joined. The ring must not be active. The MAC must have completed every frame of the sender (its in-flight count is not forced to zero) and every context frame in a group 1 slot. The canaries are checked. Only then `tx_stream_start()` zeroes both groups.
- If any of that does not hold, groups 1 and 2 are not handed over. The run is refused (`TXAK` `BUSY`), and `vrt mode` shows the receive mode as `rx` but flagged "not running (being stopped)". The owner tries the stop again every second. When it works, the receive mode starts afresh if it is still wanted, else the board is idle. A start that fails part way ends what it started, so a receive thread never outlives it in an idle board.
- tx to rx: the stream is idle (the end of the run, its report), and the receive mode's context slots are made afresh. The guard is checked, and the receive mode starts again if the subscriber is still there. If the stream is still active two seconds after its report, nothing is written to groups 1 and 2. The owner tries again every second, and the board stays in the transmit mode.

The control thread (`vrt_ctl`) waits for the owner while a `TXGO` switches the mode. That takes about 6 ms when nothing is wrong. When something is wrong, the owner's own timeouts apply: 3 s per thread join and 2 s for the stream. In that time the datagrams queue (eight deep), the subscriber's renewals are handled afterwards, and the 5 s silence rule counts from the last one handled. A wait of 15 s cancels the request (`TXAK` "no resource") unless the owner has begun the run, which is then waited for.

Replies and statuses (`VRTC`, `VRTK`, `VRTB`, `TXAK`, `TXST`, `TXPO`) and the acknowledges of VITA 49.2 commands go out from six slots in group 3 (`net.c`, body 96 bytes), which both modes use. The longest acknowledge the module makes (both UUIDs, every field refused) is 84 bytes, a status 76, a plain query acknowledge 52 (`tests/unit/vrt_49_2`). The four slots of `rx_send.c` in group 1 hold only the sender's context packets (up to 320 bytes). They exist in the receive mode only.

VITA 49.2 command packets (`src/vrt_cmd.c`, plain C):

- A query of the state is answered in every mode, from any host. This is what the Soapy module's open probe sends: query-state alone, no settings. The budget is two a second per source and ten in all (the subscriber's are not counted), as the receive-only image had it.
- The subscriber's settings are changed in the receive mode only (`mode_rx_enter()`, which the owner waits for before a switch).
- At any other time, in a transmit run or with the receive mode off, the execution acknowledge says "field not executed" (`VRT_WEF_FIELD_NOT_EXECUTED`) for each field of the command, if it asked for an answer.
- The slots in group 1 are zeroed at boot, at each receive start and after each transmit run.

## Memory and cores

Layout (`CONFIG_ESP_SDR_S31_HDX`, see "Receive mode data" in [Code placement](../../dev/code-placement.md)):

- Group 0 holds the image.
- Group 1 holds the receive mode's data (the category `RXMODE` of `esp_sdr_place.h`) and a DAC bank.
- Group 2 holds the ring and the other DAC bank.
- Group 3 holds the stacks, pools and the guard.

Cold data and the stacks of threads that are not hot are in PSRAM:

- the control thread's stack (4 KB);
- its dispatcher state with the queue's buffer (`cold` in `net.c`);
- the VITA 49.2 commands' packets in `rx_ctl.c`;
- the mode owner's stack.

The shell's output buffer is in LP RAM (`hdx_lpram.ld`). Hot and DMA data stay internal: the ring consumer, the sender and the frames (group 1), the receive buffers, descriptors and slots, the status thread, the flip thread and everything CPU 1 touches (CPU 1 never touches PSRAM). `vrt_cells_push()` and its checksum copy are in flash. `CONFIG_APP_VRT_RX_IRAM` puts them in IRAM (1 KB of group 0); flash was measured clean at 40 MS/s.

Cores:

- The ring consumer runs on CPU 0 and the sender on CPU 1 in the receive mode (`CONFIG_APP_VRT_RX_CPU`, `CONFIG_APP_VRT_SENDER_CPU`).
- The flip thread runs on CPU 1 in a transmit run, where the receive threads do not exist.
- The network, control, status and owner threads are on CPU 0 only (`SCHED_CPU_MASK_PIN_ONLY`, `IPI_OPTIMIZE`: a wakeup never sends CPU 1 an interrupt).

The network, one MAC for two jobs (`prj.conf`):

- 43 receive buffers in group 3: 16 for the MAC's descriptors, 25 held by a transmit run, 2 for the stack.
- 16 transmit descriptors. The receive-only image had 64; the receive stream was clean with 16 up to 40 MS/s, with no descriptor waits and no MAC underflows.
- `ETH_DWMAC_RX_FAST` for the transmit mode's hook (UDP 4994 in the interrupt).
- `ETH_DWMAC_TX_FAST` for the receive stream's prepared frames and the replies.
- The boot-only PSRAM and PMU code is in flash (`CONFIG_ESP32S31_INIT_CODE_IN_FLASH`). The logging code is too (`CONFIG_ESP32S31_LOG_CODE_IN_FLASH`), in an image without MCUboot only; see the next section.

The sizes of the default image, from `scripts/tcm_groups.py --hdx`, are in the [measurements](measurements.md#group-sizes). The link runs that script as a post-link target of the app. It fails the build when groups 1 and 2 hold anything but the receive mode's data and the ring, when the library's objects are not where they belong, or when the guard at the foot of group 3 is not there.

## MCUboot and the reset path

The image boots through MCUboot (sysbuild, `sysbuild.conf`). `west flash` writes MCUboot at 0x2000 and the signed image into slot 0 at 0x20000. The release's `merged.bin` holds both, to write at 0x0.

The flash layout and MCUboot's trimmed configuration are `apps/multiapp`'s (`sysbuild.cmake`, `boards/`): Espressif's 8 MB table, two 3840 KiB slots, MCUboot in 56 KB, ED25519. The image is signed with MCUboot's public development key (`root-ed25519.pem` in its tree) unless `-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>` names another. Any image signed with that key is accepted by this bootloader.

The app has no update path of its own: no USB device, no MCUmgr, no image confirmation. A new image is flashed again, `west dfu` does not apply, and slot 1 stays empty.

Before every software reset, `lib/app_common/src/reboot_s31.c` stops what writes or owns memory. It wraps `sys_arch_reboot()` at link time (`sources.cmake`). The reset resets the two CPUs only, and MCUboot's second stage is loaded by the ROM into TCM groups 1 to 3:

- data from 0x2F03F250;
- code from 0x2F05AB00 to 0x2F065142;
- the code that loads the image, up to 0x2F0785B0.

What the reboot code stops:

- the receive ring's PARLIO and GDMA;
- the dump engine and the DAC reader;
- the group ownership register, through `esp_sdr_s31_halt()`, which also stalls the other core;
- the Ethernet MAC's DMA, whose descriptors and receive buffers are in group 3 (`net_buf_data_rx_bufs` at 0x2F061A40 and `dwmac_rx_descs` at 0x2F0772B0 in the default image).

Board-verified on 2026-12-01: `kernel reboot cold` runs MCUboot again (see "Reset through MCUboot" in [Regression tests](../../dev/testing-regression.md)). A hardware or watchdog reset runs no software and can still hit a running DMA.

`CONFIG_ESP32S31_LOG_CODE_IN_FLASH` of `prj.conf` does not apply under MCUboot. The fork's S31 Kconfig depends on `!BOOTLOADER_MCUBOOT`: Kconfig warns, the build goes on, and the logging code stays in IRAM (4.2 KB of group 0). `CONFIG_ESP32S31_INIT_CODE_IN_FLASH` does apply. The image still fits group 0 (120188 B of 131072, libc arena 10880 B; without MCUboot 124028 B, arena 7040 B).

The hardware regression test `tests/regression/vrt_49_2` builds this image the same way (sysbuild, MCUboot). Besides the radio cases, it resets the board with `kernel reboot cold` idle, while receiving and while transmitting, and checks that it comes back through MCUboot. Without `--sysbuild` the image is built without MCUboot (the ROM starts it directly); no scenario does that now.

## Build variants

Build a variant with `west build ... -- -Dvrt_49_2_EXTRA_CONF_FILE=onecore.conf` (see `sample.yaml`). Under sysbuild the app's options carry its name as a prefix.

- `onecore.conf`: One core, receive only. The transmit mode needs two cores: the flip thread owns CPU 1, and the network and the status thread own CPU 0 (`k_thread_cpu_pin`, `CONFIG_SMP` and the CPU mask). The half duplex layout's DAC banks are the only reason for the layout's groups. `CONFIG_APP_VRT_TX` depends on `SMP`, so none of the transmit mode is built. A `TXGO` is answered with the `TXAK` code 8 (`TXP_UNSUPPORTED`, "this image does not transmit"), and `vrt_tx` prints "the board refused TXGO (code 8)". The ring consumer and the sender share CPU 0. The image does not offer 80 MS/s (`CONFIG_APP_VRT_RX80=n`): one core drops about 21 % of the samples at that rate, see [Receive at 80 MS/s](receive-80.md). The rate and a host's dry run for it are refused, as in any image built without the mode.

- `product.conf`: No statistics, no net shell, no kernel shell. This is the receive-only image's idea. Its `CONFIG_APP_VRT_RAMFUNC` (the sender in IRAM) is gone: group 0 is the transmit layout's 128 KiB and has none to spare.

- `injector.conf`: The transmit mode's injector (`tx tone`, `tx inject`: packets made on the board, no host), with two receive buffers fewer (41) to make room. It is for a bench without a host. A `TXGO` is refused (`TXAK` code 8) in it.

## Host tools and tests

The host tools are plain C (gcc, libc, libm, pthreads; `vrt_udp` and `vrt_fake` compile libvrt's sources in), in `tools/`, with the same wire as before.

- `vrt_udp.c`: the receiver (settings, the 5 s renewals, gaps filled with zeros, loss counted). The build line is in its header, the usage in [receive tools](../../../apps/vrt_49_2/doc/receive-tools.rst). `vrt_udp.py` serves a few MS/s. `vrt_fake.c` is a stand-in board on the loopback for `tests/host/vrt_49_2/loopback_rx.sh`.
- `vrt_tx.c`: the sender (credit paced, `--source board` plays the board's own tone, `--verify`). `tx_fake.c` is a stand-in board; its unit test `test_tx.c` is in `tests/host/vrt_49_2/`.
- `tx_core.h`, `tx_pace.h`, `tx_src.h`, `tx_board.h` and `tx_check.h` are the shared core (the Soapy module includes `tx_core.h`).
- `make -C apps/vrt_49_2/tools OUT=<dir> all` builds `vrt_tx` and `tx_fake`. `make -C tests/host/vrt_49_2 OUT=<dir> test` runs `test_tx` under the sanitizers, and `loopback_tx.sh`. `make -C apps/vrt_49_2/tools ... rx` builds `vrt_udp` and `vrt_fake` (`LIBVRT=<libvrt directory>`).
- `hdx_cycle.py`: the one-socket test of the switch. It subscribes, counts the data packets and their continuity (the 4 bit packet count), asks for a transmit run and sees the stream come back on the same subscription, N times. The run has RF off and no sample packets, and ends by `TXEN` or by itself.
- `gen_tone_table.py` makes `src/tx_tone_gen.h`. `gnuradio/` has the GNU Radio source of the receive stream and its self tests.
- The SoapySDR module (`apps/osmosdr/soapy`) drives this image as one device with a receive and a transmit stream.

Tests:

- `tests/unit/vrt_49_2`: the mode machine, the dispatcher with two hosts and the command packets, on native_sim.
- `tests/unit/vrt_eth` and `tests/unit/txs`: this app's plain C files.
- The loopback suite of the Soapy module (`apps/osmosdr/soapy/tests/loopback_test.sh`, no board).
- `tests/regression/vrt_49_2` on the board (see "vrt_49_2" in [Testing](../../dev/testing.md)): receive 20 MS/s, the transmit cases of `vrt_tx` and of the Soapy module, the one socket receive, transmit, receive cycles, the busy cases both ways, the probe and the half duplex flows of the module.

## History: what came from where

The receive-only `apps/stream_eth` and the transmit-only `apps/txstream_eth` were replaced by this app on 2026-11-29. They are in the git history before it. This app has their host tools, reference pages and plain C files (`tools/`, `doc/`, `src/`). Their files, new from old:

- `ctlproto.c/.h`, `peer.h`, `netframe.c/.h`, `vrt_pkt.c/.h`, `vrt_cells.c/.h` from `apps/stream_eth/src`. `ctl_proto_cookie_ok()` of `ctlproto.c` is exported: it was a second copy in `tx_net.c`.
- `rx_radio.c` from `stream_eth/radio.c` (via the phase 0 spike): the ring consumer is a thread of the receive mode.
- `rx_send.c` from `stream_eth/txpath.c`: the sender, its data in group 1, no benchmark. `txpath_*` is `rxs_*`.
- `vrt_cmd.c/.h` from `stream_eth/ctl.c` as plain C: the VITA 49.2 commands, the acknowledges, the context packet. `rx_ctl.c` is the radio and the mode gate behind it.
- `shell.c` (`vrt`) from `stream_eth/shell.c` and the spike's `hdx` command.
- `tx_stream.c/.h`, `tx_boot.c/.h`, `tx_shell.c/.h` (`tx tone` through the mode owner, `tx init` held), `tx_inject.c/.h`, `tx_sess.c/.h` (the `supported` op, `-ENOTSUP` is the `TXAK` code 8), `tx_proto.h` (`TXP_UNSUPPORTED`), `tx_filter.h`, `tx_hold.h`, `tx_tone.c/.h` and `tx_tone_gen.h` from `apps/txstream_eth/src`.
- `net.c/.h` from `txstream_eth/tx_net.c` (the hook, slots, statuses, run, arming) and `stream_eth/ctl.c` (the port, the subscriber's effects): one receive path.
- `vrt_disp.c/.h`: new, the dispatcher of both old `handle()` functions as plain C.
- `vrt_mode.c/.h`: new, the mode machine. `mode.c/.h` from the spike's `hdx.c`: the one mode owner thread.
- `main.c`, `Kconfig` (`APP_VRT_*`), `prj.conf` (the spike's), `place.h` (the transmit-only image's plus the receive mode's), the overlay, `ram_netbuf.ld`, `hdx_lpram.ld`, `product.conf`, `onecore.conf` and `injector.conf` from both apps and the spike.

## Further reading

- **Use it:** [vrt_49_2 README](../../../apps/vrt_49_2/README.rst): build, use and limits of the app.
- **Go deeper:** [Receive at 80 MS/s](receive-80.md): the 4+4 bit mode and its policy.
- **Go deeper:** [Code placement](../../dev/code-placement.md): the TCM groups and the placement categories.
- **Evidence:** [vrt_49_2 measurements](measurements.md): the dated bench runs.
- **Look up:** [Shell on the UART](shell.md): the `vrt` and `tx` commands.

<!-- nav-start -->
Previous: [Shell on the UART](shell.md) · Up: [vrt_49_2 reference](index.md) · Next: [vrt_49_2 measurements](measurements.md)
<!-- nav-end -->
