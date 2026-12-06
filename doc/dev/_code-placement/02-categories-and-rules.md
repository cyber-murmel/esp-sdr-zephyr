## Usage categories

`include/esp_sdr/esp_sdr_place.h` (Doxygen group `esp_sdr_place`) defines the categories. The
macros name a use, never a place.

### Code

`ESP_SDR_CODE(cat, fn)` stands before the definition of function `fn`:

```c
ESP_SDR_CODE(PACED_SAMPLE, fir_feed)
static __attribute__((optimize("O3"))) void fir_feed(const uint32_t *p, uint32_t a, uint32_t m)
```

| Category | Use |
| --- | --- |
| `PACED_SAMPLE`, `PACED_CHUNK`, `PACED_EVENT` | On a paced path, where a stall loses samples or misses a deadline (the receive ring and its sinks, DMA interrupts, transmit feeders, an ACK burst): per sample, per chunk or unit, per burst |
| `SAMPLE`, `CHUNK`, `EVENT` | A consumer with slack behind a buffer: per sample, per chunk or poll, per packet |
| `COLD` | Init, shell, logging, errors: always flash, never in the hot block |
| `NOCACHE` | Runs while the cache is off (the ring's park loop, the double exception vector): always IRAM, no rule moves it |

- An assembler function's `.section` line is `ESP_SDR_ASM_SECTION(cat, fn)`.
- Attributes for the code generator (`noinline`, `optimize("O3")`, `hot`) stay at the site.
- A hot function is tagged `ESP_SDR_HOT(cat, fn)`, which adds `optimize("O3")`, or
  `ESP_SDR_HOT_WITH(cat, fn, attributes)` with other attributes (`hot`, `noinline, noclone`). A file
  may wrap either in a macro of its own, such as `#define GL_HOT(cat, fn) ESP_SDR_HOT_WITH(cat, fn, hot)`.

### Data

| Macro | Use |
|---|---|
| `ESP_SDR_DATA(cat, name)` | on a definition |
| `ESP_SDR_DATA_F(cat, name, flag)`, `ESP_SDR_DATA_F2(cat, name, flag, flag)` | the same, with constraints |
| `ESP_SDR_BUF_DEFINE(cat, type, name, dims, align, flag)` | defines an aligned buffer |
| `ESP_SDR_STACK_DEFINE(name, size)` | defines a kernel thread stack (category `STACK`) |
| `ESP_SDR_STACK_DEFINE_C(cat, name, size)` | the same, for a stack of another category (`RXMODE`) |

```c
static struct esp_sdr_iq16 burst[ESP_SDR_SAMPLES_MAX] ESP_SDR_DATA(BULK, burst);
static ESP_SDR_DATA_F2(STATE, sk, NOINIT, ATOMIC) struct { struct k_sem go, done; } sk;
ESP_SDR_STACK_DEFINE(esdr_rx_stack, 2560);
```

| Category | Use |
| --- | --- |
| `STATE` | Read and written per sample or chunk |
| `TABLE` | Read-only, read per sample |
| `BULK` | Captures, histories, profiler samples, data touched only now and then |
| `SCRATCH` | Reused between calls |
| `STACK` | Thread stacks |
| `RXMODE` | Data that exists only while the receive mode of a half duplex image runs ([Receive mode data](#receive-mode-data)) |
| `RXMODE_FIRST` | The one object that must be the first of that data: the diag16 library's 80 MS/s start-up test buffer ([Receive mode data](#receive-mode-data)) |

### Flags and checks

| Flag | Checked against the region the rules chose |
| --- | --- |
| `DMA` | Internal RAM only |
| `ATOMIC` | Never PSRAM: kernel objects, spinlocks, atomics |
| `NOINIT` | The code initializes the object itself; needed in a region not zeroed at boot (the high region, the noinit sections, the receive mode's region) |

- A clash stops the build with `esp_sdr_place: ...`, a `GCC error` pragma, so in assembler files
  too.
- With two flags, `NOINIT` comes first.
- `RTC_NOINIT_ATTR` data, the RP2040's `__ramfunc` and the multiapp loader tests
  (`apps/multiapp/ext/hello*.c`) keep their attributes.
- Builds for other targets (native_sim) place nothing.
- `tests/host/test_place_lint.py` fails on a placement attribute or section named anywhere else:
  outside `include/esp_sdr/esp_sdr_place.h` and these exceptions ([Testing](../testing-host.md#host-tests)).

### Receive mode data

`CONFIG_ESP_SDR_S31_HDX` (the S31's half duplex layout: the transmit layout with the diag16 ring in TCM
group 2) keeps what a receive mode needs in TCM group 1, the other DAC bank, between transmit runs.
A transmit run overwrites both banks, so that data exists only while the receive mode runs, and the code that
starts the mode builds it afresh.

| | |
| --- | --- |
| Region `ESP_SDR_RXMODE` | `.esp_sdr_hdx_rx.<n>`, one input section per object; the output section `.esp_sdr_hdx_rx` starts at 0x2F020000 (`lib/esp_sdr/esp_sdr_txmem_s31.ld`), not zeroed, and the linker stops when it reaches group 2 |
| Category `RXMODE` | its rule is `ESP_SDR_RXMODE` in an HDX image and `ESP_SDR_DEFAULT` in any other, so the same source builds in both; a rule or pin can say otherwise |
| Category `RXMODE_FIRST` | the same region and rules, for the object that must be at the start of group 1: the input section has the exact name `.esp_sdr_hdx_rx` (`ESP_SDR_RXMODE_FIRST_ATTR`), which the linker script takes before the numbered ones, whatever order the objects are linked in. `lib/esp_sdr/src/esp_sdr_diag16.c` uses it for `w4_mem_buf` (an engine snapshot beside the running 80 MS/s ring lands there; `scripts/tcm_groups.py --hdx` checks it); one object in an image, no stack form |
| Flags | `NOINIT` is required (the region is not zeroed, the category's `DEFAULT` form ignores it); `DMA` and `ATOMIC` are fine, it is internal RAM |

```c
static uint8_t cell_mem[CELLS][STRIDE] __aligned(64) ESP_SDR_DATA_F(RXMODE, cell_mem, NOINIT);
static struct k_thread radio_thread ESP_SDR_DATA_F2(RXMODE, radio_thread, NOINIT, ATOMIC);
ESP_SDR_STACK_DEFINE_C(RXMODE, radio_stack, 4096);
```

The contract of the receive mode's data, which the placement cannot check:

- It has no initializer: the section is NOLOAD, an `=` is dropped without a sign
  (`tests/host/test_place_lint.py` fails on one after an RXMODE or `ESP_SDR_HIGH_*` placement).
- Nothing touches it between the end of the receive mode and the start of the next one, whatever a transmit
  run left there. A thread object (`struct k_thread`, like `radio_thread` above) is in the data only if the
  thread is joined (or aborted and joined) before a transmit run starts and the object is touched again
  only by `k_thread_create()`; no thread, queue, semaphore or poll event in it is waited on or linked into a
  kernel list after the switch. No `k_timer` or `k_work` in it may be pending, and nothing points into it
  from group 0 or from an interrupt that stays enabled.
- Anything the switch itself reads or writes (state, atomics, locks, kernel objects it waits on) is not RXMODE
  data: it is in group 0.

`tests/host/test_place_lint.py` also fails on a raw `.esp_sdr_hdx_rx` section name: use the category. The
category refuses to build in an image without the layout when a rule or a pin names the region itself.

## Rules

Rules are C headers. The build generates `include/generated/esp_sdr_place_rules.h`
(`lib/esp_sdr/place.cmake`), which includes those that exist; the first definition counts.

### Lookup order

1. `apps/<app>/boards/<normalized board target>.place.h`
2. `apps/<app>/place.h`
3. `lib/esp_sdr/place/boards/<normalized board target>.h`
4. `lib/esp_sdr/place/<SoC series>.h`

`apps/<app>` is `APPLICATION_CONFIG_DIR`. So a regression test that builds an app from its
directory (`tests/regression/*`) gets the app's rules too; before 2026-11-15 it did not.

### Pins and scopes

- A rule gives a category its region: `#define ESP_SDR_PLACE_<cat> <region>`.
- A pin gives one function or object its own region: `ESP_SDR_PIN_CODE_<fn>` or
  `ESP_SDR_PIN_DATA_<name>`.
- `ESP_SDR_RULE` takes a lower level's pin back.

Both rules and pins can be narrowed:

- To a scope, the compile definition `ESP_SDR_PLACE_SCOPE` of an app's sources
  (`target_compile_definitions(app PRIVATE ESP_SDR_PLACE_SCOPE=ubertooth)`):
  `ESP_SDR_PLACE_<scope>_<cat>`, `ESP_SDR_PIN_CODE_<scope>_<fn>`. multiapp builds each extension
  with its name as the scope, and its `place.h` includes the apps', so each keeps its rules.
- To a file that defines `ESP_SDR_PLACE_FILE` ahead of its tags (static names repeat across
  files): `ESP_SDR_PIN_DATA_<file>_<name>`.

A tag is looked up in this order: the file's pin, the scope's pin, the pin, the scope's rule, the
rule.

### Pins kept as before

The chip headers hold the categories as the code was placed before them. Where a function or buffer
sat elsewhere than its category says, a pin marked "as before" keeps it there:

- the receive sinks that run per sample from flash;
- the transmit DAC's player;
- Ubertooth's per-poll chain in IRAM;
- the link's OFDM, QAM and BCH split;
- MicroPython's PSRAM stacks.

Each such pin is a candidate for a measured change.
