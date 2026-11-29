## Phase 3: SSH server

`apps/common/net/ssh.conf` (added after `mcumgr.conf` by `sysbuild.cmake`, S31 CoreBoard only; it needs MCUmgr, whose
`netsvc.c` holds the stream rule): the Zephyr SSH server (`subsys/net/lib/ssh`, experimental) on TCP port 22, IPv4 and IPv6
(the server's socket takes both; `NET_IPV4_MAPPING_TO_IPV6` is selected by it, MCUmgr's sockets keep their own port space),
public key login only, the Zephyr shell on the session. Run on the boards (cb1 and cb2); the HIL tests are
in `apps/multiapp/pytest/test_multiapp_s31.py` ("SSH"). The sections below mix the board findings of the first versions (an RSA
host key, since removed) with the current rules; where a number is old, the text says so.

Is SSH always on? Yes: the server starts at boot, once there is a host key, and needs no `arm` of its own. A key that is
not in the key table cannot log in, and an empty table (no `authorized_keys`, a fresh board) means nobody can: the
authorisation is the file on the volume and the board's own shell. `mcumgr arm` and `mcumgr disarm` work from an SSH
session like from the CDC-ACM or UART shell, so the session is the authenticated channel that opens the update path
(`ssh <host> 'mcumgr arm 10'`, then `west mcumgr ...`).

### Board results of the ECDSA version

The ECDSA host key is made in well under a second and replaced the stored RSA key (cb2 had finished its RSA key after about 40 minutes); the
fingerprint is the same after resets, and OpenSSH's `known_hosts` matches `ssh hostkey`. ed25519 and ECDSA logins work, an unknown key is
refused, password login is not offered (`Permission denied (publickey)`), exec output and status come back (0, and 8 for an unknown command),
`mcumgr arm 1` works over SSH. A connection takes about 0.6 s (the key exchange). Stacks: `sshd_work` had 1472 of 6144 bytes unused after boot, the server thread
3872 of 6144 after sessions. What the boards found, and what changed after it:

- **A crash with sessions back to back** (`ssh key remove`, `ssh key add`, a login with that key, as separate exec sessions): `fatal error 0:
  thread ssh_sh`, `z_swap`, a load fault with `mepc` 6, the thread's saved context overwritten. Cause: the session shell is one Zephyr shell
  instance, and its thread object is made again by every `shell_init()`. `shell_uninit()` is asynchronous: the shell thread runs the uninit
  callback (where `console_mux.c` marked the shell free) and only then aborts itself (`shell.c`, `kill_handler()`). The server thread has the higher
  priority, so a new session ran in between and `shell_init()` made the thread again while the old one was still alive. Now a new session
  waits for the callback (`sh_gone_sem`) and then `k_thread_join()`s the old thread before it starts the shell; Zephyr's own SSH shell backend
  has the same window. HIL test `test_ssh_fast_exec_cycles_all_succeed` (20 rounds of remove, add, login, command; then `multiapp crash`).
- **Over-long exec commands** (more than 255 characters) and a busy shell no longer drop the connection: the request is accepted, the answer is
  a line on stderr and the exit status is 1.
- **The first connection after a boot** (39.6 s once, `Connection closed` once): the server now starts after the key file was read (a few tries,
  then it starts anyway and the work thread keeps trying), so an early login does not meet an empty key table. The cause of the slow first
  connection is not proven: on the test PC
  two interfaces share the subnet and the first IPv4 packet to a freshly booted board is often lost until ARP settles (the same as for
  MCUmgr, `west mcumgr` notes); `ssh -o ConnectTimeout` retries cover that.

### The Zephyr server and the patches this phase needed

First run on the boards (cb1, cb2): an RSA 2048 host key was still being made after 20 minutes (GDB: `ssh_keygen` ->
`mbedtls_rsa_gen_key` -> `mbedtls_mpi_is_prime_ext` -> `mpi_check_small_factors` -> `mbedtls_mpi_gcd`, the constant-time
GCD of mbedTLS, about 2400 iterations per candidate), and at the shell's priority and above it starved the shell and the log.
So the library got these changes (modules/zephyr, branch `zsdr`, one commit each; all but the first two are upstream-style
candidates):

- **ECDSA P-256 keys** (`ecdsa-sha2-nistp256`, `SSH_HOST_KEY_ECDSA_P256`, on by default) for the host key and for users, with
  PSA (`ssh_keygen(..., SSH_HOST_KEY_TYPE_ECDSA_P256, 256)`, `SSH_HOST_KEY_FORMAT_RAW` to import and export the 32 byte scalar
  or the 65 byte point). A server only offers the host key algorithms that fit its host key's type (an RSA host key still
  works where RSA is built in: `rsa-sha2-256`). The multiapp host's host key is ECDSA: made in a moment, and it is what OpenSSH prefers.
- **Ed25519 user keys** (`ssh-ed25519`, `SSH_USER_KEY_ED25519`, off by default): the library has no Ed25519 code and does not
  pull any in; the application provides `int ssh_ed25519_verify(pub, msg, len, sig)` (`zephyr/net/ssh/keygen.h`), which gets the
  whole signed message. `sshd.c` implements it with MCUboot's fiat `ED25519_verify` that the host links for the extension
  signatures (`extsig.c`: `multiapp_ed25519_verify()`), on that file's worker thread (the verifier needs a 3.1 KB frame and
  4.3 KB of stack in all) at priority 10 instead of its 5. Ed25519 cannot be a host key.
- **The exec command and the subsystem name** reach the channel callback (`ssh_channel_event_channel_request.data`), and
  `ssh_channel_exit()` ends a server channel after the command: once the TX data is out it sends `exit-status`, EOF and close.
- `SSH_SERVER_THREAD_PRIORITY` (default 5, the old fixed value; 10 here) and `SSH_SERVER_STACK_SIZE` (default 4096; 6144 here).
- The authentication methods the server lists follow how it was started: no `password` without a password, no `publickey`
  without authorized keys (and a request for a method that is not allowed is refused).
- **RSA optional** (`SSH_HOST_KEY_RSA`, default y): with it off the PSA and mbedTLS RSA options, the DER and `mbedtls_pk` code and the rsa-sha2
  algorithms are not built. The multiapp host turns it off (user decision: no RSA host key, no RSA user keys): `ssh-rsa` lines in
  `authorized_keys` are listed with their size and `NOT USED`. Built both ways (`tests/net/lib/ssh/ssh_server` with it on, the scratch key test
  with it off); the client, which signs with RSA only, has no public key authentication without it.
- `ssh_server_set_banner()`: the text sent before the login (the default is "Welcome to Zephyr OS build ..." and a tilde-dot hint, to every
  session, exec included). The host sends `esp-sdr multiapp 0.2.0 (g<hash>)`; OpenSSH shows it on stderr unless `LogLevel` is below INFO.
- `NET_SHELL_SSH_KEYGEN` (default y): the `net ssh_key` commands, which can print private keys, with their 2 KB buffer; the
  host turns it off.

Still true of the server: key exchange `curve25519-sha256`, cipher `aes128-ctr`, MAC `hmac-sha2-256`, signatures `ecdsa-sha2-nistp256` and `ssh-ed25519` (and `rsa-sha2-256` where RSA is built in); any user name is accepted (the key is the
identity). No RSA in the multiapp host.

**Post-quantum key exchange.** OpenSSH 10 warns `connection is not using a post-quantum key exchange algorithm`, because the server only has
`curve25519-sha256`. The warning is harmless for a board on a LAN; a client silences it with `-o WarnWeakCrypto=no` (or in `~/.ssh/config`:
`Host esdr*` and `WarnWeakCrypto no`). The hybrid `mlkem768x25519-sha256` is not available here: the TF-PSA-Crypto of this tree has no ML-KEM
(only an ML-DSA driver, `drivers/pqcp`, which SSH does not use), and the SSH library would need the key exchange method as well. Not implemented. No locking in the build's mbedTLS (Zephyr's port has no threading layer): PSA calls of two
threads must not interleave. `sshd.c` changes the key table at a priority above the server thread's (the server is blocked
outside PSA then). The per-connection buffers are fixed in `ssh_transport.h` (4 KB key exchange heap, two 2 KB packet buffers,
10.5 KB with the rest). Tests: the library's own `tests/net/lib/ssh` (`ssh_pkt` and `ssh_server`) pass on `native_sim/native/64`
(the 32 bit target needs a 32 bit libc this shell does not have); a scratch test of the new key code (not in the tree:
`tmp/s31-qol/sshkeytest`) checks an ECDSA sign and verify round trip, a signature made by Python's `cryptography` and the
board's format verified by Python, the raw import and export, and the Ed25519 plumbing; `samples/net/ssh` still builds.

### Host key

An ECDSA P-256 key, made by `ssh_keygen()` (PSA) on the first boot with the hardware TRNG (`zephyr,entropy` is the SoC's
`trng0`; `ssh.conf` selects `CSPRNG_NEEDED`, which gives `MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG` with `HARDWARE_DEVICE_CS_GENERATOR`;
`TEST_RANDOM_GENERATOR` is off and `sshd.c` has a `BUILD_ASSERT` for both). Where it lives: **the settings (ZMS, the
`calibration` partition), key `ssh/hostkey`**, the 32 byte private scalar. Why that and not the FAT volume: the volume is the
PC's USB drive, a file there is readable and replaceable by anyone who plugs in (the private key would be a file on a
removable disk), the device never writes it except for what the user asks, and a write takes the drive away from the PC for
seconds. The settings partition is the device's own, already there (calibration, 16 KiB, four sectors), written once. Not
encrypted: flash encryption is not on this board; anyone with the flash chip has the key. A stored key that is not 32 bytes
(the RSA key of the first build, or damage) is replaced by a new ECDSA key, with a warning in the log, and its fingerprint
differs: clients that pinned the old one see a changed key.

`sshd_work` (priority 14, the shell's and the log's, so they take turns with it) makes it and writes it to the settings, after
which the server starts. The log and the UART say `ssh: new host key ecdsa-sha2-nistp256 SHA256:...`. Writing waits for the
end of a stream (`multiapp_net_stream_busy()`: the flash write stops the cache); until then `ssh hostkey` says "NOT saved
yet" and a reset loses it (the loop looks again every 5 s). To get a new key, erase the settings entry (no command yet).

`ssh hostkey` prints the fingerprint as OpenSSH does (`SHA256:` and 43 base64 characters, the same string the client asks
you to confirm on the first contact and `ssh-keygen -lf known_hosts` prints). Check it over the serial or CDC-ACM shell
before trusting the first connection; clients that pin the key (`StrictHostKeyChecking=yes`) then notice a changed key.

### Users' keys

`/FLASH:/ssh/authorized_keys` on the FAT volume (the drive the PC sees, so a PC can edit it directly, and `west mcumgr fs put
authorized_keys /FLASH:/ssh/authorized_keys` writes it over the network), OpenSSH lines: `ssh-ed25519 <base64> [comment]`,
`ecdsa-sha2-nistp256 ...`. Other types (`ssh-rsa`: there is no RSA in this build, `ecdsa-sha2-nistp384`/`521`, `sk-*`, `ssh-dss`) are listed with
their fingerprint and `NOT USED`. Blank lines and `#` lines are skipped; a line with key options (`command=`, `from=`,
`restrict`, ...) is refused as a whole, because none of them would be honoured. Loaded at boot (when no stream runs and the PC
is not using the drive: some tries), by `ssh keys reload` and after every `ssh key add` / `ssh key remove`. Six keys fit
(`CONFIG_SSH_MAX_HOST_KEYS` 7, slot 0 is the host key); more lines are listed as `NOT USED: no free key slot`.

| shell | effect |
|---|---|
| `ssh status` | server, sessions, the Zephyr shell taken or free, the server thread's unused stack after the last session, keys loaded |
| `ssh hostkey` | host key fingerprint (and where it is kept) |
| `ssh key list` | the lines of the file: index, type, bits, fingerprint, comment, `NOT USED: why` |
| `ssh key add <line>` | the line, quoted or typed as it is (the words are joined), appended to the file and loaded; refused when the key is not usable, already there, or a stream runs |
| `ssh key remove <SHA256:... or comment>` | the file is copied without the matching lines, then loaded again |
| `ssh keys reload` | read the file again |

The shell line of `ssh key add` is long: `ssh.conf` sets the shell's command buffer to 1024 characters and the serial
RX ring to 1024 bytes (an ed25519 or ECDSA line is 100 to 200 characters). On a serial or
CDC-ACM shell paste it whole or let the host's terminal send slowly. The file writes take the volume with the write claim
like MCUmgr's transfers (`multiapp_drive_fs_begin(true, true)`: the drive is hidden from the PC for at least 3 s). A PC that
writes to the drive at that moment gets `refused: ... the PC is writing to the drive`.
