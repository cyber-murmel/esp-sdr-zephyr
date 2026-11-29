## Answer

- **They cannot use the radio at the same instant, except in one case.** There is one LO, one
  analog chain, one AGC and one baseband. The exception is a listen-only SDR on the Wi-Fi channel
  that leaves the AGC, the front end and the MAC alone. That already happens today on the C5 and
  on builds without `CONFIG_ESP_SDR_PHY_ONLY`: the SDR runs next to a started driver.
- **Time-sharing with the Wi-Fi state kept is the mode worth building.** The blob gives the radio
  up in its own sleep time slots, through the OS adapter's PHY enable and disable entries. We compile
  the adapter (`apps/multiapp/wifi.cmake`), so a small radio arbiter can sit there.
- **A full swap (deinit or unload, state lost) always works.** It is the only option on the C6
  while the gapless ring runs.
- **ESP-NOW is a small add-on to Wi-Fi, not a separate radio.** libespnow is 7.5 KB of code on
  the S3 and 11.3 to 11.6 KB on the C5, C6 and S31. It calls into net80211 and pp, so it needs
  `esp_wifi_start()` in STA or AP mode, but no supplicant and no `net_if`.
- **The radio stacks load at run time where there is PSRAM.** The S3 and the S31 do. On the C6 and
  the C5-Zero the limit is RAM for code, so the stacks stay resident there.

## What the three share

| Resource | Wi-Fi blob | SDR (`lib/esp_sdr`) | Conflict and fix |
|---|---|---|---|
| libphy and its calibration | `esp_phy_enable()` calibrates once; `phy_track` re-tracks the PLL every second; `noise_check_loop` runs periodically | Same libphy, through `esp_phy_enable()` in `radio_up()` | Two copies of libphy must never run together. One shared `phy` module exports what Wi-Fi needs too (`ext/phy.ver` has 46 names since step 3). |
| PHY on/off | `esp_phy_enable/disable(PHY_MODEM_WIFI)` from the adapter | `esp_phy_enable(PHY_MODEM_WIFI)` too | The HAL tracks modems as bit flags, not counts: Wi-Fi's disable would power the RF down under the SDR. The arbiter owns the real call and counts its clients. |
| LO and channel | `chip_v7_set_chan`, `phy_change_channel` | `set_chanfreq`, `chip_v7_set_chan`, `phy_set_freq` plus a kHz offset | The SDR retunes away. On handback restore Wi-Fi's channel and offset 0, or the stored crystal offset. |
| RX gain | Hardware AGC | `force_rx_gain(1, idx)` | Release with `force_rx_gain(0, ...)` on handback. |
| Analog filters | Codes calibrated by the PHY | `lpf_apply()` writes 0x67:4/5 (C5: 0x67:6/7) | Save the codes before the first write and restore them. |
| Front-end forcing | The MAC switches RX and TX | `rx_front_end()` forces workmode, `xpd_rx_on`, rxclk; TX uses `force_txon_mode(1)` | Forcing breaks MAC TX (ACKs). Undo it on handback. |
| Dump engine | The MAC peripheral holding the engine is reset by Wi-Fi start | Engine set up in `esp_sdr_rx_prepare()` | Start Wi-Fi before arming the engine. Re-prepare after any Wi-Fi restart. |
| Interrupts | MAC, PWR and BB sources; on the S3 multiapp reserves the Wi-Fi interrupt on CPU 0 | GDMA in-channel ISRs, ring timers | No shared source. An unload must free the module's ISRs. |
| I2C to the analog blocks | libphy takes `regi2c_enter_critical()` | Every `rom_chip_i2c_*` sequence takes it too ([Transceiver](../transceiver.md)) | Already safe. |
| esp_timer | PHY tracking timer | Must stay on CPU 0 | One libphy means one tracking timer. Its once-a-second run opens gaps in S3 rings. |
| CPU | Blob task and ISR; on the C6 the same single core | C6 gapless and paced are CPU-bound | Concurrency on the C6 costs gapless units. Time-share instead. |
| libcoexist | `coex_schm_*` phases and callbacks | none | Fallback lever: the SDR could pose as the 802.15.4 client of the scheduler. It is more opaque than the sleep callbacks. |

The driver also puts a 1.75 us glitch into the receiver every 139 ms in some states
([Snapshots](../../samples/snapshots.md)). Every concurrent mode inherits it.

## The modes

### A: Concurrent, on the Wi-Fi channel, listen-only

- Wi-Fi stays associated (or ESP-NOW active) with power save off. The SDR captures on the Wi-Fi
  channel and skips `rx_front_end()` forcing and gain forcing. It does not transmit.
- Use it for spectrum views, packet-adjacent captures and channel occupancy.
- The gain follows the AGC, so levels need a per-capture gain readout. The S3's AGC register
  index field is not one (see the measurements).

### B: Time-shared, Wi-Fi and ESP-NOW state kept

The radio arbiter (`lib/esp_sdr/src/esp_sdr_arb.c`, `include/esp_sdr/esp_sdr_arb.h`,
`CONFIG_ESP_SDR_ARB`, ESP32-S3 first) sits between the Wi-Fi blob's adapter and the PHY's power
calls. It owns the real `esp_phy_enable(PHY_MODEM_WIFI)` and `esp_phy_disable(PHY_MODEM_WIFI)`
(the library adds the linker `--wrap` for both) and counts two clients, Wi-Fi and the SDR: the PHY
is powered while either is set. Other modems pass straight through.

```
wifi esp_phy_disable -> client WIFI off; PHY down unless the SDR holds it; wake a waiting claim
wifi esp_phy_enable  -> client WIFI on; if the SDR holds the radio: preempt (below), then return
sdr  claim           -> wait until Wi-Fi sleeps (or is absent) with a time slot long enough, power
                        the PHY, re-apply the SDR's frequency, front end, gain and filter
sdr  release         -> restore Wi-Fi's state, drop the client (PHY down if Wi-Fi sleeps too)
```

State (guarded by one mutex; the fast flags are volatile words readable with interrupts masked):

| Wi-Fi | SDR | PHY | Next |
|---|---|---|---|
| awake | idle | on | Wi-Fi's disable: it sleeps |
| asleep | idle | off | a claim powers it up |
| asleep | holds | on (the SDR's) | deadline: the SDR releases; Wi-Fi's enable: preempt |
| awake (preempting) | holds | on | the stop hook ran; the release hands over; on a timeout Wi-Fi goes on |

**The time slot.** The arbiter keeps the times of Wi-Fi's last eight wakes (an enable counts only if its disable follows at least `CONFIG_ESP_SDR_ARB_MIN_WAKE_US`, default 1 ms: after the SDR releases at its deadline the blob makes a spurious enable and disable pair about 330 us later, which is not a beacon wake; these are counted as short wakes)
(`lib/esp_sdr/src/esp_sdr_arb_pred.h`, plain C, tested by `tests/unit/arb_pred`). The period is
the median of the enable-to-enable intervals (it needs three; one long awake phase does not move
it), the phase is the latest enable. A claim gets the deadline `next predicted enable less
CONFIG_ESP_SDR_ARB_MARGIN_US` (default 3 ms: the ring ends within 1.5 units, about 1.2 ms, a
restore takes about a millisecond), and waits for a later sleep when less than
`CONFIG_ESP_SDR_ARB_MIN_WINDOW_US` (default 8 ms: the PHY power-up and retune are about 3.5 ms)
is left. Three cases:

- Periodic wake (modem sleep, ESP-NOW time slots, `MIN` 102.4 ms and `MAX` 307.2 ms alike): time slots
  until the deadline.
- No periodic wake (Wi-Fi never started, stopped, or stale past four periods): the deadline is
  `ESP_SDR_ARB_NO_DEADLINE`; Wi-Fi's enable is only the preemption backstop.
- Power save off: Wi-Fi never disables, so a claim times out with `-EBUSY`. The SDR gets no
  time slots; only passive captures (mode A) work then.

**Preemption.** Wi-Fi's enable (always the `wifi` thread on CPU 0, task context) finding the SDR
holding calls the SDR's stop hook (`esp_sdr_arb_set_stop_hook()`, optional), waits at most
`CONFIG_ESP_SDR_ARB_PREEMPT_WAIT_US` (default 5 ms) for `esp_sdr_arb_release()`, and goes on. It
counts the preemption, the longest wait and the timeouts. Every poll of `esp_sdr_arb_window_over()`
(a compare of the systimer microseconds, usable with interrupts masked) is also true once Wi-Fi asked, so a
ring or a snapshot loop needs no hook. A ring that masks CPU 0 would keep the `wifi` thread from
running at all: a ring has to run on CPU 1 (SMP), as in osmosdr; the former standalone coexbench app (removed) had no ring (its DRAM image did not leave room for the three banks), so its time slots were snapshots. The multiapp `coex` app has the ring.

**What release restores.** All with the PHY powered, before the client drops:

- gain back to the AGC (`force_rx_gain(0, ...)`, the call that releases a forced gain);
- the PHY's low-pass codes (`lpf_saved[]` written back; read again at the next claim, since the PHY
  may have been power-cycled between);
- TX forcing off (`force_txon_mode(0, 0, 0)`, with `CONFIG_ESP_SDR_RFTEST`);
- the 5/6 LO divider off;
- Wi-Fi's channel: `set_chanfreq(centre MHz, bw)`, a full channel setup that also clears the kHz
  offset of `esp_sdr_tune()`. The app gives the channel to the arbiter (`esp_sdr_arb_wifi_set_channel()`, from
  `esp_wifi_get_channel()`, in its own thread before the SDR starts): the call goes into the blob,
  which can wait on the `wifi` thread or on a CPU the SDR's thread holds (a hang on multiapp, where
  the worker owned CPU 1 and the blob's spinlock holder could not run), so the arbiter makes none. HT40 shifts the center by 10 MHz and sets
  bw 1; that value is unverified. A passive run tuned nothing and retunes nothing.

`CONFIG_ESP_SDR_ARB_PHY_CYCLE` adds a real PHY power-down and up after the restore when Wi-Fi is
already awake (it resets what the explicit restore might miss, at the cost of the power-up time in
Wi-Fi's wake); off by default.

**The library under the arbiter.** Snapshots, ring runs and TX (`esp_sdr_dac_begin()`) return `-EBUSY`
without a claim; a passive capture needs Wi-Fi's PHY on (`-EAGAIN` otherwise). Setting frequency,
gain or filter without a claim stores the setting; the claim applies it (`esp_sdr_rx_prepare()`).
Without `CONFIG_ESP_SDR_ARB` every path is as before.

**Ring.** `esp_sdr_ring_run()` checks `esp_sdr_arb_window_over()` where it checks the stop
request (once per unit, at half the unit) and ends like a stop, with status
`ESP_SDR_RING_WINDOW` and return 0; a failure keeps its own status (`LATE`, `AGE`, ...). An app
counts time slot ends apart from failures that way. Each run restarts the output index at 0, so a
sink sees the time slots as runs; the gap between them is the time between claims.

API, in `esp_sdr_arb.h` (group `esp_sdr_arb`):

| Call | Purpose |
|---|---|
| `esp_sdr_arb_claim(wait, &deadline_us)` | take the radio in a Wi-Fi sleep; `-EBUSY`, `-EAGAIN` on timeout |
| `esp_sdr_arb_release()` | restore, drop the client |
| `esp_sdr_arb_window_over()` | deadline passed or Wi-Fi asked; IRAM, interrupt safe |
| `esp_sdr_arb_set_stop_hook(fn, user)` | what Wi-Fi's wake calls (cleared by the release) |
| `esp_sdr_arb_get_stats()` | time slots, SDR time, preemptions, timeouts, wait max, deadline misses, Wi-Fi on and off counts, learned period, interval error |
| `esp_sdr_arb_trace()` | weak hook, called for every event; no in-tree user logs it |

Kconfig: `ESP_SDR_ARB` (needs `ESP_SDR_WIFI_SHARED`), `ESP_SDR_ARB_MARGIN_US` 3000,
`ESP_SDR_ARB_MIN_WINDOW_US` 8000, `ESP_SDR_ARB_PREEMPT_WAIT_US` 5000, `ESP_SDR_ARB_MIN_WAKE_US` 1000, `ESP_SDR_ARB_WIFI_FLAG` (y: the SDR's power calls also set `phy_wifi_enable_set`), `ESP_SDR_ARB_PHY_CYCLE`.
Under multiapp (`ESP_SDR_AS_EXTENSION`, S3) the arbiter is in the shared `phy` module, with the same
names: `ESP_SDR_ARB` needs `ESP_SDR_WIFI_SHARED` or `ESP_SDR_AS_EXTENSION`. Added for the module
split: `esp_sdr_arb_set_ops()` (the SDR's prepare and restore, since `phy` cannot import from `sdr`),
`esp_sdr_arb_wifi_attach()` (the driver's channel getter; without Wi-Fi attached `esp_sdr_init()`
keeps a standing claim with no deadline) and `esp_sdr_arb_wifi_attached()`.

Bench: `coex sdr <seconds> [ring] [freq_mhz]` claims, runs to the deadline and releases in a
loop, and prints time slots, SDR time and duty, samples, preemptions, deadline misses, ring window
ends and index gaps (ring only); `coex arb` prints the arbiter's counters. The former coexbench app had no ring:
Wi-Fi, USB and the net shell left no room for the three banks, so it ran bursts (snapshots) on CPU 1;
`coex sdr N burst` is not ported (`-ENOTSUP`). Most of its commands live on in the multiapp `coex` and
`espnow` extensions; `coex cap`, `coex log` and the PHY event log were not ported.

- Each switch costs one retune, about 3.2 to 3.8 ms on the S3 ([Tuning](../tuning.md)).
- The time slots depend on the Wi-Fi side:
  - **ESP-NOW only:** the wake time slot and interval are ours to pick, through
    `esp_now_set_wake_window()` and `esp_wifi_connectionless_module_set_wake_interval()`.
  - **Station, modem sleep:** the time slots follow the beacon interval, or the listen interval in
    `WIFI_PS_MAX_MODEM`.
  - **SoftAP:** never sleeps, so no time slots. Only A or C.
- Streams carry the gaps between time slots; osmosdr's gap counters already report index jumps.

#### T5: Wi-Fi under SDR time slots

2026-11-24, the same bench as T1 to T4, station in `MIN` modem sleep, `coex sdr` taking snapshots at
2412 MHz in every time slot (so each handback has to put channel 11 back).

| Case | SDR duty | Time slots | Preemptions | Wi-Fi side |
|---|---|---|---|---|
| No traffic, 30 s | 88.4 % | 290 of 91.4 ms | 0 | period learned 102.404 ms, interval error -28 to +54 us |
| host pings at 5 Hz, 60 s | 49.8 % (first predictor) | 924 of 30.6 ms | 459, none timed out, wait max 3.6 ms | 0 of 300 lost before, during and after; RTT mean 77, 87 and 83 ms (modem sleep) |
| ESP-NOW 10 ms / 100 ms time slot, peer sends 500 at 20 ms | 83.3 % | 136 of 85.7 ms | 0 | 395 of 500 ACKed, 403 received; without the SDR 397 and 408 |

- After 924 time slots away on 2412 MHz the station was still associated on channel 11 at the same
  RSSI (-54 dBm). The restore (gain back to the AGC, filter codes, TX forcing off,
  `set_chanfreq()` to Wi-Fi's channel) is enough; the PHY power cycle option was not needed.
- Traffic wakes the station between beacons (frames to fetch, replies to send), so with pings the
  SDR's time slots are shorter and Wi-Fi preempts more. The backstop covered every case.
- **The spurious wake.** When the SDR gives the PHY up while Wi-Fi sleeps, the blob powers it up
  again about 330 us later for about 350 us. Whether the SDR's power calls set
  `phy_wifi_enable_set()` makes no difference. The first predictor took these as beacon wakes, so
  every other time slot was cut short by the real wake (the 49.8 % row). The predictor now learns
  only from wakes of at least `ESP_SDR_ARB_MIN_WAKE_US`; the pairs are counted as short wakes.
- The restore's retune takes about 3.5 ms, so the release starts at the deadline and the PHY is
  Wi-Fi's again a little after it. A miss counts a release later than the predicted wake: none in
  any run above.

### C: Swap, state lost

`esp_now_deinit()`, `esp_wifi_stop()`, `esp_wifi_deinit()`, then the SDR, then the reverse.
Reconnect costs about 1 to 3 s with DHCP. A multiapp reboot into the other app costs 177 to
386 ms to `main()`, plus the join. The Zephyr driver never calls `esp_wifi_deinit()` yet.
