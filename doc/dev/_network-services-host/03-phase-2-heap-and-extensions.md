### Memory: the group 3 heap

MCUmgr's stock UDP transport keeps a thread, its stack and a receive buffer per address family in one internal
object (5760 bytes for two), plus the TCP slab that grows with `NET_MAX_CONTEXTS` (+1360), the connection manager
and the image and file contexts: the first build ended 9600 bytes past the ring (0x2F042580). Moving that to
PSRAM or LP RAM is not possible (a thread control block must stay reachable while the flash cache is off, and
kernel objects stay out of LP RAM), so the room comes from where osmosdr_hs's 104 KB of USB batches were:

- `BANK2` (apps.c, `src/bank2.h`; the mechanism of the S3's bank 2) now exists on the S31 too, with TCM group 3
  (0x2F060000 up to the ROM boot stack at 0x2F07AFB0, 110512 bytes; the engine's aperture, the bank, is
  0x1A010 of it) as `bank2_heap`. An app with `BANK2` in `CMakeLists.txt` loads wholly into it (fast text,
  data, bss) instead of `module_heap`; the radio module (`sdr`, 9.2 KB) stays in group 0. Only osmosdr_hs
  has the flag: the boot of an app without it keeps group 3 as the bank. The text of an INTERNAL app
  in that heap is internal RAM, as `.module_fast` needs (the hot swap refuses a kernel outside it).
- `CONFIG_MULTIAPP_MODULE_HEAP_SIZE` goes from 117760 to 16384 (radio module 9.2 KB, about 7 KB for an app's
  fast kernels: rfprobe's hot swap needs at least 1.5 KB of that free). Group 0 gains 101376 bytes.
- The guard: `ext/sdr_up.c` calls `esp_sdr_bank2_reserve()` when the boot lent group 3; from then
  `esp_sdr_bank_usage()` (every capture, loop transmit, transmit, trigger and gapless path) and `esp_sdr_s31_capture()`,
  `_dac_start()` and `_ring_start()` return `-EBUSY`. The diagnostic-bus ring (osmosdr_hs's stream) is unchanged: it
  writes group 2.
- The dump engine does own group 3 for a moment: `dump_setup()` (once, in `esp_sdr_init()`, before osmosdr_hs
  is loaded) and `esp_sdr_s31_diag_start()` (CPU parked and interrupts off, about 64 spins with the engine
  running, then ownership back). In that window nothing reads the heap (that code is NOCACHE IRAM and uses the
  radio module's data in group 0), but the engine may write words at the group's start: the heap therefore begins
  1 KiB (256 words) into the group (`BANK2_GUARD`, `src/bank2.h`), about 16 times what the window can write at 20 MS/s
  (64 spins is some 250 cycles; the real figure was not measured). The heap is 109488 bytes: osmosdr_hs needs
  about 107 KB. USB DMA or another bus master reading group 3 in that microsecond would see the engine's data:
  not measured (board test: a stream with many restarts).

Numbers of the phase 2 build `s31-qol-multiapp` (the product; SSH, MicroPython and FPU sharing came later and took most of the arena, below): end of image 0x2F02EE80 (after the rebase on the hotswap work and the drive's thread, cache and FATFS object going internal; 0x2F029980 before), so 70016 bytes of group 0
(the libc arena up to the ring at 0x2F040000) are free where 512 were; LP RAM 20388 of 32768 used (MCUmgr's part:
stack 3072 and two 1444 byte buffers, 6336 bytes with alignment); MCUboot 55856 of 57344.

| boot | group 0 free | group 3 free |
|---|---|---|
| osmosdr_hs | 70016 B above the image, about 7 KB in `module_heap` | about 2.4 KB in `bank2_heap` (107 of 109.5 KB) |
| rfprobe, capture | 70016 B above the image, about 7 KB in `module_heap` less rfprobe's kernels | 0: the bank (106512 bytes) and 4000 bytes of tail nobody uses |

SSH (phase 3) takes 40.6 KB of the 70 KB in group 0 (below), leaving 29440 B; MicroPython's imports and FPU sharing (phase 4) leave the arena at 23808 B (product) and 25984 B (UART variant) in the current build.

#### App switches and group 3

`multiapp run <app>` switches in place when `switch_ok()` (`apps.c`) allows it, else reboots into the app. The
in-place path (hotswap's unload work) handles a `BANK2` flip on its own: it unloads every module (the radio
module's `multiapp_module_down()` stops the diagnostic bus, so the dump engine is idle), checks that nothing
is left allocated in `bank2_heap`, then re-initialises the heap, or leaves group 3 to the engine, before the
radio module loads again and `multiapp_module_up()` reserves or does not reserve the bank. On the S31 that is
never taken: osmosdr_hs, the only `BANK2` app, has the vendor USB class the capture-bank apps (rfprobe,
capture) lack, so `profile_of()` differs and the switch reboots (`reboot_s31.c` stops the ring's DMA first). To keep
it so if another app gets `BANK2` with the same classes, `switch_ok()` refuses an in-place switch on the S31 whenever
the new app's `bank2` differs from the boot's: group 3 changes hands only through a reboot. Switches that keep the
flag (rfprobe and capture, osmosdr_hs to itself) stay in place; the heap and the reservation then do not change.
The in-place switches ran on the CoreBoard in the hot-swap round (before the network host); the `BANK2` flip path itself is never taken
on the S31 and has not run.

### Board results (cb2, UART variant, 2026-11-26)

MCUboot with ED25519 boots. Disarmed, the client saw no answer (see the gate above: the board answers "access denied"); `mcumgr arm 10` opens it. echo, image list, MCUmgr
parameters, `fs stat` and `fs get` work; a path with `..` is refused. An upload of 777616 bytes takes 13 to 15 s
(51 to 59 kB/s). `test` plus a reset gives the trial boot ("reverting in 60 s unless confirmed", with the
earlier timeout), an unconfirmed image reverts, a confirmed one stays. An image signed with the dev key uploads
and MCUboot refuses it: the old image keeps running. OS bootloader info answered "not found": the group is enabled, but the client asked for the query
"bootloader", which Zephyr does not know (it answers a query-less request with "MCUboot" and "mode"): fixed in
`mcumgrlib`. Two bugs the test found: `NET_MAX_CONN` 3 and `NET_MAX_CONTEXTS` 4 were too small for the two
UDP sockets (`smp_udp` bind failed with -ENOENT: now 10 and 8, in `net.conf`, which makes `tcp_conns_slab` and the context tables bigger), and the board's replies use
indefinite-length CBOR (mcumgrlib decodes them).

### Signed extensions (`apptrail.py --key`, `src/extsig.c`)

Files loaded from the volume are code the loader runs, so they are signed like the images. `apptrail.py --key
<ed25519 pem> --name <name>` (the MCUboot signing key: `ESDR_SIGNING_KEY`, or MCUboot's development
key when it is unset; the build passes `CONFIG_MCUBOOT_SIGNATURE_KEY_FILE`) appends a block after the 32 byte trailer: the 64 byte ED25519
signature, then `SIG1`. What is signed is the SHA-256 of `MAPSIG1`, 0, the name, 0, the ELF and the trailer (its
magic, size, CRC, stack and build id): the name binds the file, so a signed `hello.llext` copied to `capture.llext`
or `sdr.llext` does not verify. The trailer itself is unchanged (hotswap's `--kernel` trailer, magic MKT1, takes
the same block, signed under the kernel's name). `check_trailer()` in `apps.c` calls `multiapp_sig_check(name,
source, ...)` first, with the name of the app, module or kernel it is asked for: it strips the block, and for every
source but `built-in` (MCUboot's image signature covers those) verifies it against the public key compiled into
the loader (`pubkey.py` writes it from the signing key at configure time; MCUboot's own ED25519 code, `ext/fiat` and
tinycrypt's SHA-512 and SHA-256, is built into the loader: about 16 KB of flash). The verifier needs a 4.3 KB stack
(its frame is 3136 bytes, `-fstack-usage`), so it runs on a worker thread with its own 6 KiB stack in group 0, which
main and the shell wait on. A file that fails is not used: the loader logs why and falls back to the built-in copy
(a module or a kernel has none: the load fails and the stage keeps its function). A build without the own key
(`SB_CONFIG_ESDR_SIGNING=n`, the S3) warns at configure, signs and checks nothing; one with it (`MULTIAPP_SIGNED_EXTENSIONS`)
stops at configure if the key cannot sign extensions (not ED25519, unreadable), and `fs_mgmt` refuses writes of
names that FAT would open as an extension (`*.llext`, any case, trailing dots, `~` aliases). The log says
`verifying N bytes` and `signature ok after N us`. Board (cb2, 2026-11-26): `sdr` 113524 bytes in 45 ms,
`osmosdr_hs` 13200 bytes in 13 ms; a tampered `hello.llext` written with `fs put` is refused ("signature does not
match") and the built-in copy runs. Tests: `tests/host/test_extsig.py` builds the verifier and `extsig_core.c` for
the host (RFC 8032 test 1, strip and length, name and content binding, the built-in exemption), `test_apptrail.py`.

Hot-swap kernels (hotswap's `MKT1` files) are signed too: `check_trailer()` is one function for apps and kernels and
starts with `multiapp_sig_check()`, so a kernel with no or a bad signature fails the load and the stage keeps its
function. The signature is made under the kernel's own name (`multiapp_kernel()` passes `--key --name <kernel>` to
`apptrail.py --kernel`) and checked under it: `multiapp stage load <stage> <file>` takes the name from the file
(without `.llext`), `multiapp stage put <stage> <size> <crc> [timeout ms, 0 for the default] [name]` from its last
argument (`kswap.py` passes the kernel file's name). The sources the shell passes are `"file"` and `"upload"`, never
`"built-in"` (which skips the check). A build that does not verify (no key) ignores the block.

### The volume's lock

FatFs is not reentrant. The loader's claim (see above) serialises its paths: each MCUmgr file command (`netsvc.c`),
`multiapp_drive_read()` (the app files) and `multiapp stage load`. MCUmgr's own idle close of an abandoned
transfer runs on the system work queue outside the claim, so the claim outlasts it (`mcumgr.conf`: it closes after 3 s, the claim ends 4 s after the last file command). The crystal calibration is not a FAT file on this
loader any more: it is settings on ZMS in the `calibration` partition (16 KiB at 0x7e0000,
`lib/app_common/dts/partitions_s31.dtsi`), written from the USB thread, so `fs get /FLASH:/settings` finds nothing and the
volume's lock does not cover it.

### SMP experiment (symmetric multiprocessing, not adopted)

The loader was made SMP with the network on CPU 1 (local branch `s31-qol-smp`, not pushed: 71156552 plus a work-in-progress commit with
Kconfig ints for the CPU of the network, the app and USB): pin-only scheduling, the EMAC interrupt freed on CPU 0 and
allocated again on CPU 1 (`--wrap=esp_intr_alloc`; Zephyr's deferred device init cannot do it, `net_if_init()` never
initialises an interface whose device was not ready), the network's threads pinned by name. The image grew by 26 KB and the libc
arena fell to 50 to 55 KB. osmosdr_hs at 20 MS/s on cb1, a quiet host, two runs of 60 s each, gaps:

| build | gaps |
|---|---|
| single core, network up | about 1 per 75 s |
| SMP, network on CPU 1 | 8 and 9 |
| SMP, app, ring and USB on CPU 1 (the S3 layout) | 1301 and 1394 |
| SMP, nothing pinned to CPU 1 | 243 and 21 |
| SMP, FPU sharing off | 16 and 1 |
| SMP, with the stack fixes | 824 and 1352 |

The runs differ a lot from each other and an interface that is down still gave 8 to 16 gaps per 60 s, so SMP itself
costs the USB path. Not adopted: the S31 multiapp stays single core. Ideas for later: CPU 1's idle and the scheduler
IPI (`IPI_OPTIMIZE`), contention for the shared data cache and the PSRAM between the cores, the ring's interrupt and
the USB interrupt when both are on one core and the other core runs a PSRAM-bound thread, and the diag16 slab swap,
which takes the global `irq_lock()` under SMP.

### Module heap slack

`tcm_groups.py --module-heap SIZE:sdr.llext` runs after every link: the radio module's fast code, data and bss
take 9792 of the 16384 bytes of `module_heap`, 6592 free (the check fails below 1536). Only `sdr` loads there in
the rfprobe and capture boots; osmosdr_hs lives in group 3.

### What ran and what did not

Run on the boards (cb1, cb2): the gate, upload, swap and revert, the dev-key refusal, the trial window (120 s),
the stream refusals, the signature check and its time, a tampered file refused, file put, get and crc in every
order. osmosdr_hs at 20 MS/s for 300 s with the network up: the first runs of the phase 2 image had 11 and 13 gaps, in bursts
(traffic on the LAN that the single core takes), 0 gaps with the interface down; ring 0 errors. Later runs of the current image
with no traffic, and with an idle SSH session open, had 0 gaps (with and without FPU sharing); what traffic costs is in
"Single core: SSH and the stream" below. Not run: a network update of a build with a changed bootloader.
