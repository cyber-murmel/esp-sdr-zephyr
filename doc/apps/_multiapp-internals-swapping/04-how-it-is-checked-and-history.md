## How it is checked

### Stage tests

- `tests/host/test_multiapp_stage.py` compiles `stage.c` and the stage macro with threads for the
  app's and the shell's side. It covers:
  - idle and busy swaps, and a long call (the unload waits for it);
  - the timeout and its late sync;
  - the refusals (another stage, another type, another ABI), revert, drop and unregister (which
    unloads the kernel);
  - a second thread's idle while the owner is inside, a second thread's sync (swaps refused), and
    threads that follow one another;
  - 400 swaps against a thread that calls as fast as it can: no call into a freed kernel and no
    unload with a call inside.
- `tests/host/test_exports.py` (the kernel check: a loader export and an app global pass, anything
  else fails with the names, for both ELF kinds), `test_apptrail.py` (the kernel trailer),
  `test_kswap.py` (framing, answers, a lost line, against a fake board), `test_multiapp_unload.py`
  (the unload order, the recipe's lists).

### Drive and partition tests

- `tests/host/test_multiapp_drive.py` checks the FIFO arithmetic of the USB profiles and that no partition of the table overlaps another.

## History

### The FATFS object left bank 0 (2026-11-26)

The object was in bank 0 until 2026-11-26. Moving it and the proxy's state took the S3's gap between
the image and bank 0 from 4360 to 3672 bytes.

### `wifi` grew when `espnow.o` was split off

The split made `wifi` itself bigger. It exports what `espnow.o` calls, so the linker keeps more of `manatick.o` and
`net80211` (code 256669 to 268465 bytes, read-only 43746 to 46578, all PSRAM), and its internal
bytes grew by 116 (data 3592 to 3596, bss 15432 to 15544; code 2529 as before). Its internal total is
22.8 KB, `phy` 10.7 KB, so `wifi` and `phy` still take 33.6 of `module_heap`'s 35.8 KB.
