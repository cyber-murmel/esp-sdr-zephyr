## Answer

- **They cannot use the radio at the same instant, except in one case.** There is one LO, one analog chain, one AGC and one baseband. The exception is a listen-only SDR on the Wi-Fi channel that leaves the AGC, the front end and the MAC alone. That runs today on the C5 and on builds without `CONFIG_ESP_SDR_PHY_ONLY`.
- **Time-sharing with the Wi-Fi state kept is the mode worth building.** The blob gives the radio up in its own sleep time slots, through the OS adapter's PHY enable and disable entries. We compile the adapter (`apps/multiapp/wifi.cmake`), so a small radio arbiter can sit there.
- **A full swap (deinit or unload, state lost) always works.** It is the only option on the C6 while the gapless ring runs.
- **ESP-NOW is an add-on to Wi-Fi, not a separate radio:** libespnow is 7.5 KB of code on the S3 (M). On the C5, C6 and S31 it is 11.3 to 11.6 KB (M). It calls into net80211 and pp. So it needs `esp_wifi_start()` in STA or AP mode, but no supplicant and no `net_if`.
- **The radio stacks load at run time where there is PSRAM.** The S3 and the S31 do. On the C6 and the C5-Zero the limit is RAM for code, so the stacks stay resident there.

## What the three share

The SDR and the Wi-Fi blob share these resources; the table, in a collapsed block, gives each conflict and its fix.

:::{dropdown} Shared resources and the fix for each

| Resource | Wi-Fi blob | SDR (`lib/esp_sdr`) | Conflict and fix |
|---|---|---|---|
| libphy and calibration | `esp_phy_enable()` calibrates once; `phy_track` re-tracks the PLL every second; `noise_check_loop` runs periodically | Same libphy, through `esp_phy_enable()` in `radio_up()` | Never run two copies. One shared `phy` module exports what Wi-Fi needs too (`ext/phy.ver`, 46 names). |
| PHY on/off | `esp_phy_enable/disable(PHY_MODEM_WIFI)` from the adapter | `esp_phy_enable(PHY_MODEM_WIFI)` too | The HAL tracks modems as bit flags, not counts, so Wi-Fi's disable would power the RF down under the SDR. The arbiter owns the real call and counts its clients. |
| LO and channel | `chip_v7_set_chan`, `phy_change_channel` | `set_chanfreq`, `chip_v7_set_chan`, `phy_set_freq` plus a kHz offset | The SDR retunes away. On handback restore Wi-Fi's channel and offset 0, or the stored crystal offset. |
| RX gain | Hardware AGC | `force_rx_gain(1, idx)` | Release with `force_rx_gain(0, ...)` on handback. |
| Analog filters | Codes calibrated by the PHY | `lpf_apply()` writes 0x67:4/5 (C5: 0x67:6/7) | Save the codes before the first write and restore them. |
| Front-end forcing | The MAC switches RX and TX | `rx_front_end()` forces workmode, `xpd_rx_on`, rxclk; TX uses `force_txon_mode(1)` | Forcing breaks MAC TX (ACKs). Undo it on handback. |
| Dump engine | Wi-Fi start resets the MAC peripheral that holds the engine | Engine set up in `esp_sdr_rx_prepare()` | Start Wi-Fi before arming the engine. Re-prepare after any Wi-Fi restart. |
| Interrupts | MAC, PWR and BB sources; on the S3 multiapp reserves the Wi-Fi interrupt on CPU 0 | GDMA in-channel ISRs, ring timers | No shared source. An unload must free the module's ISRs. |
| I2C to the analog blocks | libphy takes `regi2c_enter_critical()` | Every `rom_chip_i2c_*` sequence takes it too ([Transceiver](../transceiver.md)) | Already safe. |
| esp_timer | PHY tracking timer | Must stay on CPU 0 | One libphy means one tracking timer. Its once-a-second run opens gaps in S3 rings. |
| CPU | Blob task and ISR; on the C6 the same single core | C6 gapless and paced are CPU-bound | Concurrency on the C6 costs gapless units. Time-share instead. |
| libcoexist | `coex_schm_*` phases and callbacks | none | Fallback lever: the SDR could pose as the 802.15.4 client of the scheduler. It is more opaque than the sleep callbacks. |
:::

The driver also puts a 1.75 us glitch into the receiver every 139 ms in some states (M, [Snapshots](../../samples/snapshots.md)). Every concurrent mode inherits it.

## The modes

### A: Concurrent, on the Wi-Fi channel, listen-only

- Wi-Fi stays associated (or ESP-NOW active) with power save off. The SDR captures on the Wi-Fi channel and skips front-end forcing and gain forcing. It does not transmit.
- Use it for spectrum views, packet-adjacent captures and channel occupancy.
- The gain follows the AGC, so levels need a per-capture gain readout. The S3's AGC register index field is not one ([measured: captures next to a Wi-Fi link](../../dev/coexistence-measurements.md#what-captures-cost-a-wi-fi-link-t1-t2-2026-11-23)).

### B: Time-shared, Wi-Fi and ESP-NOW state kept

The radio arbiter (`CONFIG_ESP_SDR_ARB`, ESP32-S3 first) sits between the Wi-Fi blob's adapter and the PHY's power calls. It owns the real PHY enable and disable for Wi-Fi and counts two clients, Wi-Fi and the SDR. The PHY is powered while either is set. Other modems pass straight through.

The SDR takes a **claim**: it waits until Wi-Fi sleeps with a time slot long enough, powers the PHY, re-applies its frequency, front end, gain and filter, runs, and **releases**. The release restores Wi-Fi's state and drops the client. If Wi-Fi wakes early, the arbiter preempts the SDR.

- Each switch costs one retune, about 3.2 to 3.8 ms on the S3 (M, see [Tuning](../tuning.md)).
- The time slots depend on the Wi-Fi side:
  - **ESP-NOW only:** the wake time slot and interval are ours to pick, through `esp_now_set_wake_window()` and `esp_wifi_connectionless_module_set_wake_interval()`.
  - **Station, modem sleep:** the time slots follow the beacon interval, or the listen interval in `WIFI_PS_MAX_MODEM`.
  - **SoftAP:** never sleeps, so no time slots. Only A or C.
- Streams carry the gaps between time slots. The osmosdr gap counters already report index jumps.

The state machine, the time-slot predictor, the preemption rules, what a release restores, the API and the Kconfig options are in the collapsed blocks below.

:::{dropdown} Arbiter state and the time slot
The arbiter claims and releases in this order:

```
wifi esp_phy_disable -> client WIFI off; PHY down unless the SDR holds it; wake a waiting claim
wifi esp_phy_enable  -> client WIFI on; if the SDR holds the radio: preempt, then return
sdr  claim           -> wait until Wi-Fi sleeps (or is absent) with a time slot long enough, power
                        the PHY, re-apply the SDR's frequency, front end, gain and filter
sdr  release         -> restore Wi-Fi's state, drop the client (PHY down if Wi-Fi sleeps too)
```

The state is guarded by one mutex. The fast flags are volatile words, readable with interrupts masked.

| Wi-Fi | SDR | PHY | Next |
|---|---|---|---|
| awake | idle | on | Wi-Fi's disable: it sleeps |
| asleep | idle | off | a claim powers it up |
| asleep | holds | on (the SDR's) | deadline: the SDR releases; Wi-Fi's enable: preempt |
| awake (preempting) | holds | on | the stop hook ran; the release hands over; on a timeout Wi-Fi goes on |

The predictor (`lib/esp_sdr/src/esp_sdr_arb_pred.h`, plain C, tested by `tests/unit/arb_pred`) keeps the times of Wi-Fi's last eight wakes. An enable counts only if its disable follows at least `CONFIG_ESP_SDR_ARB_MIN_WAKE_US`, default 1 ms. After the SDR releases at its deadline the blob makes a spurious enable and disable pair about 330 us later. That is not a beacon wake, so it is counted as a short wake.

The period is the median of the enable-to-enable intervals. It needs three, and one long awake phase does not move it. The phase is the latest enable.

A claim gets the deadline "next predicted enable less `CONFIG_ESP_SDR_ARB_MARGIN_US`". The default margin is 3 ms: the ring ends within 1.5 units, about 1.2 ms, and a restore takes about a millisecond. The claim waits for a later sleep when less than `CONFIG_ESP_SDR_ARB_MIN_WINDOW_US` is left. The default is 8 ms, because the PHY power-up and retune take about 3.5 ms. Three cases follow.

- Periodic wake (modem sleep, ESP-NOW time slots, `MIN` 102.4 ms and `MAX` 307.2 ms alike): time slots until the deadline.
- No periodic wake (Wi-Fi never started, stopped, or stale past four periods): the deadline is `ESP_SDR_ARB_NO_DEADLINE`. Wi-Fi's enable is only the preemption backstop.
- Power save off: Wi-Fi never disables, so a claim times out with `-EBUSY`. The SDR gets no time slots, and only passive captures (mode A) work.
:::

:::{dropdown} Preemption and what a release restores
Wi-Fi's enable runs in the `wifi` thread on CPU 0, in task context. When it finds the SDR holding the radio, it calls the SDR's stop hook (`esp_sdr_arb_set_stop_hook()`, optional). Then it waits at most `CONFIG_ESP_SDR_ARB_PREEMPT_WAIT_US` (default 5 ms) for `esp_sdr_arb_release()`, and goes on. The arbiter counts the preemption, the longest wait and the timeouts.

Every poll of `esp_sdr_arb_window_over()` is also true once Wi-Fi asked, so a ring or a snapshot loop needs no hook. The poll is a compare of the systimer microseconds, usable with interrupts masked. A ring that masks CPU 0 would keep the `wifi` thread from running at all, so a ring has to run on CPU 1 (SMP), as in osmosdr.

A release restores this, all with the PHY powered, before the client drops:

- gain back to the AGC (`force_rx_gain(0, ...)`);
- the PHY's low-pass codes (`lpf_saved[]` written back, and read again at the next claim, since the PHY may have been power-cycled between);
- TX forcing off (`force_txon_mode(0, 0, 0)`, with `CONFIG_ESP_SDR_RFTEST`);
- the 5/6 LO divider off;
- Wi-Fi's channel through `set_chanfreq(centre MHz, bw)`, a full channel setup that also clears the kHz offset of `esp_sdr_tune()`.

The app gives the channel to the arbiter (`esp_sdr_arb_wifi_set_channel()`, from `esp_wifi_get_channel()`, in its own thread before the SDR starts). The call goes into the blob, which can wait on the `wifi` thread or on a CPU the SDR's thread holds. That hung on multiapp, where the worker owned CPU 1 and the blob's spinlock holder could not run, so the arbiter makes no such call. HT40 shifts the center by 10 MHz and sets bw 1, and that value is unverified. A passive run tuned nothing and retunes nothing.

`CONFIG_ESP_SDR_ARB_PHY_CYCLE` adds a real PHY power-down and up after the restore when Wi-Fi is already awake. It resets what the explicit restore might miss, at the cost of the power-up time in Wi-Fi's wake. It is off by default.
:::

:::{dropdown} Library behavior, API and Kconfig
Snapshots, ring runs and TX (`esp_sdr_dac_begin()`) return `-EBUSY` without a claim. A passive capture needs Wi-Fi's PHY on and returns `-EAGAIN` otherwise. Setting frequency, gain or filter without a claim stores the setting, and the claim applies it (`esp_sdr_rx_prepare()`). Without `CONFIG_ESP_SDR_ARB` every path is as before.

`esp_sdr_ring_run()` checks `esp_sdr_arb_window_over()` where it checks the stop request, once per unit at half the unit. It ends like a stop, with status `ESP_SDR_RING_WINDOW` and return 0. A failure keeps its own status (`LATE`, `AGE`, ...). An app counts time slot ends apart from failures that way. Each run restarts the output index at 0, so a sink sees the time slots as runs. The gap between them is the time between claims.

The API is in `esp_sdr_arb.h` (group `esp_sdr_arb`):

| Call | Purpose |
|---|---|
| `esp_sdr_arb_claim(wait, &deadline_us)` | take the radio in a Wi-Fi sleep; `-EBUSY`, `-EAGAIN` on timeout |
| `esp_sdr_arb_release()` | restore, drop the client |
| `esp_sdr_arb_window_over()` | deadline passed or Wi-Fi asked; IRAM, interrupt safe |
| `esp_sdr_arb_set_stop_hook(fn, user)` | what Wi-Fi's wake calls (cleared by the release) |
| `esp_sdr_arb_get_stats()` | time slots, SDR time, preemptions, timeouts, wait max, deadline misses, Wi-Fi on and off counts, learned period, interval error |
| `esp_sdr_arb_trace()` | weak hook, called for every event; no in-tree user logs it |

The Kconfig options and their defaults:

- `ESP_SDR_ARB` needs `ESP_SDR_WIFI_SHARED`, or `ESP_SDR_AS_EXTENSION` under multiapp on the S3.
- `ESP_SDR_ARB_MARGIN_US` 3000, `ESP_SDR_ARB_MIN_WINDOW_US` 8000, `ESP_SDR_ARB_PREEMPT_WAIT_US` 5000, `ESP_SDR_ARB_MIN_WAKE_US` 1000.
- `ESP_SDR_ARB_WIFI_FLAG` (y): the SDR's power calls also set `phy_wifi_enable_set`.
- `ESP_SDR_ARB_PHY_CYCLE`: off by default.

Under multiapp the arbiter is in the shared `phy` module with the same names. Added for the module split are `esp_sdr_arb_set_ops()` (the SDR's prepare and restore, since `phy` cannot import from `sdr`) and `esp_sdr_arb_wifi_attach()` (the driver's channel getter). Without Wi-Fi attached, `esp_sdr_init()` keeps a standing claim with no deadline. `esp_sdr_arb_wifi_attached()` tells which case holds.
:::

The bench is the multiapp `coex` extension (`apps/multiapp/ext/coex.c`). `coex sdr <seconds> [ring] [freq_mhz]` claims, runs to the deadline and releases in a loop. It prints time slots, SDR time and duty, samples, preemptions, deadline misses, ring window ends and index gaps (ring only). `coex arb` prints the arbiter's counters. `coex sdr N burst` is not ported (`-ENOTSUP`).

### C: Swap, state lost

`esp_now_deinit()`, `esp_wifi_stop()` and `esp_wifi_deinit()` run first, then the SDR, then the reverse. Reconnect costs about 1 to 3 s with DHCP (M). A multiapp reboot into the other app costs 177 to 386 ms to `main()`, plus the join (M). The Zephyr driver never calls `esp_wifi_deinit()` yet.
