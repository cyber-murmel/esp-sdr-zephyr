# Transmit stream: the board side

<!-- nav-start -->
Previous: [Transmit stream: network protocol and Soapy](txs-network.md) · Up: [Transmit stream library (lib/esp_sdr/src/txs)](txs.md) · Next: [Network services on the S31 loader](network-services.md)
<!-- nav-end -->

Status: built; tested on native_sim (`tests/unit/txs`). This page holds how the board app applies the stream: its sources, the session state machine and the hook. Read it when you change the board side of transmit. It belongs to [Transmit stream library (lib/esp_sdr/src/txs)](txs.md).

## Board side (apps/vrt_49_2)

`src/net.c` (hook, control thread, status thread), `src/tx_sess.c` (the TXGO and TXEN state
machine, no Zephyr), `src/tx_filter.h` (the hook's filter, no Zephyr; both are tested on the host in
`tests/unit/txs`). The cookie protocol is `apps/vrt_49_2/src/ctlproto.c` compiled as it is.

- **Hook** (IRAM, receive interrupt, CPU 0). Frame for our MAC, IPv4 without options and not a fragment
  or IPv6 with UDP next, UDP to port 4994: the stream's. Then the length (UDP, IP and frame agree, at
  least a VITA 49.2 header and a word), a run that takes data, the subscriber's address, port and our
  address, the session's stream ID: all well, the buffer goes to `tx_stream_put()` (one count in
  flight, refused when no run or the ring is full), else it is dropped there and counted by reason (`tx
  net`: no run, source, stream ID, length, stream busy). Any other frame is the stack's, so a frame to
  port 4994 that does not match never reaches it (no ICMP port unreachable at the packet rate of a
  sender that has not noticed the end).
- **Control** (thread `vrt_ctl`, CPU 0, priority 10, flash). `net_context` sockets on 4992 for IPv4 and
  IPv6 (the source MAC from the frame, as in the receive mode). The subscriber's TX messages have a budget of
  3000 a second of their own, everything else the protocol's. TXGO, TXEN and TXPG need the cookie and
  the subscriber (TXAK code 6 otherwise for TXGO and TXEN). TXGO: `tx_sess_go()`, RF only after `tx
  arm`, `tx init`, a carrier that leaves the whole sample rate (a tone at k = 175) inside the band
  (`txs_rf_ok()`); a random stream ID a session (`sys_rand32_get()`); `tx_stream_start()` with source
  net; the data is taken from then on. 5 s without a renewal, a stop (VRTX), a takeover (VRTT) or the
  loss of the address drain the run and end the session. A run on air is drained when `tx disarm` is
  typed or the arming runs out.
- **Status** (thread `tx_stat`, CPU 0, priority 6, above the network threads, the control thread and the
  shell; it sleeps a kernel tick at a time, `CONFIG_SYS_CLOCK_TICKS_PER_SEC=10000`, 100 us, and a ping
  wakes it at once). As a spinning thread at the lowest priority it measured 3,300 to 6,700 cycles a
  status with 0.6 to 1.1 ms worst, because every other thread preempted it, and 1 to 2 % of the reads
  of the stream's record failed: the CPU 1 writer is inside its 16 stores for a few hundred cycles each
  90 us, and eight quick retries fell all inside it (now it retries for 10 us). TXST at every flip (the
  stream counts the statuses it published after a flip) and every 200 us while a run exists, then every
  20 ms with the ENDED flag until the subscription ends (intervals in ticks: the 32 bit cycle counter
  wraps in 13 s); TXPO for every TXPG (`b_ns` is the board's clock when the datagram came to the
  stack). RF is flagged from the start of an RF run (the chain is on in the prestart), RUNNING when the
  engine plays. The header is the subscriber's template, the record comes raw from the `txs_snap`
  (`txs_snap_read_raw()`), the MAC does the DMA from six slots (`dwmac_send_frames()`,
  `CONFIG_ETH_DWMAC_TX_FAST`). `tx net` shows the cycles of a status by part (header, record, seal,
  queue), the worst one, and the failures by kind (no slot, record not read, not queued).
- **Kernel.** A run from the network takes the PIE kernel when it is built, and the fast one if PIE does
  not pass its golden check at the start (`tx_cfg.fallback`); `tx kern` overrides. The scalar kernel is
  slower than a line rate burst (7,120 cycles a packet). `tx net` names the kernel of the last run.
- **Test tone.** `src/tx_tone_gen.h` holds constant integer tables (351 iq8 samples and DAC words, k = 18, amplitude 1 and
  4 counts), made by `tools/gen_tone_table.py` (`--check`). A computed tone differed between the board (soft float)
  and the host at the 18 samples where the cosine or sine is exactly +-0.5 (angles of 60 degrees; one LSB of I or Q
  off, as the verify of the first board runs showed): the tables round those away from zero, no libm on either side.
- **Verify.** TXGO flag 1 makes the stream read its bank back against the board's own tone
  (`tx_tone_gen.h`: k = 18 per 351 samples, 4 DAC counts, the `tx tone` defaults); `vrt_tx --source board
  --verify` sends exactly those samples (a function of the stream index). Words that are not zero and not
  the tone are counted wrong; `tx net` and the end of run report show read back, wrong and zero words.
  Other sources with `--verify` count wrong words (vrt_tx warns).
- **Limits and the hold.** A run is at most 3600 s whatever TXGO asks. The stream holds at most `TX_HOLD` = 25
  buffers of the pool (ring and thread together, 16 + 16 places; the pool has 43, the MAC 16, two stay for the stack: a
  build assert), `tx_stream_put()` refuses a 26th (counted "stream busy"). One configuration, `src/tx_hold.h`,
  with static asserts, for the board and the host: hold = depth packets + burst + 2, so the credit depth
  is `TX_DEPTH_PKTS` = 25 - 4 - 2 = 19 packets (13338 words iq8, 6669 w32; TXAK's depth), the host sends
  at most `TX_BURST` = 4 packets back to back, and the two are the packet the window's end splits and the one
  being placed. At the worst moment the 19 packets wait for the next flip while a burst arrives. (With the
  first pool of 34 the numbers were hold 16, depth 10 packets = 7020 words: a cap of 12 refused the first window's
  packets of a burst, a burst of 14 with 10 waiting needed 26.) More buffers
  (a bigger pool) raise the hold and with it the depth. A refused start (BUSY, no resource) changes nothing of
  the last run.
- **Flip to status delay** (`tx net`): the figures are the run's own. The status thread starts them over when
  `run_gen` rises (a started run) and counts only a flip stamp that lies between the run's start and now, so a
  stamp left by the last run (19.8 s at most, once) is no longer read.
- **Verify, wrong words.** The report names what the wrong words look like: how many are the window's previous
  content (not written yet), how many per 512 words of the window, and the first two (index, place in the
  window, what the bank had, what the tone says). The verify runs only in a turn the poll has no work for and
  with the ring empty, 16 words a turn.
- **Arming belongs to one subscriber.** `tx arm <minutes>` is refused without a subscriber, and arms (under the
  control lock: a takeover cannot come between) the subscriber there is, printing its address, port and MAC. A
  takeover (VRTT), a new subscriber, VRTX or the 5 s silence ends the run and disarms: `tx arm` is needed
  again on the UART. The arming running out or `tx disarm` drains a run on air (once). `vrt_tx --rf`: after
  VRTK it sends TXGO; on code 5 it keeps the subscription, prints once that it waits for `tx arm` on the
  board's UART with its own address, retries TXGO every second and exits 4 after `--arm-wait` seconds (60).
- **Threads and CPUs.** `CONFIG_SCHED_CPU_MASK_PIN_ONLY` makes every thread start on CPU 0 alone (main, the network
  threads, the shell, the log thread, `vrt_ctl`, `tx_stat`); only `tx_flip` is pinned to CPU 1, before it starts.
  With `CONFIG_IPI_OPTIMIZE`, `ipi_mask_create()` (kernel/smp/ipi.c) leaves out CPUs not in the readied thread's mask
  and where it would not preempt, and the tick alarm stays on CPU 0 (esp32_sys_timer.c), so during a run CPU 1
  gets no scheduler interrupt from a wakeup on CPU 0. The status thread polls the flip counter at its 100 us
  wake (absolute ticks, `BUILD_ASSERT` on the 10 kHz tick) instead of a `k_sem_give()` from the flip thread:
  that takes the scheduler's global spinlock and sends an interrupt. `tx net` shows "flip to status sent" (mean,
  max in us). After the end it sends the ENDED status every 20 ms.
- **Other.** The injector build refuses TXGO (code 7: its pool is two buffers short of the hold; in `apps/vrt_49_2`
  the injector build, like a one core build, answers every TXGO with code 8, "unsupported", RF asked or not). An explicit
  `tx kern pie` does not fall back: a failed golden check ends the run and the report says so; only the
  default (PIE when built) falls back to fast and says it did. `tx tone` and the verify of a net run set the
  tone tables and start under one lock (`tx_tone_lock()`), and the report buffers are cleared at boot.
- **Engine start** (`tx_prestart()`). With source net the engine does not start with the run: the stream
  thread takes the first packets untimed into the first window and starts the engine when that window is
  complete, or 2 ms after the first packet, whichever is first; with no packet for 150 ms the run ends
  (the deadman would at 200 ms). Statuses go out meanwhile (not RUNNING; the credit is the window's end).
- **RAM** (groups of the TCM, `scripts/tcm_groups.py`). Before the PSRAM step: group 0 129,400 of 131,072 B
  (libc arena 1,664 B), group 3 109,248 B (1,264 B free below the ROM boot stack), PSRAM off, LP RAM 36 B.
  After: group 0 130,552 B (arena 512 B), group 3 110,288 B (224 B free), PSRAM 16,256 B of stacks plus the
  1 MiB heap region of `CONFIG_ESP_SPIRAM_HEAP_SIZE` (nothing uses it) and the control thread's stack, LP RAM
  120 B (the control thread's state and counters, 84 B, and the 36 B that were there). See "Memory tiers" below.
  In IRAM: the hook 626 B, `tx_stream_put()` 188 B, the raw status
  read 78 B, the TX fast path of the MAC driver about 400 B. The control and status code, the cookie
  code, the shell and the filter's callers are flash. The injector is `CONFIG_APP_TXS_INJECT` (off by
  default: its 2.4 KB do not fit group 3 next to the network side); `injector.conf` builds it with two
  receive buffers fewer (41 instead of 43).
- **Memory tiers** (the user's rule: make all memory available; hot paths and DMA buffers in fast internal RAM,
  cold things out). PSRAM is the board's 16 MB octal chip at 250 MHz from the MPLL at 500 MHz
  (`CONFIG_SPIRAM_SPEED_250M`; the chip init sets the PLL, `esp_psram_impl_ap_oct.c`). The Ethernet reference clock
  is the APLL at 125 MHz (the driver, `eth_esp32_dwc_ether_1000.c`), the PTP reference PLL_F80M comes from the
  BBPLL: `tx_mem_report()` logs MPLL, APLL, PLL_F80M and CPLL once at boot (and `tx boot` again) and warns
  when the MPLL is not 500 MHz or the APLL not 125 MHz.
  - *In PSRAM*: the stacks of the main thread (the stream's control thread), the system work queue, the log
    thread, the shell, network management (with the ring of its event queue) and the network receive thread (about 16.2 KB,
    `lib/esp_sdr/esp_sdr_txmem_s31.ld`, by section name), and `vrt_ctl`'s (4 KB, `place.h`). Not the shell's history heap, nor anything else a kernel init hook sets up
    (k_heap, k_mem_slab backing stores: set up at PRE_KERNEL_1 priority 30, while PSRAM is accessible only from
    priority 40: the first board image died on a store fault there). `scripts/tcm_groups.py --tx` fails the
    build when a `kheap_*`, `_k_mem_slab_buf_*`, idle or interrupt stack symbol lies in PSRAM or LP RAM, and the
    linker asserts it for the interrupt stacks and the system heap.
  - *In LP RAM* (0x2E000000, `.rtc_noinit`, the category region `ESP_SDR_LPRAM` of `esp_sdr_place.h`): the control
    thread's session state and its counters (`nc` in the transmit-only image's `tx_net.c`; `apps/vrt_49_2` keeps the
    dispatcher's state, `cold` in `net.c`, in PSRAM instead). Written a few times a second. It is not
    zeroed at boot (`net_init()` does it), no atomics, no DMA. Its access time from the HP core is not measured.
  - *Stays internal, and why*: the receive buffers and descriptors (DMA, the receive interrupt); the interrupt
    and idle stacks; the flip thread's stack and state and everything CPU 1 reads (`st`, the tone tables, the
    banks); the status thread's stack and the status slots (the MAC reads them; the thread wakes every 100 us and
    its delay budget at 40 MS/s is 0.42 ms, a stack line that misses the cache costs about a microsecond);
    the system heap (`k_malloc`: the interrupt allocator's vector descriptors, `shared_intr_isr()` walks them in
    interrupts, and the PHY's calibration data); the network stack's transmit buffers (see below).
  - *Net transmit buffers*: the MAC driver writes them back before the DMA (`sys_cache_data_flush_range()` in
    `eth_dwc_ether_1000_core.c`), the pool is aligned to 64 B. The EMAC's DMA reaches PSRAM when the driver
    sets mixed bursts (fixed bursts without a BLEN bit read single beats, and every frame over the 256 byte TX
    FIFO underflows). By default they stay internal (4 x 1536 B and their records, 6.9 KB);
    `CONFIG_ESP_SDR_S31_TXMEM_NETTX_PSRAM` moves them to PSRAM (see its help). Receive buffers stay
    internal: in PSRAM they are not tested with mixed bursts.
  - *CPU 1 and PSRAM*: nothing CPU 1 runs touches PSRAM. The flip thread's code is in IRAM and its data in groups
    0 and 3 (`st`, `pub_stats`, the tables, the receive buffers it fills from), `txs_*` and the PIE kernels work on
    those and the banks, `tx_stream_put()` (the receive interrupt, CPU 0) touches `st` and the receive buffers.
    The only PSRAM objects are stacks of CPU 0 threads and the event queue ring of network management (CPU 0). The
    one flash call CPU 1 made, `net_buf_unref()` for each packet, now runs from IRAM (`ram_netbuf.ld`). The cold
    state of `vrt_ctl` (`cold` in `net.c`) is in PSRAM, one CPU 0 thread's, as `nc` was in LP RAM. `scripts/tcm_groups.py --tx`
    checks after the link (a build step, `txs_layout_check`) that each stack is where it should be, by symbol.
    CPU 1 then uses neither the flash cache nor PSRAM, so the traffic of either does not touch it.
  - *CPU 0*: a thread whose stack is in PSRAM misses the cache on its first touch of each 64 B line (about 0.3
    to 1 us at 250 MHz octal), and an interrupt that arrives while such a thread runs saves its registers on that
    stack (30 words) before it switches to the interrupt stack: one or two misses at the interrupt's entry.
    Those threads run rarely (the shell, the log, management, `vrt_ctl`, the work queue), the idle thread and the
    status thread have internal stacks, and the receive interrupt is mostly taken in idle. Not measured on the board.
  - *Freed internal RAM*: 13.9 KB net in group 3 (the stacks, 16.2 KB + 2 KB, less 2 KB of `st`, 0.5 KB of
    `tx_thread` and 1.9 KB of the library's gain table, which moved there from group 0 to make room for the PSRAM
    driver's code and data: 5.9 KB). Group 0 also lost 1.9 KB of network tables (`CONFIG_NET_MAX_ROUTES` and the
    neighbour, connection and context counts) and 512 B of log buffer. The nine buffers it bought (43
    instead of 34, 14,976 B) raised the hold from 16 to 25 and the credit depth from 10 to 19 packets.
  - *Boot-only code in flash* (2026-11-29; `CONFIG_ESP32S31_INIT_CODE_IN_FLASH` and
    `CONFIG_ESP32S31_LOG_CODE_IN_FLASH` of the fork's `soc/espressif/esp32s31/default.ld`, both on in `prj.conf`):
    the PSRAM driver's init (`esp_psram.c`) and the PMU init (3.8 KB), and the logging core, its formatter, the UART
    backend and the cbprintf engine (4.2 KB) run from flash. Group 0: 130,680 to 122,616 of 131,072 B, the libc
    arena 384 to 8,448 B; the image boots with PSRAM and Ethernet up, `tx boot` passes and a 10 s verify run at
    20 MS/s is clean. An app's own linker snippet cannot do it: ld gives an input section to the first
    statement that names it, and the chip script's object patterns come before every snippet hook. What stays:
    everything that runs before the loader has mapped the flash (`hardware_init()`: the clock, `periph_ctrl`,
    `esp_clk_tree`, `rtc_*`, soc and hw init, the flash drivers; with the first two in flash too the image resets
    before its first message), the PSRAM driver proper and the MSPI timing tuning, and what the HAL tags
    `IRAM_ATTR` (the PHY clock code, for one). The 4.4 KB "boot strings" of `esp_psram.c` that a map shows are
    the merged string pool of all code that stays in RAM, not that file's: its own strings are 0.3 KB. The logging
    option is for an image that never erases or writes flash after boot, as this one.
- **Half duplex layout** (`CONFIG_ESP_SDR_S31_HDX`, `apps/vrt_49_2` is its app). The transmit layout with the diag16 receive ring in group 2, one DAC bank, and the data of a
  receive mode in group 1, the other: the output section `.esp_sdr_hdx_rx` from 0x2F020000
  (`lib/esp_sdr/esp_sdr_txmem_s31.ld`), filled through the usage category `RXMODE` of `esp_sdr_place.h`
  ([Receive mode data](code-placement.md#receive-mode-data)). A transmit run zeroes both groups, so a receive mode
  exists only between runs: its threads, their stacks and the staging memory are in `RXMODE`, stop before a run,
  and are made again after it. The contract for an app's receive mode (the merged stream app, phase 1b):
  what its start and stop paths and the mode switch touch (the ring's enable, replan and stop state and their
  atomics, the lock and the kernel objects the switch waits on) stays in group 0, as the library's own does
  (`st`, `pool_ready`, `ring_sem`, `esp_sdr_lock`, checked by `tcm_groups.py --hdx`). The ring's descriptors and slab pool (`desc`, `pool` of
  `esp_sdr_diag16.c`) are in `RXMODE` and made at each start. With the 80 MS/s mode (`CONFIG_ESP_SDR_DIAG16_WIDE4`) the first
  object of `RXMODE` must be `w4_mem_buf` of the same file (checked too): its start-up test's stream goes there, and so does
  `esp_sdr_diag16_ring_burst()`'s snapshot beside a running ring, which has no other bank in this layout
  ([rings](../samples/rings-s31-diag.md#the-80-mss-mode)). Group 3 begins with a guard of 64 bytes (`esp_sdr_hdx.h`), the engine never owns it:
  the diag start gives it group 2 or no group (`CONFIG_ESP_SDR_S31_HDX_DIAG_OWNER_*`), takes no pause of the other
  CPU and is flash code. `scripts/tcm_groups.py --hdx` (a post-link step of `apps/vrt_49_2`) fails
  the build when groups 1 and 2 hold anything else, when the library's objects are not where they belong, or when
  the guard is not at the foot of group 3. `tx boot` and `tx init` skip groups 1 and 2 in this layout and keep the
  canary of the free tail of group 3 (the library's guard and the part of group 1 above the receive mode's data are
  armed and checked by `esp_sdr_hdx_*()` at the mode switches). Hardware: the diag16 API test runs in this layout
  (`integration.esp_sdr.diag16_api.s31.hdx`).
  The merged app `apps/vrt_49_2` is the receive mode of this contract: the receive threads, their stacks, the staging
  cells and the sender's frames in `RXMODE`, one mode owner thread (`src/mode.c`) for every switch, one control port
  for both directions (`README.rst`, "Two modes, one subscriber").
- **Shell**: `tx net` (subscriber, run, the hook's counters, control counters, statuses and pings, the
  status cost, stack use), `tx arm <minutes>`, `tx disarm`.

The other pages of this set: [Transmit stream: the library](txs-library.md), [Transmit stream: board findings](txs-board-findings.md) and [Transmit stream: network protocol and Soapy](txs-network.md).

<!-- nav-start -->
Previous: [Transmit stream: network protocol and Soapy](txs-network.md) · Up: [Transmit stream library (lib/esp_sdr/src/txs)](txs.md) · Next: [Network services on the S31 loader](network-services.md)
<!-- nav-end -->
