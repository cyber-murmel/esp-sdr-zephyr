## Hot-swapping a stage

A development feature (`CONFIG_MULTIAPP_STAGES`, on by default on the ESP32-S3 and ESP32-S31, off
in a product): replace one DSP function of an app that is running with a small extension built
apart from the loader, without a reboot, and give the memory of the old one back. Trying another
algorithm for a stage drops from a rebuild, a flash and a reboot to a build of one file of a
kilobyte and a few seconds.

### The stage, in the app

`include/multiapp/stage.h`. A stage is one function pointer behind a name and a type:

```c
MULTIAPP_STAGE_DEFINE(ring_sink, esp_sdr_diag16_sink_t, ring_sink);   /* name, type (a typedef), default */
...
cfg.sink = ring_sink_stage_sync();   /* the quiescent point: a pending swap lands here */
run(&cfg);                           /* only that function is called, by any thread, until: */
ring_sink_stage_idle();              /* nobody is inside the stage, nobody holds the pointer */
```

- `<name>_stage_sync()` and `<name>_stage_idle()` are the app's two calls. Sync is made by the thread
  that runs the stage, at its quiescent point (the top of a loop, the start of a run); it returns
  what the stage runs now and marks the stage busy. Idle says that nothing is inside the stage until
  the next sync: the loader may then swap at once, with no ack to wait for. (A stage that is only ever
  synced and never idle is swapped at the next sync; one that is neither times out.)
- The loader swaps only when no thread can be inside the old function: while the stage is idle, or in
  the app's own sync or idle call. So the old kernel is never mid-call on another CPU when it is
  unloaded, and the app needs no lock of its own.
- The contract the app keeps: between a sync and the next sync or idle it calls the pointer sync
  returned and no other, from any thread, and no thread calls it after the idle. One thread is
  inside the stage at a time: the thread whose sync found it idle owns it until its own idle. Another
  thread's idle is ignored (it says nothing about the owner), and another thread's sync while the
  owner is inside marks the stage "shared": the loader cannot know when that thread leaves, so it
  refuses every swap of the stage (`-EBUSY`, `multiapp stage list` says so) until the app is loaded
  again. Threads that follow one another are fine. A thread that dies inside keeps the stage busy,
  which a swap reports as a timeout.
- Why idle exists: `probe ring` runs on the shell's thread, and a swap is asked for on the shell's
  thread too. A stage that is quiescent only inside the app's own call could never ack a swap that the
  shell is waiting for.
- Limit on the S31: the multiapp has no 80 MS/s (4+4 bit) receive: `CONFIG_ESP_SDR_DIAG16_WIDE4` needs its start-up snapshots to land in a
  group the ring is not in, and with `ESP_SDR_S31_GROUP2` (this loader: TCM group 2 is the diag16 ring, the DAC reader's
  bank and the snapshot bank) without the half duplex layout there is none, so Kconfig leaves it off. `rfprobe` and
  `osmosdr`, the apps that run the ring, take 8+8 bit up to 40 MS/s. The mode is `apps/vrt_49_2`'s
  ([rings](../../samples/rings-s31-diag.md#the-80-mss-mode)).
- `ring_sink` of `tests/bench/rfprobe` is the first stage, on the ESP32-S31: the sink runs on the diag16
  thread during a `probe ring` run, and the quiescent points are the shell thread's, around the run
  (sync before it starts, idle after it returns). `hello_op` of `hello` is the loader check on both
  chips: `hello stage` calls it once from the shell, `hello stage run <ms>` from a thread on the
  other CPU that syncs every pass (a busy swap across CPUs).
- Built as a multiapp extension the macro makes a static object in the app's data, a constructor that
  registers it with the loader (`multiapp_stage_register()`, by name) and a destructor that reverts and
  unregisters it as the app unloads. Standalone (no `MULTIAPP_NAME`, or the option off) it makes three
  empty inline functions that return the default: the standalone image is the same bytes as before
  the stage was declared (rfprobe's `zephyr.bin` sha256 is checked).
- The loader hashes the spelling of the type (`#_fn_type`, FNV-1a) and a kernel must carry the same
  spelling: a kernel built for another type is refused at load, with both spellings in the log.

### The kernel

`multiapp_kernel(<name> STAGE <stage> APP <app> SOURCES ... [INTERNAL] [INCLUDES ...])` in
`CMakeLists.txt`, for both the RISC-V partial link (`ld -r`) and the Xtensa shared object. Its source
defines the function and exports one descriptor:

```c
MULTIAPP_KERNEL_DEFINE(ring_sink, esp_sdr_diag16_sink_t, sink_scan16);
```

- The descriptor `multiapp_kernel` is `{magic, stage name, type spelling, ABI hash, function}`. The
  loader checks that the stage exists in the running app, that the spelling and the ABI hash match,
  and that the function lies inside the kernel's own regions.
- **The ABI hash:** the loader's build id says nothing of what an app and its kernels share (the
  `struct ring_check` of `tests/bench/rfprobe/src/ring_stage.h`, a global like `hello_stage_bias`).
  `multiapp_stage_abi(<stage> HEADERS ...)` hashes the contents of the headers that declare it
  (SHA-256, 32 bits kept) once per configure, and the app's extension and every kernel of the stage
  are compiled with `MULTIAPP_STAGE_ABI_<stage>`, which goes into the stage's object and the kernel's
  descriptor. An app rebuilt after a header changed refuses a kernel built before it, with both
  values in the log, and the other way round. The headers are configure dependencies, so both are
  rebuilt together. List every header that declares what is shared (rfprobe's list has
  `esp_sdr_diag16.h` for the payload size). Standalone builds take no part.
- The file is `llext/files/<name>.llext` (build target `<name>_kernel`, part of `all`): the extension
  and the usual 32-byte trailer, with the loader's build id, the CRC-32 and, where an app has its
  stack size, the placement. Its magic is `MKT1`, not `MAP1`, so that a kernel never loads as an app
  nor an app as a kernel.
- It is not in `multiapp_embedded[]`, not in the FAT image (unless
  `CONFIG_MULTIAPP_KERNELS_IN_VOLUME`) and not in `exports.py`'s union of the extensions' imports:
  **changing a kernel changes no build id and invalidates no file**.
- What a kernel may import is checked when it is built (`exports.py check-kernel`, against the list
  `exports.py --names` writes): a symbol the loader already exports (what the apps import) or a global
  symbol the extension `APP` names defines (the app, or the module that holds the stage). Anything
  else (another module's symbol, a static of the app, a libc function no app uses) stops the build
  with a message that names the symbols. Weak relocations, loader objects (`ESP_SDR_HIGH_BUF_DEFINE()`
  and the like) and a missing descriptor stop it too. The loader repeats the dependency half at run
  time (`kernel_check_deps()`): an extension in the kernel's `dependency[]` that is neither the
  running app nor the extension that holds the kernel's stage (found by where the stage's object
  lies, `multiapp_stage_owned_by()`) is refused (llext resolves an import against every loaded
  extension, bumps its use count, and keeps only `LLEXT_MAX_DEPENDENCIES` of them, silently). The
  descriptor is read before the constructors run, as it names the stage.
- `INTERNAL`: its `ESP_SDR_CODE()`-placed code (IRAM) and its data and bss go to `module_heap`, the
  region heap of the INTERNAL modules (S3: IRAM through the exec alias; S31: internal SRAM), the rest
  to PSRAM. Without it everything is in PSRAM. `sink_scan16` is INTERNAL (its sink runs at ring rate);
  of the two `hello_op` kernels one is of each kind. A stage whose function runs with interrupts off or
  at a ring's rate (rfprobe's `ring_sink`, the driver's `tx_gen`: with a host reading the flash over USB
  the cache is off at times) is declared with `MULTIAPP_STAGE_DEFINE_INTERNAL()` and
  `multiapp_stage_abi(<stage> HEADERS ... INTERNAL)`: `multiapp_kernel()` stops the build for such a
  stage without `INTERNAL`, and the loader refuses a kernel whose function is not in the kernel's
  `.module_fast` region (in `module_heap`, internal RAM): a trailer that says PSRAM, or code that
  `ESP_SDR_CODE()` did not place, is in PSRAM whatever else the file says. `hello_op` takes either.
- A kernel that needs something of the app makes it global there (`ring_dump` in rfprobe is global in
  the multiapp build only, `static` standalone). Its own functions stay `static`: llext exports every
  global of an extension to the ones loaded after it.
- An llext is known by name and loading a name that exists only counts a user, so the loader gives
  each load a name of its own, `ksw<n>` (15 characters at most).

### The loader

`src/stage.c` (the registry and the protocol, testable on the host), `src/stage_shell.c` (the
commands), `src/apps.c` (`multiapp_kernel_load()` and `_unload()`).

- **Registry:** four stages, each with a spinlock and a semaphore in internal RAM (about 270 bytes
  in all); the kernels' bookkeeping and the upload buffer (`CONFIG_MULTIAPP_KERNEL_MAX_KB`, 16 KiB)
  are in PSRAM.
- **Load:** the file image (the upload buffer, or a file the shell's thread read from the volume: the
  flash driver turns the cache off, so that thread's stack must be internal RAM) goes to llext's
  buffer loader. Before: the trailer (magic, CRC, build id, placement). After: the instruction cache
  sync of the text (`sync_text()`, per Chip), the dependencies, the constructors (`llext_bringup()`)
  and the descriptor.
- **Swap:** `stage_request()` sets the new function. Idle: installed at once under the stage's
  spinlock. Busy: left as `pending` for the app's next sync or idle call, which installs it under
  the same lock and gives the ack; the shell waits for it `CONFIG_MULTIAPP_STAGE_TIMEOUT_MS` (2 s, or
  the command's last argument). On a timeout the request is taken back under the lock, which tells
  an install that just happened (then its ack is taken after all) from one that did not; the new
  kernel is unloaded and the shell says that the app never reached its sync point. After the ack
  the previous kernel is unloaded (its use count of 1 is checked first, as for any extension).
- **Latency:** request to installation, from the cycle counter at both ends: a few microseconds when
  idle, up to the app's pass when busy (M).  It is printed with the kernel's regions and where it runs.
- **Revert** swaps to the default the same way and unloads the kernel; with no kernel it is an
  error that changes nothing.
- **The app's unload** (`app_unload()`): after the app's `main()` has ended and before it is cut off,
  every kernel is dropped: a kernel imports from the app, so the app's use count would block
  `ext_unload()`. Before that, a thread of the app that its stop hook left running (it may be inside
  a kernel's function) is aborted, as the unload of the app itself would do after; the app's
  `multiapp_app_stop()` should end its threads and return `-EBUSY` when it cannot (hello's does),
  which makes the switch fall back to a reboot. A thread of another extension that calls a kernel
  (the radio's ring thread running a sink) is not found by that sweep, so the drop does not trust the
  app: it **closes the stage** (`sync` answers the built-in function and makes nobody the owner, so no
  new caller enters the kernel, whatever thread it is: the driver's transmit path syncs from the
  network stack's thread), then waits up to `CONFIG_MULTIAPP_STAGE_TIMEOUT_MS` for the owner to leave
  (an owner that ended inside, aborted by the sweep, counts as left), and only then unloads. If a
  thread is still inside, or two were inside at once (nobody can follow the second), the kernel
  stays loaded, unused, and the drop returns `-EBUSY`: the app's unload fails and the caller reboots,
  as for any failed unload. The stage opens again with the built-in function. `ext_unload()` also
  forgets the registry entries inside the extension it unloads, as for shell roots, so that a start
  that failed half way leaves no stage behind.
- One shell command at a time (a lock; a second shell gets "busy"); the shell's thread does all of it.

### A stage of a module: the 802.15.4 driver's `tx_gen`

The ESP32-S3's second stage (`lib/ieee802154/ieee154_esp_sdr.c`, kernels in `tests/bench/wpan/kernels`) is
the driver's waveform generator, the function the ring's ACK burst and the DAC filler call to fill
DAC words. It is defined in the `ieee154` module, not in the `wpan` app: the stage lives where the
function pointer is used, whichever app drives the radio.

- **Nothing in the mechanism is app-specific.** The macro's constructor registers the stage as the
  module loads and its destructor unregisters it as the module unloads (`stages_drop()` forgets one
  that is left); the registry, the type spelling and the ABI hash do not care what extension holds
  the object. `multiapp_stage_abi(tx_gen HEADERS ...)` and `llext_compile_definitions(ieee154_ext
  MULTIAPP_STAGE_ABI_tx_gen=...)` give the module the hash (a module has no `DEFINES` line of its
  own for it; the call sits beside the module's), `multiapp_kernel(... APP ieee154 ...)` takes the
  module's library as "the app" for the import check (`exports.py check-kernel` reads its globals the
  same way). The ABI headers are `ieee154_dsp.h` (the state struct `ieee154_dsp_tx`, the slot templates,
  `ieee154_dsp_tx_gen()` the kernels include) and `ieee154_phy.h` (`IEEE154_PHY_PSDU_MAX`, which sizes
  the state).
- **The state goes through `user`.** The stage's type is `ieee154_dsp_tx_gen_fn_t` (the shape of
  `esp_sdr_ring_gen_t` and `esp_sdr_tx_dac_gen_t`); the driver passes `&high->tx` as `user` in a
  multiapp build (`NULL` standalone, where the built-in function reads `high->tx` itself), so a kernel
  imports nothing in practice (the driver's own state is static). Were it to import a global of
  `ieee154`, the build check allows it (`APP ieee154`) and so does the loader: the module is the
  extension that holds the stage, which `kernel_check_deps()` takes besides the running app.
- **The owner is whoever holds the radio.** Every thread that calls the generator holds `radio_lock`,
  so the stage has one owner at a time, handed on through that mutex: the ring thread syncs in
  `ack_prefix()` (each run's start) and idles when `esp_sdr_ring_run()` returns, before it unlocks; the
  transmitting thread syncs after `radio_take()` and idles when the DAC has played the frame; the
  bench the same. The ring's snapshot is armed (by the PHY thread, or `wpan bench acktx` on the shell) with
  a trampoline of the module (`tx_gen_burst()`), which calls what the radio holder synced: the ring
  CPU calls it inside the run, a swap cannot land during a run, and a snapshot armed as a run ends can
  only reach the built-in function (`tx_gen_give()` puts it back before the idle call), never a
  kernel that a swap just unloaded.
- **A swap needs the radio idle.** With the ring running (`wpan on`) the ring thread is inside the
  stage for the whole run and the swap times out; `wpan off` first, or have a transmit job running
  (`wpan tx`: each frame takes the radio, the ring stops for it and its thread idles, which applies a
  pending swap).
- **The app's unload** drops the kernels before it unloads the app (`app_unload()`) while the module,
  which outlives it, may still run: `wpan`'s `multiapp_app_stop()` stops the radio and the transmit
  job first (what the DFU download does), which usually leaves the ring thread out of the stage. It
  cannot stop a frame that the network stack sends meanwhile (`sdr154_stop()` waits 50 ms and stops
  nothing new), so the drop closes the stage and waits for the owner (above): that frame runs the
  built-in generator, and if a thread does not leave the kernel, the unload fails and the board reboots.
- **Internal only.** `tx_gen` is declared `MULTIAPP_STAGE_DEFINE_INTERNAL()`: the generator runs with
  interrupts off, and a PSRAM kernel would stall whenever the flash is accessed.
- **The oracle.** `wpan bench dma ack` ("%u words differ") is not in a multiapp build (`ESP_SDR_DMA`
  depends on `!ESP_SDR_AS_EXTENSION`), so `wpan bench ack` prints "ack from the tx_gen stage: N words
  differ from the built-in generator" there: the stage's function builds the whole ACK into the
  bench's bank (the whole frame, then the ring's slice with the vector unit on, interrupts off) and the
  built-in one builds it into bank 1. `tx_gen_ref` (the same algorithm: `ieee154_dsp_tx_gen()`)
  gives 0; `tx_gen_alt` inverts chip 500 (the PSDU's second byte, in the slots 500 and 501) and gives
  a number between 1 and 40.
- **The unit test** (`tests/unit/ieee154_dsp`) links both kernels' sources and calls them through the
  descriptors they export: the kernel against the verbatim old generator (the golden walks of the
  library) and against `ieee154_dsp_tx_gen()` directly; `tx_gen_alt` against the library on a frame with
  that one chip inverted, whole and in chunks.
- **Sizes** (M, 2026-11-26 build, `esp32s3_devkitc`): `tx_gen_ref` 667 bytes of IRAM-placed code in
  `module_heap` (file with trailer 2028 B), `tx_gen_alt` 1047 B (file 2400 B); no data or bss of their
  own. The module grew by 32 B of IRAM (the trampoline) and 28 B of data (the stage object and the
  synced pointer).

### Shell and tool

```
multiapp stage list
multiapp stage put <stage> <size> <crc32> [timeout ms]    start an upload
multiapp stage data <base64>                              each answered "ok <bytes so far>"
multiapp stage end                                        load, swap, print
multiapp stage abort
multiapp stage load <stage> <file> [timeout ms]           a file of the volume ("sink_scan16")
multiapp stage revert <stage> [timeout ms]
```

Every swap ends with `stage result: ok` or `stage result: error <errno> <why>` and prints the latency
and the kernel's load address. `apps/multiapp/scripts/kswap.py` drives it, and builds the kernel's
target first with `--build <dir> --target <name>`: 48 bytes (64 characters) a line, so that
`multiapp stage data ` and the line fit the ESP32-S3's 96-character shell buffer (the S31's is 256),
one line sent when the one before is answered (the shells' input rings are 64 bytes, on a UART or on
CDC-ACM), the CRC-32 of the file announced in `put` and checked in `end`, the byte count the device
answers checked against what was sent.

- `load` reads the file under the device's read claim on the volume ([The drive](#the-drive)), on both
  chips: the S3's FATFS object is no longer in ring bank 0. The host's drive stays, its accesses
  wait for the read, and the volume is mounted afresh, so what the host copied is what loads. A file the
  host is still copying fails the trailer's size or CRC check (`-ENOEXEC`, `-EBADMSG`) or the FAT reads
  badly, and the command tries once more after 200 ms. It answers `-EBUSY` when the host's access does
  not end within 2 s (a copy that does not pause): wait, `sync`, unmount on the host and ask again.
- `module_heap` has to hold an INTERNAL kernel, and two while one replaces the other. On the S31 it
  has about 6 KB free under `osmosdr`, about 113 KB under `rfprobe` (M, from `multiapp info`).
- A function that never returns is not detected as such: the old function is never unloaded under a
  running call, but the stage then never reaches its sync point and the next swap times out.

### Tests

- `tests/host/test_multiapp_stage.py` compiles `stage.c` and the stage macro with threads for the
  app's and the shell's side: idle and busy swaps, a long call (the unload waits for it), the
  timeout and its late sync, the refusals (another stage, another type, another ABI), revert,
  drop, unregister (which unloads the kernel), a second thread's idle while the owner is inside, a
  second thread's sync (swaps refused), threads that follow one another, and 400 swaps against a
  thread that calls as fast as it can: no call into a freed kernel and no unload with a call inside.
- `tests/host/test_exports.py` (the kernel check: a loader export and an app global pass, anything
  else fails with the names, for both ELF kinds), `test_apptrail.py` (the kernel trailer),
  `test_kswap.py` (framing, answers, a lost line, against a fake board), `test_multiapp_unload.py`
  (the unload order, the recipe's lists).
