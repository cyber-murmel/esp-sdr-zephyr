## Bugs found

Each bug is told as Problem, Symptom, Fix and Check. A Check line says what keeps the fix honest; "none recorded" means the source notes name none. The bugs sit in groups: the loader and relocations, USB, CPUs and threads, updates and the volume, Wi-Fi and network, SD cards, the MicroPython port and display, and the memory rules.

### Loader and relocations

#### A pointer past a section

- **Problem.** `R_XTENSA_RELATIVE` looks a GOT entry's target up by section. A table's end pointer, one past its last object, lies in no section when padding follows.
- **Symptom.** llext said "0x136204 not found in any of the sections", `Failed to link, ret -2`, and the app did not start. Small extensions never had a table end at such a place.
- **Fix.** The lookup now accepts one past the end of an allocated section (`arch/xtensa/core/elf.c`).
- **Check.** None recorded.

#### An unseen init table

- **Problem.** A module's init table bounds were linker script symbols, which llext does not export.
- **Symptom.** `wpan`'s radio device never initialized, and nothing reported it until `wpan` said "no radio".
- **Fix.** See [Devices in a module](../multiapp-internals-mechanism.md#devices-in-a-module).
- **Check.** `hello mod` covers it now.

#### The PLT in internal RAM

- **Problem.** The PLT in internal RAM was a mistake, and hid a limit. It sat with the fast code, on the belief that fast code called the loader through it. Its stubs only do lazy binding, which llext does not use.
- **Symptom.** It cost `sdr` 3.2 KB. For `wifi`, whose code is over 256 KB, it failed the link: a stub's `l32r` reaches only 256 KB back to `.got.plt`, and `ld` reports that as a bare assertion.
- **Fix.** Moved out of internal RAM (details not recorded).
- **Check.** None recorded.

#### Extensions built at -O0

- **Problem.** Zephyr drops `-Os` from Xtensa extensions.
- **Symptom.** A 1472-byte frame (32 at `-Os`) overflowed a 2048-byte stack.
- **Fix.** multiapp keeps the loader's `-Os`.
- **Check.** None recorded.

#### llext relocations

Local Zephyr fixes for three problems:

- `R_XTENSA_GLOB_DAT` dropping its addend;
- alignment padding making `.bss` claim `.exported_sym`'s relocations;
- a shared object's `.bss` 12 bytes off its 16-byte alignment, which the S3's 128-bit loads round down silently.

#### Stale extensions

- **Problem.** Zephyr's llext CMake rule never rebuilt `<target>_debug.elf` after an edit.
- **Fix.** Local Zephyr fix.

#### The freed symbol table

llext frees an extension's symbol table after loading; the shell recognizes dynamic entries by loader section address.

### USB, CPUs and threads

#### USB on the radio's CPU

- **Problem.** `main` could start USB on the radio's CPU. USB's and the watchdog's interrupts land on the CPU that allocates them, and a thread can come back from any wait on the other CPU. Every boot had this hazard, not only this app.
- **Symptom.** A `capture` boot reported CPU 1. With MicroPython's ring on, an image update then died part way through on a watchdog reset (reset reason 7) in 2 of 3 tries, with no crash record, because the ring masks interrupts on that CPU.
- **Fix.** `main` now pins itself to CPU 0 first (`app_cpu_pin_self()`).
- **Check.** 6 of 6 updates with the ring on and 3 of 3 with the transmitter on.

#### NCM unregistered before init

- **Problem.** Unregistering NCM before init crashed: its shutdown removed a descriptor it never added.
- **Fix.** Local Zephyr fix.

#### link's shell stack

- **Problem.** `link decode` and `link bench` overflowed the shell stack (a 3.6 KB decode chain).
- **Fix.** They run on the paused MAC thread now (`link_mac_run_paused()`). osmosdr's receive thread has 2560 bytes.

### Updates and the volume

#### Refusals taken for crashes

- **Problem.** After a new image, a file-only module's old file is refused and the boot comes up as a drive.
- **Symptom.** The guard against crash loops then skipped the autostart once more, even with the right volume written.
- **Fix.** Now only a boot that dies is skipped.

#### The volume 4 KiB off

- **Problem.** `flash_img` writes an MCUboot image, from the start the swap-using-offset layout gives the update slot.
- **Symptom.** The volume landed 4 KiB into its partition.
- **Fix.** Its DFU target uses `stream_flash`.
