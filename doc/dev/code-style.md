# Code style for C sources

<!-- nav-start -->
Previous: [Writing the docs](writing.md) · Up: [Reference](index.md) · Next: [Code placement](code-placement.md)
<!-- nav-end -->

Status: in use for converted modules; the rest follows module by module. This page holds the rules for C code in `lib/`, `apps/` and `drivers/`. `include/` is checked only for string literals (see "Refactors keep the strings"); the other tests run on the paths of the converted modules. Read it before you write or review C.

## Overview

The code structure and the names say what happens. A comment says why it happens. Four rules shape the structure (names, flat control flow, short functions, repeated patterns in helpers). Two keep hot code fast and chip differences in one place. Tests in `tests/host/` check what a scan can decide: `test_code_style.py` C1 to C3, `test_code_rules.py` C4 to C7, `test_refactor_literals.py` that a refactor keeps every string. Each rule below says what is checked and what stays with the reviewer.

## The rules

### C1 Speaking names

Use speaking names, for variables too. A function is `verb_object`, such as `ring_advance_reader`. A variable is a noun that says what it holds, with a unit suffix where a unit exists: `_cycles`, `_hz`, `_samples`, `_bytes`, `_us`. Short names are allowed only as `i`, `j`, `k` for plain index counters and `i`, `q` for I/Q sample values. `n` is not allowed. The check reads the locals and parameters of every function, and nothing else: file-scope statics and function names are not looked at. It flags a name of one or two characters that is not in `ALLOWED_SHORT_NAMES`. The set is `i`, `j`, `k`, `q` and five more:

- `id` is an English word.
- `sh` is the shell handler parameter of Zephyr.
- `p1`, `p2` and `p3` are the parameters of a `k_thread_entry_t`.
- `ap` is the `va_list` idiom.

The scanner finds declarations by a pattern, so it misses some (function pointers, typedef names without `_t`). Checked by `test_code_style.py`.

### C2 Flat control flow

A function body nests at most 3 control levels. Take guard clauses with early `return` or `continue`, and move the inner part into a `static ALWAYS_INLINE` helper named after what it does. Checked by `test_code_style.py`. What counts as a level:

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

A function does one job and has at most 80 lines of body. Split by job, not by line count. Checked by `test_code_style.py`, length only: the count is every line between the braces, blank and comment lines included.

### C4 Comments give the reason

A comment names the constraint, the measurement, the datasheet section or the trap. It never narrates the next line, and no code stays commented out.

`test_code_rules.py` finds commented-out code: a comment line that reads as a C statement (a call, an assignment, a `return`, a block bracket) and is not prose. It is conservative, so that it has no false positive on the converted modules: prose with two or more words around a `;`, indented examples and the lines between `@code` and `@endcode` are skipped. A comment that narrates the next line is not decidable by a scan. That stays with review.

### C5 Repeated patterns go to libraries

A pattern that occurs 3 or more times goes into a helper header. The shared ones live in `include/esp_sdr/util/` (planned). Reuse Zephyr first: `WAIT_FOR`, `sys_put_le16`, `K_SPINLOCK`, `FIELD_PREP`, `FIELD_GET`, `GENMASK`.

A module does not define its own `ALWAYS_INLINE` (or a macro whose body is the `always_inline` attribute), does not wrap the hot tag in a file-level macro of its own (`HOT`, `GL_HOT`, `LORA_HOT`, `OFDM_HOT`, `QAM_HOT`, any `#define` of a name with the word `HOT`), and does not read a cycle counter with inline assembly or a macro (`rsr ... ccount`, `csrr` or `csrrs` with `cycle`, `mcycle`, `0xc00`, `0xb00` or `0x7e2`, `rdcycle`). The tags come from `esp_sdr/esp_sdr_place.h` (`ESP_SDR_HOT`, `ESP_SDR_HOT_WITH`), the reader is `esp_sdr_cycles()` from `esp_sdr/util/cycles.h`. `test_code_rules.py` checks all of it and names a reader by its own function or macro. A wrapper stays only with an allowlist reason that says what it adds beyond `ESP_SDR_HOT` (an attribute such as `noinline`, a Kconfig switch, an empty host build). A pattern that occurs 3 times is found by reading: that stays manual.

Meta programming through macros is allowed, in Zephyr's style:

- Prefer a `static inline` function wherever a function can do the job. Use a macro only where it must take a statement block, a type or a token.
- Names are `UPPER_CASE`. A statement macro is a `do { } while (0)` block.
- A lock that must survive an early `return` is a guard declaration with `__attribute__((cleanup))`, such as `ESP_SDR_MUTEX_GUARD(&mutex);` from `esp_sdr/util/lock.h`: the compiler releases it on every exit from the block. A measured or interrupt-locked block uses a `K_SPINLOCK`-style scope `for`. Inside such a scope `break` and `continue` end the scope, not an enclosing loop, so check for them when converting a block.
- Generated tables use `FOR_EACH`, `LISTIFY` and `COND_CODE_1`.



### C6 Hot code

Hot code is a function whose placement category is `PACED_SAMPLE`, `PACED_CHUNK`, `PACED_EVENT`, `SAMPLE`, `CHUNK` or `EVENT`, however it is tagged: `ESP_SDR_CODE`, `ESP_SDR_HOT` (`ESP_SDR_CODE` plus `optimize("O3")`), `ESP_SDR_HOT_WITH`, or a file's own wrapper of them (`OFDM_HOT(cat, fn)`, `LORA_HOT(fn)`), whose category is its first argument or the one in its `#define`. `COLD` and `NOCACHE` are not hot, and the word `HOT` in a name is not a category. Its helpers are `ALWAYS_INLINE`, its placement tags stay, and a zero-overhead loop body is never split into a called function. [Hot loops](hot-loops.md) and [Code placement](code-placement.md) say why. `test_code_rules.py` checks the callees: every function that the same translation unit defines (the `.c` file and the headers of its directory that it includes) and that a hot function calls is `static ALWAYS_INLINE` (the macro, or `__attribute__((always_inline))`, also through a `#define` that stands for it) or hot itself. A `static inline` without `ALWAYS_INLINE` is a hint the compiler may refuse, so it fails too, and so does a macro such as `FUNC_NO_INLINE`. A call written through a function-like macro of the same file (`PROF_T(t0)` that expands to `prof_now()`) counts as a call of the function in the macro's body. The check does not prove that the loop is flat or that the code stays in its region. A change is proven by `scripts/place/place_diff.py` (no region move, no inner-loop growth), a look at the disassembly with `objdump`, and a board A/B run of the regression suites. Those stay manual. Blind spots of the scan: a callee defined in a file that is not in the unit (a header outside the directory, a library), a macro defined in another file that expands to a call, a call through a function pointer, and `#if` combinations (see below).

### C7 Chip differences

Choose a chip difference once, at build time, not inside a function body. A difference that is a constant or a register address goes into a table or a helper in a header. A difference in behaviour goes behind a function declared in a shared header, with one implementation file per chip under `src/soc/<soc>/`, picked in `CMakeLists.txt` by `CONFIG_SOC_*`. Shared code then calls the function on every chip and stays free of `#if`. Where an `#if` is unavoidable, test a capability (a Kconfig `HAS_*` symbol, `DT_HAS_COMPAT_STATUS_OKAY`), not a chip name, because the next chip with the same block then needs no edit. The Great Scott Gadgets Apollo debugger keeps its board code apart in the same way.

`test_code_rules.py` fails an `#if`, `#ifdef` or `#elif` on `CONFIG_SOC_*` (also inside `IS_ENABLED()` or `defined()`) between the braces of a function. A test of a capability, such as `CONFIG_ESP_SDR_HAS_*`, is not looked at.

## Where the checks apply

The tests check only the paths in the `CONVERTED` list of `test_code_style.py`. Each module conversion adds its paths, so the list grows. Assembly (`.S`) files and `tests/unit` are out of scope. To measure a module before adding it, run `python3 tests/host/test_code_style.py <paths>` or `python3 tests/host/test_code_rules.py [--summary] <paths>`.

The scanner (`tests/host/csource.py`) blanks comments and string and character literals and keeps line numbers. It reads each `#if` group once per arm: a group with an `#else` or `#elif` is scanned once with each arm live, so a function that exists in two variants (a host and a chip version, an `IS_ENABLED` fallback) is judged in both. Include guards and `#if 0` bodies are skipped, and a plain `#if` group stays whole. Nested groups are covered arm by arm, not in every combination. A combination that no single pass selects is not seen, and neither is a callee that only a combination of two `#if` groups defines. Macros are read from the text of every arm, not evaluated.

Findings that must stay are listed with a reason in `tests/host/data/code_rules_allow.tsv`: rule, path, symbol and reason, tab separated. The symbol is the function for C7, the macro or the function that reads the counter for C5, and `function>callee` for C6: one entry per call of a hot function to a helper that is neither `ALWAYS_INLINE` nor hot, there is no wildcard. An entry that matches no finding fails the test, so the list cannot keep a debt that was paid. A C6 entry says the callee existed already at the base the work started from (`994da862`); a helper that a refactor extracted is made `static ALWAYS_INLINE` instead of listed. The C6 and C7 entries are debts, not approvals: they mark code that needs a `place_diff` run and a board A/B before it can change.

## Refactors keep the strings

`test_refactor_literals.py` compares the files of a module (`apps/<name>`, `lib/<name>`, `drivers/<name>`, `include/`) that changed against a base: the set of string literals with comments stripped, and the set of `#include` lines. A moved literal passes. An added, dropped or edited literal fails, so a log line or a name for Kconfig, the device tree or the shell does not change under a rename. An added `#include <esp_sdr/util/...>` passes, any other include change fails. Exceptions go into `tests/host/data/refactor_literals_allow.tsv`, each with a reason and the base (first column, a commit hash) that it was written against.

The base is `$CODE_STYLE_BASE`, else `git merge-base HEAD main`, else `origin/main`. A `$CODE_STYLE_BASE` that names no commit fails the test. Without the variable the test skips with the reason when there is no base, or when HEAD is the base and nothing changed. An allowlist entry counts only when the run's base is the commit it names: against another base it is ignored, neither an exception nor stale, because another base shows other differences. Move the entries to the new base when you change the base. It compares sets, so a literal that is dropped from one of two uses is not seen. The CI job "Host tools" checks out with the default depth of 1, so it has no `main` and skips there. The test runs on a developer's clone.

## See also

- [Writing the docs](writing.md): the rules for a doc page.
- [Code placement](code-placement.md): regions, usage categories and the placement tools.
- [Hot loops](hot-loops.md): the loops that C6 protects.
- [Testing](testing.md): where the host tests run.

<!-- nav-start -->
Previous: [Writing the docs](writing.md) · Up: [Reference](index.md) · Next: [Code placement](code-placement.md)
<!-- nav-end -->
