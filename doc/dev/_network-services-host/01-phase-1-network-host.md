## Phase 1: network host

Built and run on the CoreBoard (cb1, cb2). Shared fragments in `lib/app_common/net/`:

- `s31_eth.overlay`: `eth`, `mdio` and `phy` on, `twai0` off (GPIO13/14 are shared with the RGMII
  clocks), the PHY's `default-speeds` deleted for 1000BASE-T. Same content as the board overlay of
  `apps/vrt_49_2`, which stays as it is. multiapp's board overlay `#include`s it.
- `net.conf`: DHCPv4 and IPv6 (link-local, SLAAC, ND), UDP and TCP, the net shell, no static
  address, hostname `esdr` with the whole MAC appended in hex (`esdr0123456789ab`), the mDNS responder. Buffers
  for a control plane: 6 RX and 4 TX packets, 7 RX and 3 TX buffers of 1536 bytes (64 byte
  aligned for the MAC's DMA), 4 RX and 4 TX descriptors, 4 contexts, 3 connections (phase 2 raises them to 8 contexts and 10 connections, phase 3 to 10 and 12, below). The network
  threads and the TCP worker run preemptible at priority 10 and the MAC's refill thread at 9:
  below the radio, the app (0) and the USB threads (8) that run osmosdr's stream. The system
  work queue stays cooperative (-1): it feeds the liveness watchdog and runs osmosdr's link and
  suspend work.
- `apps/multiapp/sysbuild.cmake` adds `net.conf` to the multiapp image's `EXTRA_CONF_FILE` for
  the board `esp32s31_function_coreboard` only (also when the variable is given on the command
  line). `socs/esp32s31_hpcore.conf` sets `NETWORKING=n`, `net.conf` turns it on after it: a build
  without sysbuild has no network stack. The S3 targets keep `prj.conf`'s `NETWORKING=y`.
- `apps/multiapp/net_psram_s31.ld` (a `RAM_SECTIONS` snippet, the technique of
  `lib/esp_sdr/esp_sdr_txmem_s31.ld`) puts the network management and RX stacks, the TCP work queue
  and sockets service stacks, the log and esp_timer stacks and the two DNS message data pools into
  PSRAM (PSRAM is accessible only after `PRE_KERNEL_1` priority 40).
- `apps/multiapp/multiapp_lpram_s31.ld` puts cold stacks and buffers in LP RAM (below).
- `apps/multiapp/src/reboot_s31.c` stops the receive ring's DMA before every reset (below).
- `scripts/tcm_groups.py --multiapp`, run after the link, checks the placement.

### Findings on the board (cb2, 2026-11-26)

- The EMAC's DMA does not reach PSRAM. TX buffers in PSRAM: every send fails. RX buffers in PSRAM:
  pings of 500 bytes and more are lost. With both internal: ping 56 to 1400 bytes without loss,
  1 Gbit link, SLAAC works. So the network data buffers and the MAC's descriptors stay internal
  (no option for PSRAM; `ESP_SDR_S31_TXMEM_NETTX_PSRAM` is documented as broken).
  Correction (2026-12-04): the DMA does reach PSRAM. The failures came from the Zephyr driver's fixed
  bursts without a BLEN bit (single-beat AXI reads, every frame over the 256 byte TX FIFO underflowed).
  With mixed bursts, as ESP-IDF sets them, transmit buffers in PSRAM work (help of that option);
  the receive loss is likely the same cause, not tested.
- Stacks in PSRAM only for threads that never touch the flash: the flash driver turns the cache off
  during flash operations and such a thread stalls (the board hung after the banner: main scans the
  FAT volume). In PSRAM: the network threads, the log thread, esp_timer. See
  [Code placement](../code-placement.md).
- Internal RAM is therefore short: the loader's stacks and plain buffers go to the LP RAM, below.

### Fit with the LP RAM (TX and RX buffers internal)

`apps/multiapp/multiapp_lpram_s31.ld` puts into `lp_ram_seg` (from 0x2E0000B0) the COLD things only:
the stacks of main, the shell and the system work queue, the system heap (one
object: the k_heap struct and its bytes; no atomic_t in it without SMP), the log buffer and the shell
history. LP RAM is not behind the cache, so these
threads run through flash operations, and it is accessible from reset. It is slow: the first board run
with the app's stack, the USB device thread and the UDC thread there lost samples (osmosdr at
20 MS/s: ring stopped, 1466 device overflows), so those stay internal. The linker's region check
bounds the section, and ASSERTs check the main stack and the heap are in it. The "no atomics in LP
RAM" rule of `esp_sdr_place.h` is an assumption of that header (commit 716790e), not a measurement;
nothing placed here has an atomic.
In this first fit the module heap was 117760 B (osmosdr's measured use, 116292 B, plus a 1.4 KB margin) and the image
ended 512 B below the ring. Phase 2 moved osmosdr out of it: the module heap is 16384 B now ([Memory: the group 3 heap](#memory-the-group-3-heap)).

### Board numbers and what they set (cb2, s31-qol-uart)

- Stack peaks (`kernel thread stacks`): system work queue 1016 of 1024 (DHCP, mDNS and net_config
  run there), so it is 2048 now; net_socket_service 1096 of 1536; shell 1312 of 4096 (now 3072);
  usbd 256 of 4096 (kept: standalone osmosdr writes the calibration file from that thread, and a
  settings write through FAT needs more than the idle peak); rx_q 1080 of 4096 (2048); net_mgmt 336
  of 3072 (1536).
- System heap: 3024 of 3072 bytes in use at the peak with the network. No allocator was found by
  reading the net, shell, USB and file system sources (candidates: TCP, getaddrinfo, the fs shell);
  it is 3072 now (the later peak was 2224 B, 38 % headroom), in LP RAM. `kernel heap` on the shell shows the use.
- MTU 1492 is the router's: an RA MTU option (PPPoE uplink) goes through `net_if_set_mtu()`
  (`ipv6_nbr.c`); the driver reports 1500 (`NET_ETH_MTU`). IPv6 packets above 1492 are then not
  sent by the stack and one of 1464 bytes of ICMP payload does not fit. Nothing to fix here.

### Streaming with the network up, and a warm reset (cb1, 2026-11-26)

- The first product image dropped samples (20 MS/s: ring stopped, 1466 device overflows). Suspected
  cause, fixed by construction: the app's stack, the USB device thread and the UDC thread were in the
  slow LP RAM. They are internal again, and only cold things stay in LP RAM.
- The drive is not cold while a stream runs (hotswap's MSC-while-running): the host polls it and reads it, and its
  thread, the flash disk's cache and the FATFS object were in LP RAM in the first rebased image. osmosdr at
  20 MS/s on cb1, 60 s each: those three in LP RAM 567 gaps (only the thread's stack moved out: 567), all three
  internal 0 gaps; 300 s with the network up 0 gaps, 0 overflows, 40,155.7 kB/s, ring 0 errors (the pre-rebase
  image had 4 per 300 s). Nothing the USB drive touches while a stream runs may be in the LP RAM:
  `tcm_groups.py --multiapp` fails if the mass storage thread's stack, `flashdisk0_cache` or `multiapp_fat_fs`
  is there. They cost 5.7 KB of internal RAM (the 4 KB cache, the FATFS object, the thread's 1152 byte stack).
- Board gate (cb1): osmosdr at 20 MS/s for 300 s with the network up, 0 gaps; a warm reboot in
  the middle of a stream boots MCUboot fine. Also on the board: DHCPv4 binds, SLAAC, mDNS resolves
  `esdr<mac>.local`, pings 56 to 1400 B over IPv4 and IPv6 without loss. A UART capture on the host
  during a stream shows about 21 gaps/s: a measurement artefact of the capture, not of the image.
- Priorities: the stream runs on the app thread (0) and the USB device and UDC threads (8). The
  network threads and the TCP worker are at 10, the MAC's refill thread at 9; the system work queue is
  cooperative (-1) as before.
  The EMAC interrupt does the receive work per frame (net_pkt allocation, a cache invalidate over the
  whole 1536 B buffer, queueing to the RX thread): a few microseconds a frame, and a quiet LAN sends
  few. A busy LAN would add to the stream CPU's load (the driver is in `modules/zephyr`).
- After a CPU reset the ring's GDMA keeps writing into TCM group 2 (0x2F040000 to 0x2F060000) while
  the ROM loads MCUboot to 0x2F05AB00 ("SHA-256 comparison failed", then an illegal instruction).
  The dump engine is not the cause: its ownership register is cleared after the setup of a diag16
  run. `apps/multiapp/src/reboot_s31.c` wraps `sys_arch_reboot()` (so every `sys_reboot()`: the
  shell, the fatal error handler, DFU, the app's own) and stops PARLIO and the GDMA channel first.
  A watchdog reset runs no software: the liveness watchdog uses `WDT_FLAG_RESET_SOC` (a system
  reset), which should reset the GDMA and PARLIO blocks as well, not verified; a CPU-only or ROM
  reset path would still have the hazard.
