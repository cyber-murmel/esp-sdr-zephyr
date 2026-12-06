# Code style for C sources

<!-- nav-start -->
Previous: [Writing the docs](writing.md) · Up: [Reference](index.md) · Next: [Code placement](code-placement.md)
<!-- nav-end -->

Status: in use for converted modules; the rest follows module by module. This page holds the rules for C code in `lib/`, `include/` and `drivers/`. Read it before you write or review C.

## Overview

The code structure and the names say what happens. A comment says why it happens. Four rules shape the structure (names, flat control flow, short functions, repeated patterns in helpers). Two keep hot code fast and chip differences in one place. `tests/host/test_code_style.py` checks C1 to C3 and nothing else.

## The rules

### C1 Speaking names

Use speaking names, for variables too. A function is `verb_object`, such as `ring_advance_reader`. A variable is a noun that says what it holds, with a unit suffix where a unit exists: `_cycles`, `_hz`, `_samples`, `_bytes`, `_us`. Short names are allowed only as `i`, `j`, `k` for plain index counters and `i`, `q` for I/Q sample values. `n` is not allowed. The check reads the locals and parameters of every function, and nothing else: file-scope statics and function names are not looked at. It flags a name of one or two characters that is not in `ALLOWED_SHORT_NAMES`. The set is `i`, `j`, `k`, `q` and five more:

- `id` is an English word.
- `sh` is the shell handler parameter of Zephyr.
- `p1`, `p2` and `p3` are the parameters of a `k_thread_entry_t`.
- `ap` is the `va_list` idiom.

The scanner finds declarations by a pattern, so it misses some (function pointers, typedef names without `_t`). Checked.

### C2 Flat control flow

A function body nests at most 3 control levels. Take guard clauses with early `return` or `continue`, and move the inner part into a `static ALWAYS_INLINE` helper named after what it does. Checked. What counts as a level:

- `if`, `for`, `while`, `do` and `switch` add one level each, with or without braces.
- `else` and `else if` add none beyond their `if`.
- A `case` adds none beyond its `switch`.
- A scope macro such as `K_SPINLOCK(&lock) { }` adds one, as it is a loop.
- A label and a statement macro call without a trailing `;` add none.

```c
/* before: four levels */
for (i = 0; i < count; i++) {
	if (chunk_valid(&chunks[i])) {
		if (chunks[i].length_bytes > 0) {
			if (!ring_full(ring)) {
				ring_push(ring, &chunks[i]);
			}
		}
	}
}

/* after: a guard clause and a named helper */
static ALWAYS_INLINE void ring_push_if_usable(struct ring *ring, const struct chunk *chunk)
{
	if (!chunk_valid(chunk) || chunk->length_bytes == 0 || ring_full(ring)) {
		return;
	}
	ring_push(ring, chunk);
}

for (i = 0; i < count; i++) {
	ring_push_if_usable(ring, &chunks[i]);
}
```

### C3 One job per function

A function does one job and has at most 80 lines of body. Split by job, not by line count. Checked (length only): the count is every line between the braces, blank and comment lines included.

### C4 Comments give the reason

A comment names the constraint, the measurement, the datasheet section or the trap. It never narrates the next line, and no code stays commented out. Checked by review.

### C5 Repeated patterns go to libraries

A pattern that occurs 3 or more times goes into a helper header. The shared ones live in `include/esp_sdr/util/` (planned). Reuse Zephyr first: `WAIT_FOR`, `sys_put_le16`, `K_SPINLOCK`, `FIELD_PREP`, `FIELD_GET`, `GENMASK`.

Meta programming through macros is allowed, in Zephyr's style:

- Prefer a `static inline` function wherever a function can do the job. Use a macro only where it must take a statement block, a type or a token.
- Names are `UPPER_CASE`. A statement macro is a `do { } while (0)` block.
- A lock that must survive an early `return` is a guard declaration with `__attribute__((cleanup))`, such as `ESP_SDR_MUTEX_GUARD(&mutex);` from `esp_sdr/util/lock.h`: the compiler releases it on every exit from the block. A measured or interrupt-locked block uses a `K_SPINLOCK`-style scope `for`. Inside such a scope `break` and `continue` end the scope, not an enclosing loop, so check for them when converting a block.
- Generated tables use `FOR_EACH`, `LISTIFY` and `COND_CODE_1`.

Checked by review.

### C6 Hot code

Hot code is a function tagged `ESP_SDR_CODE` or `ESP_SDR_HOT` (`ESP_SDR_CODE` plus `optimize("O3")`) with `PACED_*`, `SAMPLE` or `CHUNK`. Its helpers are `ALWAYS_INLINE`, its placement tags stay, and a zero-overhead loop body is never split into a called function. [Hot loops](hot-loops.md) and [Code placement](code-placement.md) say why. A change is proven by `scripts/place/place_diff.py` (no region move, no inner-loop growth) and a board A/B run of the regression suites. Checked by review.

### C7 Chip differences

Choose a chip difference once, at build time, not inside a function body. A difference that is a constant or a register address goes into a table or a helper in a header. A difference in behaviour goes behind a function declared in a shared header, with one implementation file per chip under `src/soc/<soc>/`, picked in `CMakeLists.txt` by `CONFIG_SOC_*`. Shared code then calls the function on every chip and stays free of `#if`. Where an `#if` is unavoidable, test a capability (a Kconfig `HAS_*` symbol, `DT_HAS_COMPAT_STATUS_OKAY`), not a chip name, because the next chip with the same block then needs no edit. The Great Scott Gadgets Apollo debugger keeps its board code apart in the same way. Checked by review.

## Where the check applies

`test_code_style.py` checks only the paths in its `CONVERTED` list. Each module conversion adds its paths, so the list grows. Assembly (`.S`) files and `tests/unit` are out of scope. The scanner blanks comments and string and character literals, and ignores preprocessor lines. Of each `#if` group it reads only the first live arm, and it skips `#if 0` bodies, so braces that differ between arms cannot merge two functions. To measure a module before adding it, run `python3 tests/host/test_code_style.py <paths>`.

## See also

- [Writing the docs](writing.md): the rules for a doc page.
- [Code placement](code-placement.md): regions, usage categories and the placement tools.
- [Hot loops](hot-loops.md): the loops that C6 protects.
- [Testing](testing.md): where the host tests run.

<!-- nav-start -->
Previous: [Writing the docs](writing.md) · Up: [Reference](index.md) · Next: [Code placement](code-placement.md)
<!-- nav-end -->
