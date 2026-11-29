## Phase 2: own signing key and MCUmgr over UDP

Status (2026-11-27): run on the boards (cb1, cb2): MCUboot with the own key, the gate, uploads and files, signed
extensions, the stream rules; see "Board results" and "What ran and what did not" below. The internal RAM comes from the group 3
heap below.

### The signing key

Until now every image was signed with MCUboot's public development key (`root-*.pem` in the MCUboot
tree), which protects nothing. The S31 multiapp takes its own ED25519 key, kept outside the repository, when
`ESDR_SIGNING_KEY` names it; without the variable it is built with the development key. Make the key (the path is
only a suggestion) and point the variable at it:

```
mkdir -p ~/.config/esp-sdr/keys && chmod 700 ~/.config/esp-sdr/keys
nix-shell -p mcuboot-imgtool --run \
  'imgtool keygen -k ~/.config/esp-sdr/keys/esdr-mcuboot-ed25519.pem -t ed25519'
chmod 600 ~/.config/esp-sdr/keys/esdr-mcuboot-ed25519.pem
export ESDR_SIGNING_KEY=~/.config/esp-sdr/keys/esdr-mcuboot-ed25519.pem
```

There is no second copy: whoever loses the key reflashes MCUboot over the UART. Never print, copy or commit
it; the public key is compiled into MCUboot (not secret).

- `apps/multiapp/Kconfig.sysbuild` sources `lib/app_common/sysbuild/Kconfig.signing`, which defaults
  `SB_CONFIG_BOOT_SIGNATURE_TYPE_ED25519` and `SB_CONFIG_BOOT_SIGNATURE_KEY_FILE` for the board
  `esp32s31_function_coreboard` (`SB_CONFIG_ESDR_SIGNING`, which any other app turns on the same way:
  source that file ahead of `share/sysbuild/Kconfig`, `include()` `lib/app_common/sysbuild/signing.cmake`).
- `ESDR_SIGNING_KEY` names the key file. A file that does not exist fails the configure step with the
  recipe above (`signing.cmake` checks that it exists; it never reads it).
- Without `ESDR_SIGNING_KEY`, Zephyr's own default applies: MCUboot's development key (`root-ed25519.pem` in its
  tree), and the configure step prints a boxed warning, as anybody can sign an image that bootloader boots. That is
  the right build when nothing is flashed: CI (`.github/workflows/build.yml`, the runner has no key), a clone
  without the key, and the Nix release, whose S31 CoreBoard multiapp is marked bench only. It also serves to check
  that an image signed with the development key is refused by a bootloader built with the own key (`s31-qol-devkey`
  is such a build: its bootloader accepts dev-key images, the product one does not).
- The build directory's `.config` remembers the key file of its first configure. Remove the build directory when the
  key changes: `signing.cmake` stops a configure whose `ESDR_SIGNING_KEY` differs from the remembered file, and
  warns when the variable is unset but the remembered file is not the development key.
- No downgrade prevention: any image signed with the own key may be uploaded, an older one included.
- The version of an image is VERSION's `major.minor.patch` plus a build number that is the git short hash of the
  app's tree, 8 hex digits, the whole 32 bits (`git rev-parse --short=8 HEAD`, the first 8 characters). Bit 15
  (0x8000) of the patch field is set when the tree has uncommitted changes (tracked files), so a dirty tree
  reads `0.2.32768+<hash>` in the raw version. `signing.cmake` computes both and sets
  `CONFIG_MCUBOOT_IMGTOOL_SIGN_VERSION` of the image (imgtool `--version X.Y.Z+<number>`). Everything that
  prints a version decodes it like git: `0.2.0 (g01a2b3c4-dirty)` in `west mcumgr list`, `multiapp info` and the boot
  banner, always 8 hex digits with leading zeros (`src/gitver.h`, `mcumgrlib.version_text()`); without the
  sysbuild version the loader prints VERSION's. A new HEAD (a commit, a checkout) re-runs the configure (CMake
  depends on the HEAD and branch files), so every `west build` after it re-reads the hash. The dirty flag is the
  state at the last configure: edits of tracked files after it do not re-run it (a pristine build or `cmake .`
  in the build directory refreshes it). The key check also gives the boxed warning for any key under the
  MCUboot tree or named `root-*`.
- MCUboot with ED25519 (tinycrypt, `CONFIG_BOOT_ED25519_TINYCRYPT`; imgtool 2.4.0 signs it) is 61904 bytes
  with the defaults against the 57344 of its partition at 0x2000 (RSA-2048 was 52080). `lib/app_common/sysbuild/mcuboot_s31.conf`
  cuts it to 55856: no log and printk (`LOG=n`, `PRINTK=n`: it printed at level 0 anyway), no GPIO driver
  (about 2 KB with the interrupt allocation it pulled in; MCUboot has no use for it), no ASN.1 parse of the public
  key (`BOOT_KEY_IMPORT_BYPASS_ASN`) and `-msave-restore`. Each saves its share, none alone fits. It boots on
  the board (cb2, below). Kconfig warns about the
  choice `MCUBOOT_LOG_LEVEL_OFF` once (harmless).

### MCUmgr over UDP

`lib/app_common/net/mcumgr.conf` (appended after `net.conf` by `sysbuild.cmake`, S31 CoreBoard only): the UDP transport
on port 4996 for IPv4 and IPv6, no DTLS (the gate and the signature are the protection), groups
`img` (upload, list, test, confirm, erase), `os` (echo, reset, MCUmgr parameters, info, bootloader info) and
`fs` (upload, download, status, CRC32; not SHA-256, which would pull the PSA crypto library). No shell group.
Frames are 1444 bytes (1492 router MTU less IPv6 and UDP headers; the stack never fragments IPv6), two buffers. The
UDP thread and the work queue run at priority 10 like the network threads. The work queue runs the handlers,
which write the flash (the cache is off meanwhile), so its stack and the two buffers are in the LP RAM
(`multiapp_lpram_s31.ld`), never PSRAM. `scripts/tcm_groups.py --multiapp` checks that.

zcbor, which MCUmgr needs, is a west project now: `west.yml` lists it in the allowlist (`modules/lib/zcbor`, the
revision Zephyr pins). Until the main checkout's manifest has the line, the build needs
`-Dmultiapp_ZEPHYR_EXTRA_MODULES=<workspace>/modules/lib/zcbor` after `--`.

### The arm gate (`apps/multiapp/src/netsvc.c`)

The board refuses every command until it is armed on a shell (the CDC-ACM or UART shell, as `tx arm` does).
A refused command is answered: the MCUmgr error "access denied" (rc 11) comes back, and nothing else happens (the
first board test saw "no answer" only because the client then could not decode the indefinite-length CBOR of the
reply and dropped it):

| shell | effect |
|---|---|
| `mcumgr arm <minutes>` | 1 to 60, MCUmgr commands are served until then (arming again restarts the time) |
| `mcumgr disarm` | closes the gate |
| `mcumgr status` | gate, seconds left, whether image uploads are allowed |

A reboot disarms (RAM only). Refused, and logged (`mcumgr: refused ...`, one line a second, the rest counted):

| when | what | answer |
|---|---|---|
| disarmed or expired | every command, any group (`MGMT_EVT_OP_CMD_RECV`) | access denied |
| a stream runs | every command of the image and file groups, reads included: list, state, upload, erase, test, confirm, file read, stat, hash, write (`MGMT_EVT_OP_CMD_RECV`, and `MGMT_EVT_OP_IMG_MGMT_DFU_CHUNK`) | "streaming: flash access refused" (rc 256, `MGMT_ERR_EPERUSER`; the volume busy answer is rc 10) |
| any time | file access outside `/FLASH:/`, or with a `..` element (`MGMT_EVT_OP_FS_MGMT_FILE_ACCESS`) | access denied |
| the host is writing to the drive and its disk access does not end in 2 s, or another user holds the volume | a file command | busy (rc 10, `MGMT_ERR_EBUSY`); the volume would not mount: unknown (rc 1) |
| the build cannot verify extension signatures | writes of `*.llext` files | access denied |

"A stream runs" means a ring is running and, for the SDR's USB class, that the host keeps reading it (see below): a ring is running: the radio module's `esp_sdr_diag16_active()` or `esp_sdr_ring_active()`
(`multiapp_ring_running()`, the same predicate that keeps the host's drive away), checked at each command, or an open
`multiapp_stream_hold()`: an app that streams otherwise (vrt_49_2, when it is a multiapp app) calls it at start and
`multiapp_stream_release()` at the end; nothing calls it yet. An SDR host that is connected but not streaming allows
commands (first version: `usb_sdr_enabled()`, true whenever a host attached, refused everything; board 2026-11-26).
A stopped stream allows commands again at once.

A transfer (an upload or a download) claims the volume with its first command (`MGMT_EVT_OP_CMD_RECV`) and keeps it
across its chunks: fs_mgmt keeps its file open between them, so a claim and mount that ended with each command left it
a dead handle (first board test of the rebase: `fs get` of 6224 B failed). It ends when fs_mgmt reports the transfer
done (`MGMT_EVT_OP_FS_MGMT_FILE_ACCESS_DONE`), when a stream starts (`multiapp_stream_hold()`, or the next refused
command), or 4 s after the last command (fs_mgmt closes an abandoned file after 3 s, `mcumgr.conf`). The short
commands (stat, hash, crc) take the volume for themselves and give it back at their end, so that `multiapp run` or
`multiapp stage load` right after a `west mcumgr fs put` (which ends with a crc request) finds it free; the loader
also tries its claim three times. A thread of its own, `mcumgr_fs_hold` (internal 3 KB stack), takes and gives the
claim, as a mutex wants its owner to give it; the MCUmgr thread does the file IO under it.

A new transfer, once the last has ended, gets a mount of its own (the volume is given back and claimed afresh):
reusing a held mount for the next transfer failed on the board, a get after a put and a get of another file after a
get ("unknown", rc 1; the same get worked 5 s later). While fs_mgmt may still have a file open (the last
transfer command is less than 3.5 s old: an abandoned upload, say) the mount is never given back, so that
fs_mgmt closes its file on a mount that is there (a lost-cluster risk otherwise); a command that needs more than the
held claim has is answered busy then.

Through `multiapp_drive_fs_begin()` / `_end()` in `drive.c`, which wrap the loader's claim API
(`multiapp_drive_read_begin()` / `_write_begin()`, `src/drive_proxy.c`, "Writers and readers of the volume" in
`doc/apps/multiapp-internals.md`) and mount and unmount the volume, as nothing stays mounted between claims. The
claim takes the volume from the host instead of refusing. A transfer hides the drive from the host (the write claim: no
medium, for the transfer and at least 3 s after), with a read-only mount for a download and a read-write one for an
upload: a read claim would leave the host's disk accesses waiting, and they wait for 10 s at most (`DRIVE_GATE_MAX_MS`)
before they fail, which a long download outlasts. The short commands take a read claim. There is no fs delete or mkdir
over MCUmgr (fs_mgmt has none here). The claim waits up to 2 s for the host's disk access in flight to end. Answers:
`-EBUSY` (the host's access did not end) and `-EAGAIN` (another user holds the lock) are "busy" (rc 10); `-EDEADLK`
cannot happen here (the MCUmgr thread is not the USB thread); a failed mount is "unknown". FatFs is not reentrant,
and the same lock orders the app loader's reads (`multiapp_drive_read()`) and `multiapp stage load`. In a boot
without an app that has the drive on the bus the claim is only the lock.

Why reads too: on the board (cb1, 20 MS/s) a file read of 3 KB during a stream cost about 2 gaps: flash reads
stall the cache as writes do. Only the os group (echo, parameters, info) runs from RAM and stays open. This is a
rule for every network way into the flash while an app streams, the SSH key file access of phase 3 included (SFTP, once
planned as phase 5, was not built): refuse them with the same "streaming" error, and take the check from `stream_busy()` (`netsvc.c`).

### `west mcumgr`

`scripts/west_commands/mcumgr.py` with a small client of its own, `mcumgrlib.py` (a CBOR subset and the 8 byte header):
smpmgr 0.18.0 does speak UDP but cannot choose the port (it always uses 1337), and the dev shell has no cbor2.
Targets: `-t <IPv4|IPv6|name>` (`fe80::1%eth0` for link-local; `esdr<mac>.local` needs mDNS on the host), port 4996.
Tests: `tests/host/test_mcumgrlib.py` (CBOR vectors from RFC 8949, framing, chunking, TLV hash, a UDP loopback board).

A network update, start to end (the gate closes at every reset, and the new image boots on trial):

```
# shell: mcumgr arm 10
west mcumgr -t <host> upload build/multiapp/zephyr/zephyr.signed.bin   # marks it for a test boot
west mcumgr -t <host> reset                                            # swap, trial boot of the new image
# wait for the board (DHCP: ping it), then on its shell: mcumgr arm 10
west mcumgr -t <host> confirm                                          # within 2 minutes, else it reverts
```

```
# on the board's shell: mcumgr arm 10
west mcumgr -t esdr0123456789ab.local echo hello                  # is the gate open
west mcumgr -t <host> list                                        # slots, versions, hashes, flags
west mcumgr -t <host> upload build/multiapp/zephyr/zephyr.signed.bin   # uploads, marks for a test boot
west mcumgr -t <host> reset                                       # swap, boots the new image on trial
west mcumgr -t <host> confirm                                     # once it runs: permanent (else it reverts)
west mcumgr -t <host> upload image.bin --confirm                  # permanent at once (no revert)
west mcumgr -t <host> fs put app.llext /FLASH:/app.llext
west mcumgr -t <host> fs get /FLASH:/hello.llext hello.bin
west mcumgr -t <host> fs stat /FLASH:/app.llext                   # also: fs crc
west mcumgr -t <host> info                                        # MCUmgr buffers, bootloader
```

The image must be signed with the own key (the build's `zephyr.signed.bin`); the tool checks the MCUboot header
and finds the image hash itself. A dev-key image uploads fine and MCUboot then refuses to boot it.
An unconfirmed image reverts: the trial watchdog (`APP_TRIAL_WATCHDOG`, as with `west dfu`) resets the board when
the time is out. The shared default of `APP_TRIAL_TIMEOUT_S` is 60 s (`lib/app_common/Kconfig`, the other apps keep it);
the S31 multiapp (`socs/esp32s31_hpcore.conf`) sets 120 s: a reset closes the gate, so the re-arm on the shell
and the confirm are by hand after the reboot and the DHCP lease (measured: the board answers MCUmgr about 9 s after
the reset, a confirm by hand takes 10 to 25 s). The board resets at an uptime of
`APP_TRIAL_TIMEOUT_S` (the boot log says "trial boot: reverts at uptime N s"; the uptime starts after MCUboot's
swap, which adds its own time). Measured (2026-11-26): with 300 s set, the first build reverted at 162 s:
the Zephyr watchdog driver (`modules/zephyr/drivers/watchdog/wdt_esp32.c:41`, prescaler 40000) ticks 0.5 ms on the
S3 (APB clock) but 1 ms on the S31, C6 and P4 (40 MHz XTAL; the HAL's default there is 20000), and the old code
fed the liveness watchdog only until `TRIAL_S / 2` assuming 0.5 ms everywhere. `app_usb.c` now allows for the
chip (`WDT_REAL_MS`). Effect on the other users of that code, for 60 s: S3 apps with the liveness watchdog
reverted after about 32 s and now after 60 s; S3 apps with only the trial watchdog after 30 s, now 60 s; C6 and
P4 apps with the liveness watchdog after about 34 s, now 60 s. A
`confirm` that is allowed without `mcumgr arm` in a trial boot (a gate that opens for that one command) was
considered and not implemented.

Errors name what is known: access denied is the same code for a closed gate and for a path outside `/FLASH:/`,
so the tool says both.
