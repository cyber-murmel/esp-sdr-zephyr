### Sessions and the console mux (`src/console_mux.c`, `src/console_mux_core.c`, `include/multiapp/console.h`)

Zephyr's own SSH shell backend (`SHELL_BACKEND_SSH`) takes every channel for itself and refuses exec requests, so it is
off (`CONFIG_SHELL_BACKEND_SSH=n`); `console_mux.c` is the server's channel callback and carries one more Zephyr shell
instance (`ssh_sh`: transport over `ssh_channel_read`/`_write`, prompt `esdr:~$ `). A new session is served like this:

| client | request | served by |
|---|---|---|
| `ssh <host>` | shell | the console registered with `multiapp_console_register()` if there is one, else the interactive Zephyr shell |
| `ssh <host> shell` | exec "shell" | the interactive Zephyr shell, also when a console is registered |
| `ssh <host> '<command>'` | exec | the command in the Zephyr shell (`shell_execute_cmd()`, on the `sshd_work` thread: the server thread has to move the output): its output, then the exit status (`exit-status`, EOF, close). The command is at most 255 characters: a longer one, or a busy shell, is answered on stderr with status 1. No echo, no prompt, no colours. The shell's negative errno becomes its absolute value as status (a missing command: 8). Input of the client is ignored |
| `pty-req`, `env`, `window-change` | | accepted and ignored (the client's terminal does the editing) |
| `ssh -s <host> sftp` | subsystem | refused, the channel is closed (SFTP was not built, [Phases 5 and 6](../network-services-repl.md#phases-5-and-6-decided-against-2026-11-27)) |

`multiapp_console_register(const struct multiapp_console *)` is the hook phase 4 uses ([Phase 4](../network-services-repl.md#phase-4-the-micropython-repl-over-ssh)): the MicroPython REPL registers
`open()` (a new session: the console takes over `io->read` and `io->write`, and does its work in a thread of its own),
`rx_ready()`, `tx_ready()` and `closed()`; `multiapp_console_unregister()` closes its sessions (their `closed()` runs
first) and new ones get the Zephyr shell again; only one console at a time (`-EBUSY`); `open()` may decline with an error and
the session gets the Zephyr shell. The registry and the choice (`console_mux_core.c`, no Zephyr
in it) are tested on the host (`tests/host/test_sshkeys.py`); the MicroPython app registers one while it runs.

**Back-to-back sessions.** Board run: 18 of 20 fast cycles failed, either with `Connection closed` within 10 ms or with `Connection refused`.
The server (`ssh_server.c`) had a listen backlog of 1 and, when no client slot was free (one slot here, still held by the session that
just ended), accepted a new connection and closed it at once. Now it stops polling the listen socket while every slot is busy, so a new
client waits in the backlog (`SSH_SERVER_LISTEN_BACKLOG`, 2 here; each waiting connection takes a network context and a handler, so
`ssh.conf` raises `NET_MAX_CONTEXTS` to 10 and `NET_MAX_CONN` to 12, 1.9 KB of internal RAM) and is accepted when the slot is free; the
client waits in its banner exchange, which OpenSSH tolerates (`ConnectTimeout` counts the TCP connect, not the wait). A client that
dropped while queued is accepted all the same and its first read fails, which frees the slot (and `accept()` errors for an aborted
connection no longer end the server). How long a slot stays busy: the channel close goes out when the output is sent
(exec: `ssh_channel_exit()`), the client answers with its own close and a disconnect and closes TCP, and the server frees the slot on
that read: a few round trips, in the order of milliseconds on a LAN (not measured). The session shell is freed by its own thread
(priority 14) a few milliseconds after `shell_uninit()`, and the next session waits for that (`sh_gone_sem`, then `k_thread_join()`)
before it starts a shell, after its key exchange of about 0.5 s, during which the server thread keeps the CPU anyway. Nothing waits on a
timer on this path. `ssh status` shows the numbers of the last session (slot free after the channel closed, shell free after its stop;
also in the log at "client disconnected").

**Second review (fixed).** A session whose channel never opened (an RST after the open request, a failed confirmation, the open result queued during a
key exchange) never got a CLOSED event and kept the only slot for ever; the transport's CLOSED event now marks its sessions and the next client frees
them. The output of a command that outlived its session (the client killed, a new one connected at once) could reach the new client: the
session lookup is under the channel lock, the slot has a generation number that a late job must match, and the shell stays taken until the
orphan command ends. `accept()` backing off no longer stalls the open sessions (the listen socket is left out of the poll for 200 ms instead of
sleeping), the keep-alive toggle moved to the server thread (no other thread touches a socket that may be closed or reused) and the transport
is closed before its socket. A command on the work thread that submits a key request no longer waits for a shell submitter that waits for the work
thread. The private scalar buffer is wiped on every path, and a REPL's `closed()` runs under the registry lock (said in `console.h`).

**Review fixes.**
- *A killed client wedged the shell.* A shell writer waits without a limit for room in the channel (`shell_pend_on_txdone()`); when the client
  went away mid-output the channel never had room again and every later exec was answered "the previous command is still ending". The
  session is marked closing under a lock (`ch_lock`) when its channel closes, the shell's writers are woken (`SHELL_TRANSPORT_EVT_TX_RDY`)
  and a closing session drops the output at once. Every call into a channel from another thread than the server's takes that lock and finds the
  session open or closing, so a writer of lower priority can no longer use a channel the server thread has closed and reset for the next
  client. HIL test: five clients killed mid-output, then a normal command.
- *One idle connection locked everyone out.* The server closes a connection that has not logged in after `SSH_SERVER_LOGIN_GRACE_TIME` (30 s here),
  checks every second (it woke every 10 s and checked nothing), and enables TCP keep-alive on the clients (30 s idle, 3 probes 10 s apart) to
  free the slot of a client that vanished. HIL test: an idle TCP connection, then a login that must work within the grace time and a margin.
- *Accept errors.* Out of sockets or buffers (`ENFILE`, `EMFILE`, `ENOMEM`, `ENOBUFS`) the server waits and goes on; if its thread ends all the
  same `sshd.c` starts it again (`ssh status` says `NOT RUNNING` meanwhile). A failed transport start no longer leaves a closed descriptor in the
  poll set.
- *Ed25519 without the signing key* would have failed every login: the build now stops (CMake) when `SSH_USER_KEY_ED25519` is set and the verifier is
  not built.
- *Requests after a timeout:* a key command that outlasts the 20 s wait stays the work thread's until it ends; new ones get `-EBUSY`, and the answer
  text is copied out under the lock. `authorized_keys` lines with control bytes (a newline in an exec command, which would have been written as
  a second, unchecked line) are refused. The private host key scalar is wiped from RAM after it was imported and after it was saved.
  The registered console's callbacks are called under `cmux_lock()`. `ssh status` shows the unused stack of `sshd_work` after its commands.
- *Stream rule over SSH:* HIL test `test_ssh_key_file_changes_are_refused_while_a_stream_runs` runs `build-clanker/host/esdr_usb ... rx` (20 MS/s) in the
  background (skipped without the tool; `ESDR_USB_SERIAL` names the board). By hand: start that stream, then `ssh <host> 'ssh keys reload'` must say
  `refused`, `ssh key list` works, and after the stream ends the reload works.

**Single core: SSH and the stream.** The board has one core (the SMP experiment, above, made it worse), so network work costs the USB stream
gaps. Measured on cb1 at 20 MS/s over USB HS, 60 s each, with the user's rule that it is acceptable for USB and the network not to work
perfectly at the same time:

| during the 60 s | gaps |
|---|---|
| an idle SSH session open (300 s run) | 0 |
| 10 exec logins, one every 5 s | 30 |
| 10 commands in one open interactive session, one every 5 s | 61 |
| 11 pings, one every 5 s | 15 |
| the same pings with the phase 2 image (before SSH existed) | 28 |

The per-packet work of the network stack on the one core costs gaps, and that came before SSH. Use SSH and MCUmgr when no stream runs; an open
idle session costs nothing (300 s at 20 MS/s: 0 gaps, with and without FPU sharing, once the keep-alive is paused during a stream). A login costs about 0.5 s of CPU at priority 10. `ssh key list` works during a stream (it prints the table in RAM, with
a note that the file is not read then); `ssh keys reload`, `ssh key add` and `ssh key remove` are refused (below).

**Keep-alive and the stream.** The TCP keep-alive probes of an idle session (`ssh.conf`: 30 s idle, 3 probes 10 s apart) cost the stream a gap each
on this core (cb1, 300 s at 20 MS/s with an idle session open and the keep-alive always on: 4 gaps, one a minute; none
without the keep-alive). So a system work queue item looks once a second whether a stream runs and pauses them then (`ssh_server_set_tcp_keepalive(false)` sets a flag that
the server thread, which owns the sockets, applies within a second to the open connections and to new ones (`SO_KEEPALIVE` cleared); Zephyr's TCP stops probing at once, its timer fires once more without
sending), and starts them again when the stream ends. A client that vanished during a stream is found after it ends; the login grace time
still protects the slot from clients that never log in. (Zephyr's `keep_alive_timer_stop()` cancels the wrong timer, `fin_timer`, so a pause
only relies on the probe timer finding `keep_alive` cleared, which it does.)

**A killed host program.** A program that is killed or crashes does not stop the device's ring, which then runs with nobody reading it. Until
this was fixed that left `multiapp_net_stream_busy()` true until a later client started and stopped a stream cleanly (measured on cb1: a
SIGTERM to `esdr_usb` kept `ssh keys reload` refused for more than 50 s, and MCUmgr's image and file commands with it). Now a ring that
runs counts as a stream only while the host finishes IN transfers of the SDR's USB class (`multiapp_osmosdr_last_in_ms()`, noted in
`usb_sdr_in_done()`; the rule is `stream_consumer_live()` in `src/streamgate.h`, tested on the host with wrap-around of the 32 bit uptime,
a stale transfer of an earlier stream, a consumer that stops and a slow one). The window is 5 s: with no finished transfer for 5 s,
counted from the ring's first look while there has been none, the flash is free, so updates and key changes work 5 s after the program
died (the HIL test allows 10 s). A host that pauses its reads for more than 5 s looks gone and a flash write may then take samples from
the stream that resumes; a shorter window made an MCUmgr upload (its first chunk erases the slot) run into a resumed stream. The ring
itself keeps running; whether osmosdr_hs should stop it when the host went away is a question for its owner. A ring in a boot without
that USB class (an app that does not stream to the host) is a stream for as long as it runs.

**SMP.** The SSH loader code (`sshd.c`, `console_mux.c`) is not SMP safe: the PSA exclusion is by thread priority, which holds on one CPU only, and
its flags and tables have no locks against a second CPU. The S31 loader is single core; both files have `BUILD_ASSERT(!IS_ENABLED(CONFIG_SMP))`,
so an SMP build stops until the locking is done. (The apps and the rest of the loader keep their own SMP rules.)

One Zephyr shell session or command at a time (one instance, a 3 KB stack in the LP RAM): another one reads `The shell is in
use by another SSH session.` and is closed. The server takes one connection (`SSH_SERVER_MAX_CLIENTS=1`: 10.5 KB each; a second
connect waits until the first ends). When the client's input ends (EOF: `ssh <host> shell < file`) the board closes the
channel at once, before any output the shell still has to write: keep the input open (a terminal, or a pipe that waits) until
the answer is there; an exec command is not cut by it (`ssh -n` is fine). A command that outlasts its session (the client left)
is let run to its end, its output dropped, and then its shell is taken down. The commands run at the shell's priority and may touch the flash
(its stack is not in PSRAM); the stream rule below covers what the key commands do, the other commands are the board's shell
commands and check for themselves.

### What is refused when

| when | what |
|---|---|
| always | password login (not offered: the server's userauth failure lists `publickey` only); a key that is not in the table; a key of another type, RSA included; file lines with options; subsystems |
| a stream runs (`multiapp_net_stream_busy()`, as MCUmgr's image and file groups) | `ssh key add`, `remove`, `keys reload` (all read or write the volume); saving a new host key (done later). Logins, `ssh key list`, `ssh hostkey`, `ssh status` and the rest of the shell go on: they touch RAM only |
| the host is writing to the drive, or another claim holds the lock | the same commands: `refused: a stream runs, or the PC is writing to the drive` (-EBUSY) |
| the host key is being made (a moment) | the key commands: `the SSH server is not ready yet`; no logins (the server is not started) |

The shell commands a logged-in user runs are the board's shell commands: `multiapp ...`, `stage ...`, the file system
shell if it is built in and the kernel ones; none of them checks the stream rule today except the loader's own claims. The session
is as trusted as the CDC-ACM shell.

**The stream predicate (`stream_busy()`, `src/netsvc.c`, `src/streamgate.h`).** Busy while a ring runs and the host finished an IN
transfer less than 5 s ago (the first 5 s of a ring count as busy, a killed client is free after 5 s). Board run, 2026-11-27: `ssh status`
said "allowed" at moments of a live stream and a key file was read. Cause: `osmosdr.c` stamped a transfer with `k_uptime_get_32() | 1U`,
which rounds an even millisecond up by one: a caller whose "now" was in that millisecond saw the transfer 1 ms in the future, its unsigned
age wrapped and the consumer read as gone. Now the exact uptime is stored, and `stream_consumer_live()` takes a stamp slightly after "now" as
age 0 (`test_streamgate.py`). A ring that is off between two runs of one stream had been guarded by a 3 s grace in a first version; the
counters showed the ring-off branch never fired during live streams, so it was dropped. A ring that goes off and on between two looks of the predicate is a new stream: the library exposes no run counter (only `esp_sdr_diag16_active()`, a flag), so
the loader stamps every control OUT of the host (`multiapp_osmosdr_last_ctl_ms()`: the SET_MODE that starts or restarts a stream, a retune) and treats one newer
than the ring's first sighting as a new first sighting. A run counter in `lib/esp_sdr` would make this exact. `ssh status` prints the inputs of the last verdict
(ring running, last IN age, ring seen age) and how often each branch said no (no ring, no consumer), and the oldest IN age of a live stream.

### Costs and placement

| what | where | size |
|---|---|---|
| server object (`ssh_server_instances`: thread, 6 KB stack, one connection) | internal (kernel objects) | 17040 B |
| `sshd_work` stack (host key, key file, PSA imports, the commands of exec requests) | LP RAM (it writes the flash) | 6144 B |
| session shell stack and history bytes (`ssh_sh_stack`) | LP RAM | 3072 + 512 B |
| session shell instance (`ssh_sh_ctx`, 1 KB command buffer, 1 KB `temp_buff`) | internal | 2244 B |
| key table, key buffer, line buffer, request, exec command (`entries`, `der`, `line_buf`, `req`, `exec_cmd`) | internal | 1216 + 640 + 1024 + 1128 + 256 B |
| the command buffer and RX ring of the CDC-ACM/UART shell, grown for long key lines | internal | about 2.5 KB more |
| PSA key slots (24), file descriptors (20), fdtable, `ZVFS` | internal | about 2 KB |
| mbedTLS heap (`_mbedtls_heap`, `MBEDTLS_HEAP_CUSTOM_SECTION`, `net_psram_s31.ld`) | PSRAM | 65536 B (was 131072 for RSA key generation; the key exchange of a login is the largest user now; the peak is not measured) |
| code (mbedTLS and PSA ECDSA and curve25519, the SSH library) | flash | about 70 KB more |

Group 0 free above the image (the libc arena) was 29440 B with SSH (UART variant 32000), from 70016 before SSH: 40.6 KB, 17 KB of it the server's object (the 6 KB
stack included). With MicroPython's imports and FPU sharing (phase 4) it is 23808 B (UART variant 25984) now. LP RAM used: 30116 of 32768 B (about 830 B left), from 20388. Dropping RSA (the ECDSA build before it had 31744 B and the same LP RAM) saved
about 20 KB of instruction flash (`irom0` 455168 to 434688 B) and 1 KB of data flash, 512 B of internal RAM, nothing in LP RAM or PSRAM; the signed image
file shrank by 1.1 KB only, its segments being 64 KB pages. The checks that hold the rules
(`scripts/tcm_groups.py --multiapp`: `ssh_sh_stack` and `sshd_work_stack` in the LP RAM and never PSRAM, `_mbedtls_heap` in PSRAM,
`ssh_server_instances` and `ssh_sh_ctx` internal) run after every link. The mbedTLS heap is a plain buffer that mbedTLS formats at
`POST_KERNEL`, after PSRAM works (PRE_KERNEL_1 priority 40; the other placements in `net_psram_s31.ld` are stacks and data pools);
k_heap and slab storage never go there. The SSH server thread runs at 10 like the network threads and `sshd_work` at 14 (the shell's), all
below the app (0, 1) and the USB threads (8); a login's signature check runs on the extension-signature worker at 10 for the
Ed25519 case. The server thread's unused stack after the sessions was 3872 of 6144 B on the board (above); the current figure is in `ssh status`
(`CONFIG_INIT_STACKS`), and `sshd_work`'s are logged once the keys are loaded.

### Tests

Host (`tests/host/test_sshkeys.py`, in `scripts/run-host-tests.sh`): `authkeys.c` and `console_mux_core.c` built for the host;
SHA-256 against `hashlib` for the block edges; fingerprints of RSA (listed, never used), ed25519 and ECDSA keys against `ssh-keygen -lf`;
authorized_keys lines (CRLF, comments, options, ed25519, ECDSA P-256 and other curves, broken base64, a wrong type name, too long, even
modulus); the raw key data, the SPKI DER against OpenSSL's, the wire blob from PKCS#1 and from a point against OpenSSH's; the
console registry (default shell, register, `-EBUSY`, exec never gets a console, unregister tells the glue under the lock).

Board (`apps/multiapp/pytest/test_multiapp_s31.py`, with the OpenSSH client of the host, `-i key -o StrictHostKeyChecking=no
-o UserKnownHostsFile=/dev/null`): the fingerprint of `ssh hostkey` is the one the client records, an ECDSA key; logins with an
an ed25519 and an ECDSA key made in a temp dir and added with `ssh key add`; `ssh <host> 'kernel version'` and
`'multiapp list'` over exec with their output and status, an unknown command's status; `ssh <host> 'mcumgr arm 1'` and an MCUmgr
echo after it; the interactive shell by `ssh <host> shell` and by a plain `ssh -T <host>`; an unknown key of each type refused (RSA included), an RSA line refused by `ssh key add`, an over-long command answered on stderr, 20 rounds of fast
exec sessions with key add and remove in which every command must succeed, followed by `multiapp crash`; three concurrent clients that must all be served; killed clients and an idle connection that must not wedge the shell
or a login; the stream rule over SSH (it starts `esdr_usb` and skips without that tool);
password login not offered; a subsystem refused; `ssh status` and an option line refused by `ssh key add`; the host key's
fingerprint the same after `kernel reboot cold` over SSH (last). The keys are removed at the end (`ssh key remove <comment>`). The REPL path has its own tests ([Phase 4](../network-services-repl.md#phase-4-the-micropython-repl-over-ssh)).

### Setup

```
# once, on the PC: a key for the board (ed25519 or ECDSA P-256; RSA is not taken)
ssh-keygen -t ed25519 -f ~/.ssh/id_esdr
# on the board's shell (CDC-ACM or UART): the host key's fingerprint, the key
ssh hostkey                                        # note SHA256:...
ssh key add "<contents of ~/.ssh/id_esdr.pub>"
# on the PC: the first contact shows the same fingerprint
ssh -i ~/.ssh/id_esdr -o IdentitiesOnly=yes esdr0123456789ab.local            # or the address
ssh -i ~/.ssh/id_esdr esdr0123456789ab.local 'mcumgr arm 10'                   # one command
```

Not measured: the generation time of the ECDSA key ("well under a second"), the stack headroom of the session shell, the mbedTLS
heap's peak. Logins with each key type from OpenSSH, exec
output and status, and a cold reboot (`kernel reboot cold`) that keeps the host key are tests of the suite; a warm reboot is not.
