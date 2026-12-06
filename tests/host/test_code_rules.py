# SPDX-License-Identifier: GPL-3.0-or-later
"""Code style rules C4 to C7 of the converted C modules (doc/dev/code-style.md) that a scan can decide:

- C4: no commented-out code (comment lines that read as C statements);
- C5: no private copy of a helper that include/esp_sdr/ owns (ALWAYS_INLINE, HOT, GL_HOT, LORA_HOT, a cycle
  counter reader in inline assembly);
- C6: a callee of a hot function in the same translation unit is ALWAYS_INLINE or hot itself;
- C7: no #if on CONFIG_SOC_* inside a function body.

Only the paths in test_code_style.CONVERTED are checked. Findings that must stay are listed with a reason in
tests/host/data/code_rules_allow.tsv (rule, path, symbol, reason); an entry that no longer matches fails too.

Tool mode: python3 tests/host/test_code_rules.py [--summary] <files or directories...> prints the findings of
any path, to measure a module before it is added to CONVERTED."""

import re
import sys
from pathlib import Path

from csource import (directive_words, functions_ex, lex, line_of, source_variants, strip_comments)
from test_code_style import CONVERTED, REPO, SUFFIXES, files_under

ALLOW_FILE = REPO / "tests/host/data/code_rules_allow.tsv"

# What the shared headers own: include/esp_sdr/util/ (ALWAYS_INLINE, esp_sdr_cycles()) and include/esp_sdr/esp_sdr_place.h
# (ESP_SDR_HOT, ESP_SDR_HOT_WITH). A file-level wrapper of them (a #define of a name with the word HOT) is banned unless
# the allowlist says what it adds.
CYCLE_READER = re.compile(
    r"\brsr[ \t.][^\"\n]*\bccount\b|\brsr\b[^\"\n]*,[ \t]*234\b|\brdcycle\b"
    r"|\bcsrr[swc]?i?[ \t]+[^,\"\n]+,[ \t]*(?:0x7e2|0xc00|0xc80|0xb00|0xb80|m?cycleh?)\b",
    re.I)
DEFINE = re.compile(r"^[ \t]*#[ \t]*define[ \t]+(\w+)(\([^)\n]*\))?[ \t]*((?:\\\n|[^\n])*)", re.M)

# Categories of ESP_SDR_CODE() (esp_sdr_place.h). The hot ones are per sample or chunk, paced or not, and per event.
CATEGORIES = {"PACED_SAMPLE", "PACED_CHUNK", "PACED_EVENT", "SAMPLE", "CHUNK", "EVENT", "COLD", "NOCACHE"}
HOT_CATEGORIES = {"PACED_SAMPLE", "PACED_CHUNK", "PACED_EVENT", "SAMPLE", "CHUNK", "EVENT"}
TAGS = {"ESP_SDR_CODE", "ESP_SDR_HOT", "ESP_SDR_HOT_WITH"}
TAG_USE = re.compile(r"\b([A-Z][A-Z0-9_]*)\b(?:[ \t\n]*\([ \t\n]*(\w+))?")
ALWAYS_INLINE_TAG = re.compile(r"\bALWAYS_INLINE\b|__attribute__\s*\(\(\s*(?:[^()]*,\s*)?(?:__)?always_inline(?:__)?\b")
CALL = re.compile(r"(?<![\w.>])([A-Za-z_]\w*)\s*\(")
NOT_CALLS = {"if", "for", "while", "switch", "return", "sizeof", "typeof", "__typeof__", "defined", "offsetof",
             "alignof", "_Alignof", "__attribute__", "__builtin_expect", "__asm__", "asm", "_Static_assert"}
QUOTED_INCLUDE = re.compile(r"^[ \t]*#[ \t]*include[ \t]*\"([^\"\n]+)\"", re.M)

SOC_CONDITION = re.compile(r"\bCONFIG_SOC_\w*")
SOC_DIRECTIVES = ("if", "ifdef", "ifndef", "elif")


def rel_path(path):
    try:
        return path.relative_to(REPO).as_posix()
    except ValueError:
        return path.as_posix()


def read_allowlist(text):
    """{(rule, path, symbol): reason} of the allowlist's text; '#' starts a comment, columns are tab separated."""
    allowed = {}
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        columns = line.split("\t")
        if len(columns) != 4 or not all(column.strip() for column in columns):
            raise ValueError(f"allowlist line {number}: want rule, path, symbol and reason, tab separated")
        rule, path, symbol, reason = (column.strip() for column in columns)
        allowed[(rule, path, symbol)] = reason
    return allowed


# C4: commented-out code.

STATEMENT = re.compile(
    r"^(?:"
    r"(?:return\b[^;]*|goto\s+\w+|break|continue);"  # jumps
    r"|[A-Za-z_]\w*\s*\(.*\)\s*;"  # a call
    r"|\*?[A-Za-z_]\w*(?:\s*(?:->|\.)\s*\w+|\[[^\]]*\])*\s*(?:[-+*/%&|^]|<<|>>)?=\s*[^=\s][^;]*;"  # an assignment
    r"|(?:[A-Za-z_]\w*(?:->\w+|\.\w+)*(?:\+\+|--)|(?:\+\+|--)[A-Za-z_]\w*);"  # an increment
    r"|(?:if|for|while|switch)\s*\(.*\)\s*\{"  # a control head that opens a block
    r"|(?:\}\s*)?else(?:\s+if\s*\(.*\))?\s*\{"
    r"|\}\s*while\s*\(.*\)\s*;"
    r"|do\s*\{"
    r"|[{}]"
    r")$"
)
STATEMENT_WORDS = "return|goto|else|if|while|sizeof|struct|union|enum|const|volatile|unsigned|signed|do|case"
TWO_WORDS = re.compile(r"(?<!\w)(?!(?:" + STATEMENT_WORDS + r")\b)[A-Za-z_]\w*\s+(?!(?:" + STATEMENT_WORDS + r")\b)[A-Za-z_]\w*")
CODE_EXAMPLE = re.compile(r"[@\\]code\b")
CODE_EXAMPLE_END = re.compile(r"[@\\]endcode\b")


def comment_lines(text):
    """(line number, text) of every line of every comment, with the comment marks and a block's leading '*' off."""
    for kind, start, end in lex(text):
        if kind != "comment" or text[start] != "/":
            continue
        number = text.count("\n", 0, start) + 1
        body = text[start:end]
        for offset, raw in enumerate(body.split("\n")):
            line = re.sub(r"^\s*(?:/\*+|//+|\*+(?!/))", "", raw)
            line = re.sub(r"\*+/\s*$", "", line)
            # a tab or two spaces after the mark: an indented example, not code that was commented out
            yield number + offset, ("  " if re.match(r" ?\t|  ", line) else "") + line.strip()


def commented_code(text):
    """(line, text) of the comment lines that read as C: a statement or a block bracket. Lines between @code and
    @endcode (a documented example) are not looked at."""
    example = False
    for number, line in comment_lines(text):
        if CODE_EXAMPLE.search(line):
            example = True
        elif CODE_EXAMPLE_END.search(line):
            example = False
        elif not example and not line.startswith(" ") and STATEMENT.match(line) and not TWO_WORDS.search(re.sub(r'"[^"]*"', '""', line)):
            yield number, line


def c4_findings(text, path):
    return [(number, "commented-out code", "C4", line) for number, line in commented_code(text)]


# C5: local copies of what the shared headers own.

def macro_table(text):
    """{name: [(parameters or None, body)]} of the #define lines of a text, over every arm."""
    table = {}
    for match in DEFINE.finditer(strip_comments(text)):
        table.setdefault(match.group(1), []).append((match.group(2), match.group(3).replace("\\\n", " ")))
    return table


def is_wrapper_name(name):
    """The files' own versions of the hot tag or of ALWAYS_INLINE: GL_HOT, LORA_HOT, OFDM_HOT, HOT, ...; a #define of
    any name whose body is the always_inline attribute is one too."""
    return "HOT" in name.split("_") or "ALWAYS_INLINE" in name


def owners(text):
    """[(first line, last line, name)] of the #define lines and function bodies of a text, to name a reader."""
    spans = []
    lines = strip_comments(text).split("\n")
    at = 0
    while at < len(lines):
        match = re.match(r"[ \t]*#[ \t]*define[ \t]+(\w+)", lines[at])
        last = at
        while match and lines[last].rstrip().endswith("\\") and last + 1 < len(lines):
            last += 1
        if match:
            spans.append((at + 1, last + 1, match.group(1)))
        at = last + 1
    for code in source_variants(text):
        for name, _, open_at, close_at, _ in functions_ex(code):
            spans.append((line_of(code, open_at), line_of(code, close_at), name))
    return spans


def c5_findings(text, path):
    code = strip_comments(text)
    found = []
    for match in DEFINE.finditer(code):
        if is_wrapper_name(match.group(1)) or re.search(r"\balways_inline\b", match.group(3)):
            found.append((line_of(code, match.start()), match.group(1), "C5",
                          f"defines its own {match.group(1)}: use ESP_SDR_HOT or ESP_SDR_HOT_WITH (esp_sdr_place.h), "
                          "ALWAYS_INLINE (zephyr/toolchain.h)"))
    spans = None
    for number, line in enumerate(code.split("\n"), 1):
        match = CYCLE_READER.search(line)
        if match:
            spans = owners(text) if spans is None else spans
            inner = [span for span in spans if span[0] <= number <= span[1]]
            symbol = min(inner, key=lambda span: span[1] - span[0])[2] if inner else "file"
            found.append((number, symbol, "C5", f"reads a cycle counter itself ({match.group(0).strip()}), "
                          "use esp_sdr_cycles() from esp_sdr/util/cycles.h"))
    return found


# C6: callees of hot functions.

def categories(header, macros):
    """The ESP_SDR_CODE() categories a function header names, through ESP_SDR_CODE, ESP_SDR_HOT, ESP_SDR_HOT_WITH and
    the #define wrappers of the unit (a wrapper with a category in its body fixes it, else its first argument is it)."""
    found = set()
    for match in TAG_USE.finditer(header):
        name, argument = match.groups()
        if name in TAGS:
            found.add(argument)
        elif name in macros:
            fixed = {word for _, body in macros[name] for word in re.findall(r"\w+", body) if word in CATEGORIES}
            found |= fixed or {argument}
    return found & CATEGORIES


def is_hot_header(header, macros):
    return bool(categories(header, macros) & HOT_CATEGORIES)


def is_inline_header(header, macros):
    """ALWAYS_INLINE or the always_inline attribute, written out or as the body of a #define the header names."""
    if ALWAYS_INLINE_TAG.search(header):
        return True
    return any(ALWAYS_INLINE_TAG.search(body) for word in re.findall(r"\w+", header) for _, body in macros.get(word, []))


def translation_unit(path, texts):
    """The files of a unit: the file and, transitively, the headers it includes with quotes from its directory."""
    unit = []
    pending = [path]
    while pending:
        current = pending.pop()
        if current in unit or (current not in texts and not current.is_file()):
            continue
        unit.append(current)
        if current not in texts:
            texts[current] = current.read_text(errors="replace")
        for name in QUOTED_INCLUDE.findall(strip_comments(texts[current])):
            pending.append(current.parent / name)
    return unit


def definitions(text):
    """{name: [(line, header, body)]} of the functions of a text, over every arm selection."""
    found = {}
    for code in source_variants(text):
        for name, name_at, open_at, close_at, statement in functions_ex(code):
            header = code[statement:name_at].strip()
            body = code[open_at + 1:close_at]
            entry = (line_of(code, name_at), header, body)
            if entry not in found.setdefault(name, []):
                found[name].append(entry)
    return found


def callees(body, macros=None, seen=()):
    """The functions a body calls. A call of a function-like macro of macros stands for the calls in the macro's body;
    other all-capital names are macros of other files and not followed."""
    macros = macros or {}
    found = set()
    for name in CALL.findall(body):
        if name in NOT_CALLS:
            continue
        if name in macros:
            if name not in seen:
                for parameters, expansion in macros[name]:
                    if parameters is not None:
                        found |= callees(expansion, macros, seen + (name,))
        elif not re.fullmatch(r"[A-Z][A-Z0-9_]*", name):
            found.add(name)
    return found


def c6_findings(path, texts, cache):
    """(line, "function>callee", rule, detail) for the hot functions defined in path: every callee defined in the same
    translation unit must be ALWAYS_INLINE or hot itself."""
    unit = translation_unit(path, texts)
    table = {}  # name -> [(file, line, header, body)]
    wrappers = {}
    for member in unit:
        if member not in cache:
            cache[member] = definitions(texts[member])
        for name, entries in cache[member].items():
            table.setdefault(name, []).extend((member, *entry) for entry in entries)
        for name, entries in macro_table(texts[member]).items():
            wrappers.setdefault(name, []).extend(entries)
    own_macros = macro_table(texts[path])
    found = set()
    for name, line, header, body in ((n, e[0], e[1], e[2]) for n, es in cache[path].items() for e in es):
        if not is_hot_header(header, wrappers):
            continue
        for callee in sorted(callees(body, own_macros) - {name}):
            for member, at, callee_header, _ in table.get(callee, []):
                if not is_hot_header(callee_header, wrappers) and not is_inline_header(callee_header, wrappers):
                    found.add((line, f"{name}>{callee}", "C6", f"{name} calls {callee} ({rel_path(member)}:{at}), "
                               "neither ALWAYS_INLINE nor hot"))
    return sorted(found)


# C7: chip selection inside a function body.

def c7_findings(text, path):
    lines = strip_comments(text).split("\n")
    soc_lines = {}
    for at, line in enumerate(lines):
        if not line.lstrip().startswith("#") or (at and lines[at - 1].rstrip().endswith("\\")):
            continue
        word, cond, last = directive_words(lines, at)
        if word in SOC_DIRECTIVES and SOC_CONDITION.search(cond):
            soc_lines[at + 1] = f"#{word} {cond}"
    found = set()
    for code in source_variants(text):
        for name, _, open_at, close_at, _ in functions_ex(code):
            first, last = line_of(code, open_at), line_of(code, close_at)
            for line, directive in soc_lines.items():
                if first < line <= last:
                    found.add((line, name, "C7", f"chip selection by {directive[:60]}"))
            for match in re.finditer(r"\bIS_ENABLED\s*\(\s*CONFIG_SOC_\w*", code[open_at:close_at]):
                found.add((line_of(code, open_at + match.start()), name, "C7", f"chip selection by {match.group(0)}"))
    return sorted(found)


def check_file(path, texts, cache):
    """(line, symbol, rule, detail) of every C4 to C7 finding of one file."""
    if path not in texts:
        texts[path] = path.read_text(errors="replace")
    text = texts[path]
    return c4_findings(text, path) + c5_findings(text, path) + c6_findings(path, texts, cache) + c7_findings(text, path)


def scan(entries):
    """Findings of the paths, as ((rule, path, symbol), message) pairs, sorted."""
    texts, cache, found = {}, {}, set()
    for entry in entries:
        for path in files_under(entry):
            for line, symbol, rule, detail in check_file(path, texts, cache):
                found.add((rule, rel_path(path), symbol, line, detail))
    return sorted(found, key=lambda item: (item[1], item[3], item[0], item[2]))


def message(item):
    rule, path, symbol, line, detail = item
    return f"{path}:{line}: {symbol}: {rule}: {detail}"


def is_allowed(item, allowed):
    """Whether an entry names the finding's rule, file and symbol (a C6 symbol is "function>callee")."""
    return (item[0], item[1], item[2]) in allowed


def unallowed(items, allowed):
    return [message(item) for item in items if not is_allowed(item, allowed)]


def load_allowlist():
    return read_allowlist(ALLOW_FILE.read_text()) if ALLOW_FILE.exists() else {}


def test_converted_modules_follow_the_rules():
    found = unallowed(scan(CONVERTED), load_allowlist())
    assert not found, "code rule violations (doc/dev/code-style.md, tests/host/data/code_rules_allow.tsv):\n" + "\n".join(found)


def test_allowlist_entries_are_in_use():
    allowed = load_allowlist()
    items = scan(CONVERTED)
    used = {(rule, path, symbol) for rule, path, symbol, _, _ in items}
    stale = sorted(set(allowed) - used)
    assert not stale, "allowlist entries that match no finding, delete them:\n" + "\n".join("\t".join(e) for e in stale)


def test_allowlist_entries_are_converted_files_with_reasons():
    for (rule, path, symbol), reason in load_allowlist().items():
        assert rule in ("C4", "C5", "C6", "C7"), rule
        assert any(path.startswith(entry) for entry in CONVERTED), f"{path} is not a converted path"
        assert (REPO / path).is_file(), path
        assert len(reason) > 20, f"{rule} {path} {symbol}: say why"


# Scanner tests: small C snippets, one per rule.

def wrap(body, name="work", head="static void"):
    return f"{head} {name}(void)\n{{\n{body}\n}}\n"


def c4(text):
    return [line for _, line in commented_code(text)]


def test_commented_out_statements_are_found():
    assert c4("// x = foo(1);\n") == ["x = foo(1);"]
    assert c4("/* ring_push(ring, chunk); */\n") == ["ring_push(ring, chunk);"]
    assert c4("/*\n * return -EINVAL;\n * if (a) {\n * }\n */\n") == ["return -EINVAL;", "if (a) {", "}"]
    assert c4("// p->count += 2;\n// i++;\n// } else {\n") == ["p->count += 2;", "i++;", "} else {"]
    assert c4("// a[3] = 4;\n// do {\n// } while (x);\n// break;\n") == ["a[3] = 4;", "do {", "} while (x);", "break;"]


def test_prose_in_comments_is_not_code():
    assert c4("/* Waits for the lock; then the ring is free. */\n") == []
    assert c4("// The caller sets x = 3 before the call.\n// See ring_push() for the details;\n") == []
    assert c4("/* e.g. memcpy(dst, src, size); copies it. */\n// Returns 0 on success; -EBUSY otherwise.\n") == []
    assert c4("/* a == b; c != d */\n// if the ring is full, wait.\n// x = y or z;\n") == []
    assert c4("/* Table: { 1, 2 } */\n// foo bar baz {\n") == []


def test_indented_examples_are_not_commented_out_code():
    assert c4("/*\n *\tfoo(1);\n *   bar(2);\n * baz(3);\n */\n// \tx = 1;\n//   y = 2;\n//z = 3;\n") == ["baz(3);", "z = 3;"]


def test_documented_examples_between_code_marks_are_skipped():
    text = "/**\n * @code\n * ring_push(ring, chunk);\n * @endcode\n * x = foo();\n */\n"
    assert c4(text) == ["x = foo();"]


def test_comment_markers_in_code_and_strings_are_no_comments():
    assert c4('puts("// x = 1;"); char c = \'/\';\n') == []


def test_comment_line_numbers_are_right():
    assert [number for number, _ in commented_code("int a;\n/* one\n * x = 1;\n */\n// y = 2;\n")] == [3, 5]


def banned(text):
    return [symbol for _, symbol, _, _ in c5_findings(text, "x.c")]


def test_own_macros_are_found():
    assert banned("#define ALWAYS_INLINE inline\n") == ["ALWAYS_INLINE"]
    assert banned("#  define HOT(fn) x\n#define GL_HOT(c, f) y\n#define LORA_HOT 1\n") == ["HOT", "GL_HOT", "LORA_HOT"]
    assert banned("#define OFDM_HOT(c, f) ESP_SDR_CODE(c, f)\n#define APP_HOT_WITH(f) x\n#define MY_ALWAYS_INLINE 1\n") \
        == ["OFDM_HOT", "APP_HOT_WITH", "MY_ALWAYS_INLINE"]
    assert banned("#define RS_INLINE static inline __attribute__((always_inline))\n") == ["RS_INLINE"]
    assert banned("#define MY_SHOT 1\n#define ESP_SDR_INLINE 2\nint HOT_COUNT;\n/* #define HOT 1 */\n") == []


def test_own_cycle_readers_are_found_by_the_name_of_the_reader():
    for asm in ('__asm__ volatile("rsr.ccount %0" : "=r"(c));', '__asm__ volatile("rsr %0, ccount" : "=a"(c));',
                '__asm__ volatile("rsr %0, 234" : "=a"(c));',
                '__asm__ volatile("csrr %0, 0x7e2" : "=r"(c));', '__asm__ volatile("csrr %0, cycle" : "=r"(c));',
                '__asm__ volatile("csrr %0, mcycleh" : "=r"(c));', '__asm__ volatile("csrr %0, 0xB00" : "=r"(c));',
                '__asm__ volatile("csrr %0, 0xc00" : "=r"(c));', '__asm__ volatile("csrrs %0, 0xc00, x0" : "=r"(c));',
                '__asm__ volatile("rdcycle %0" : "=r"(c));'):
        assert banned(wrap(asm, "now", "static uint32_t")) == ["now"], asm
    assert banned('__asm__ volatile("csrr %0, mstatus" : "=r"(c));\nx = esp_sdr_cycles();\n// rsr.ccount\n') == []
    assert banned("x = esp_cpu_get_cycle_count();") == []


def test_readers_in_defines_and_outside_functions_are_named():
    assert banned('#define NOW() ({ uint32_t v; __asm__ volatile("rsr.ccount %0" : "=a"(v)); v; })\n') == ["NOW"]
    assert banned('#define NOW() \\\n  ({ uint32_t v; \\\n  __asm__ volatile("csrr %0, 0xc00" : "=r"(v)); v; })\nint x;\n') == ["NOW"]
    assert banned('static int x = __asm__("rdcycle");\n') == ["file"]


def c6(text):
    path = REPO / "tests" / "hot_test_unit.c"  # not on disk: the text stands for it
    return [pair for _, pair, _, _ in c6_findings(path, {path: text}, {})]


def hot_run(category_tag, calls="plain(count)"):
    return (f"static int plain(int count) {{ return count; }}\n{category_tag}\nstatic int run(int count)\n{{\n return {calls};\n}}\n")


def test_hot_function_may_call_inline_and_hot_callees():
    text = ("static ALWAYS_INLINE int step(int count) { return count + 1; }\n"
            "static inline __attribute__((always_inline)) int more(int count) { return count; }\n"
            "static __attribute__((noinline, always_inline)) int most(int count) { return count; }\n"
            "ESP_SDR_CODE(SAMPLE, side) static int side(int count) { return count; }\n"
            "ESP_SDR_HOT(PACED_CHUNK, other) static int other(int count) { return count; }\n"
            "ESP_SDR_CODE(EVENT, rare) static int rare(int count) { return count; }\n"
            "ESP_SDR_CODE(PACED_SAMPLE, run)\nstatic int run(int count)\n{\n"
            " return step(count) + more(count) + most(count) + side(count) + other(count) + rare(count);\n}\n")
    assert c6(text) == []


def test_every_hot_category_makes_a_function_hot_and_the_others_do_not():
    for category in ("PACED_SAMPLE", "PACED_CHUNK", "PACED_EVENT", "SAMPLE", "CHUNK", "EVENT"):
        for tag in (f"ESP_SDR_CODE({category}, run)", f"ESP_SDR_HOT({category}, run)", f"ESP_SDR_HOT_WITH({category}, run, hot)"):
            assert c6(hot_run(tag)) == ["run>plain"], tag
    for category in ("COLD", "NOCACHE"):
        for tag in (f"ESP_SDR_CODE({category}, run)", f"ESP_SDR_HOT_WITH({category}, run, hot)"):
            assert c6(hot_run(tag)) == [], tag
    assert c6(hot_run("")) == []


def test_a_hot_word_in_a_name_is_not_a_hot_category():
    assert c6(hot_run("MY_HOT(COLD, run)")) == []
    assert c6(hot_run("ESP_SDR_CODE(COLD, run) __attribute__((hot))")) == []
    cold_callee = "ESP_SDR_CODE(COLD, plain)\nstatic int plain(int count) { return count; }\n"
    assert c6(cold_callee + hot_run("ESP_SDR_CODE(SAMPLE, run)").split("\n", 1)[1]) == ["run>plain"]


def test_file_wrappers_name_their_category_by_argument_or_in_their_body():
    wrappers = ("#define OFDM_HOT(cat, fn) ESP_SDR_CODE(cat, fn) __attribute__((noinline))\n"
                "#define LORA_HOT(fn) ESP_SDR_HOT_WITH(PACED_SAMPLE, fn, noinline, noclone)\n"
                "#define SLOW_HOT(fn) ESP_SDR_CODE(COLD, fn)\n")
    assert c6(wrappers + hot_run("OFDM_HOT(EVENT, run)")) == ["run>plain"]
    assert c6(wrappers + hot_run("OFDM_HOT(COLD, run)")) == []
    assert c6(wrappers + hot_run("LORA_HOT(run)")) == ["run>plain"]
    assert c6(wrappers + hot_run("SLOW_HOT(run)")) == []
    callee = "OFDM_HOT(CHUNK, plain) static int plain(int count) { return count; }\n"
    assert c6(wrappers + callee + hot_run("LORA_HOT(run)").split("\n", 1)[1]) == []


def test_a_macro_that_stands_for_always_inline_counts():
    alias = "#define MY_INLINE static ALWAYS_INLINE\n#define LAZY_INLINE static inline\n"
    body = "int plain(int count) { return count; }\n" + hot_run("ESP_SDR_CODE(SAMPLE, run)").split("\n", 1)[1]
    assert c6(alias + "MY_INLINE " + body) == []
    assert c6(alias + "LAZY_INLINE " + body) == ["run>plain"]


def test_only_always_inline_by_name_or_attribute_is_inline_enough():
    for header in ("static inline", "static FUNC_NO_INLINE", "static RS_INLINE", "static __attribute__((noinline))",
                   "static inline __attribute__((hot))", "static always_inline_not"):
        text = f"{header} int plain(int count) {{ return count; }}\n" + hot_run("ESP_SDR_CODE(SAMPLE, run)").split("\n", 1)[1]
        assert c6(text) == ["run>plain"], header
    for header in ("static ALWAYS_INLINE", "static inline __attribute__((always_inline))",
                   "static __attribute__((__always_inline__)) inline", "static __attribute__((hot, always_inline))"):
        text = f"{header} int plain(int count) {{ return count; }}\n" + hot_run("ESP_SDR_CODE(SAMPLE, run)").split("\n", 1)[1]
        assert c6(text) == [], header


def test_other_calls_in_hot_functions_are_ignored():
    text = ("ESP_SDR_CODE(CHUNK, run) static void run(void)\n{\n memcpy(a, b, 4); K_SPINLOCK(&lock) { x = FIELD_GET(m, v); }\n"
            " if (ready()) { return; } while (check(1)) { } cb->fn(1); st.fn(2);\n}\n")
    assert c6(text) == []


def test_cold_functions_may_call_anything():
    text = ("static int plain(int count) { return count; }\n"
            "ESP_SDR_CODE(COLD, init) static int init(void)\n{\n return plain(1);\n}\n"
            "static int other(void)\n{\n return plain(2);\n}\n")
    assert c6(text) == []


def test_calls_through_macros_of_the_same_file_are_followed():
    text = ("static uint32_t now(void) { return 1; }\nstatic int plain(int count) { return count; }\n"
            "#define STAMP(v) uint32_t v = now()\n#define ADD(field, t0) (total.field += now() - (t0))\n"
            "#define TWICE(v) STAMP(v); ADD(x, v)\n#define LOOP(v) LOOP(v) plain(1)\n"
            "ESP_SDR_CODE(SAMPLE, run) static void run(void)\n{\n STAMP(t0);\n ADD(sum, t0);\n}\n"
            "ESP_SDR_CODE(SAMPLE, nested) static void nested(void)\n{\n TWICE(t1);\n}\n"
            "ESP_SDR_CODE(SAMPLE, loops) static void loops(void)\n{\n LOOP(t2);\n}\n")
    assert c6(text) == ["run>now", "nested>now", "loops>plain"]
    assert c6(text.replace("static uint32_t now(void)", "static ALWAYS_INLINE uint32_t now(void)")) == ["loops>plain"]


def test_macros_of_other_files_and_object_like_macros_are_not_followed(tmp_path):
    (tmp_path / "other.h").write_text("#define STAMP(v) uint32_t v = now()\nstatic uint32_t now(void) { return 1; }\n")
    source = tmp_path / "run.c"
    source.write_text('#include "other.h"\n#define OBJECT now()\n'
                      "ESP_SDR_CODE(SAMPLE, run) static void run(void)\n{\n STAMP(t0);\n x = OBJECT;\n}\n")
    assert c6_findings(source, {}, {}) == []


def test_each_arm_of_a_callee_is_judged():
    text = ("#ifdef A\nstatic ALWAYS_INLINE int step(int count) { return count; }\n#else\n"
            "static int step(int count) { return count; }\n#endif\n"
            "ESP_SDR_CODE(SAMPLE, run) static int run(int count)\n{\n return step(count);\n}\n")
    assert c6(text) == ["run>step"]


def test_recursion_is_ignored():
    assert c6("ESP_SDR_CODE(SAMPLE, run) static int run(int count)\n{\n return count ? run(count - 1) : 0;\n}\n") == []


def test_headers_of_the_same_directory_belong_to_the_unit(tmp_path):
    (tmp_path / "helper.h").write_text("static int plain(int count) { return count; }\n"
                                       "static ALWAYS_INLINE int step(int count) { return count; }\n"
                                       "#define HELP_HOT(fn) ESP_SDR_CODE(CHUNK, fn)\n"
                                       "HELP_HOT(hot_one) static int hot_one(void) { return 1; }\n")
    source = tmp_path / "run.c"
    source.write_text('#include "helper.h"\n#include "missing.h"\n#include <zephyr/kernel.h>\n'
                      "ESP_SDR_CODE(SAMPLE, run) static int run(int count)\n{\n return plain(count) + step(count) + hot_one();\n}\n")
    found = c6_findings(source, {}, {})
    assert [(pair, detail.split(" (")[0]) for _, pair, _, detail in found] == [("run>plain", "run calls plain")]
    assert "helper.h:1" in found[0][3]


def c7(text):
    return [(line, fn) for line, fn, _, _ in c7_findings(text, "x.c")]


def test_chip_selection_in_a_function_body_is_found():
    assert c7(wrap("#if defined(CONFIG_SOC_SERIES_ESP32S3)\n x();\n#endif")) == [(3, "work")]
    assert c7(wrap("#ifdef CONFIG_SOC_ESP32C6\n x();\n#elif CONFIG_SOC_ESP32P4\n y();\n#endif")) == [(3, "work"), (5, "work")]
    assert c7(wrap("#if IS_ENABLED(CONFIG_SOC_ESP32S3) && \\\n    A\n x();\n#endif")) == [(3, "work")]
    assert c7(wrap("if (IS_ENABLED(CONFIG_SOC_ESP32S3)) { x(); }")) == [(3, "work")]


def test_chip_selection_outside_functions_and_other_conditions_pass():
    assert c7("#ifdef CONFIG_SOC_ESP32S3\n#define A 1\n#endif\n" + wrap("x();")) == []
    assert c7(wrap("#if defined(CONFIG_ESP_SDR_HAS_X)\n x();\n#endif\n#ifdef CONFIG_SOC\n#endif")) == []
    assert c7(wrap("/* #if CONFIG_SOC_X */ x();\n// #ifdef CONFIG_SOC_Y")) == []
    assert c7(wrap("#else\n x();\n#endif /* CONFIG_SOC_X */")) == []


def test_chip_selection_in_either_arm_of_a_header_is_in_the_function():
    text = "#ifdef A\nstatic void f(int a)\n{\n#else\nstatic void f(void)\n{\n#endif\n#if CONFIG_SOC_X\n x();\n#endif\n}\n"
    assert c7(text) == [(8, "f")]


def test_allowlist_text_is_parsed_strictly():
    import pytest  # the tool mode (main) runs without it

    assert read_allowlist("# a comment\n\nC7\tlib/x.c\tfn\tdoes this\n") == {("C7", "lib/x.c", "fn"): "does this"}
    for bad in ("C7\tlib/x.c\tfn\n", "C7\tlib/x.c\tfn\t\n", "C7 lib/x.c fn reason\n"):
        with pytest.raises(ValueError):
            read_allowlist(bad)


def test_unallowed_findings_drop_the_allowed_ones():
    items = [("C7", "a.c", "f", 3, "x"), ("C7", "a.c", "g", 9, "y")]
    assert unallowed(items, {("C7", "a.c", "f"): "r"}) == ["a.c:9: g: C7: y"]
    assert unallowed(items, {("C7", "a.c", "*"): "r"}) == [message(item) for item in items]  # no wildcard
    assert unallowed(items, {("C6", "a.c", "f"): "r"}) == [message(item) for item in items]
    assert unallowed([("C6", "a.c", "f>g", 3, "x")], {("C6", "a.c", "f>g"): "r"}) == []


def main(argv):
    summary = "--summary" in argv
    paths = [a for a in argv if a != "--summary"]
    items = scan(paths or CONVERTED)
    allowed = load_allowlist()
    shown = [item for item in items if not is_allowed(item, allowed)]
    if summary:
        counts = {}
        for item in shown:
            counts[(item[1], item[0])] = counts.get((item[1], item[0]), 0) + 1
        for (path, rule), count in sorted(counts.items(), key=lambda entry: (-entry[1], entry[0])):
            print(f"{count:5d} {rule} {path}")
    else:
        print("\n".join(message(item) for item in shown))
    print(f"{len(shown)} findings ({len(items) - len(shown)} allowed)", file=sys.stderr)
    return 1 if shown else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
