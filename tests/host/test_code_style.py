# SPDX-License-Identifier: GPL-3.0-or-later
"""Code style of the converted C modules (doc/dev/code-style.md, rules C1 to C3): speaking names, at most
three nested control levels, at most 80 lines of function body. Only the paths in CONVERTED are checked.

Tool mode: python3 tests/host/test_code_style.py [--summary] <files or directories...> prints the violations
of any path, to measure a module before it is added to CONVERTED."""

import re
import sys
from pathlib import Path

try:
    from conftest import REPO
except ImportError:  # tool mode without pytest
    REPO = Path(__file__).resolve().parents[2]

# Repo-relative files or directory prefixes. Each module conversion adds its paths here.
CONVERTED = ["drivers/", "lib/app_common", "lib/boot_select", "lib/bluetooth_le", "lib/zigbee", "lib/lora", "lib/ieee802154", "lib/esdr", "lib/esp_sdr/src/esp_sdr.c", "lib/esp_sdr/src/esp_sdr_calstore.c", "lib/esp_sdr/src/esp_sdr_temp.c", "lib/esp_sdr/src/esp_sdr_lte.c", "lib/esp_sdr/src/esp_sdr_prof.c", "lib/esp_sdr/src/esp_sdr_rx.c", "lib/esp_sdr/src/esp_sdr_s31.c", "lib/esp_sdr/src/esp_sdr_gain_guard.c", "lib/esp_sdr/src/esp_sdr_hdx.c", "lib/esp_sdr/src/esp_sdr_replay.c", "lib/esp_sdr/src/esp_sdr_priv.h", "lib/esp_sdr/src/esp_sdr_trig.c", "lib/esp_sdr/src/esp_sdr_arb.c", "lib/esp_sdr/src/esp_sdr_arb_pred.h", "lib/esp_sdr/src/esp_sdr_mark.h", "lib/esp_sdr/src/esp_sdr_ring_geom.h", "lib/esp_sdr/src/esp_sdr_gapless_servo.h", "lib/esp_sdr/src/esp_sdr_sweep.h", "lib/esp_sdr/src/esdr_dma_ring.c", "lib/esp_sdr/src/esp_sdr_dma.c", "lib/esp_sdr/src/esp_sdr_chancap.c", "lib/esp_sdr/src/esp_sdr_chancap_dsp.h", "lib/esp_sdr/src/esp_sdr_diag.c", "lib/esp_sdr/src/esp_sdr_diag16.c", "lib/esp_sdr/src/esp_sdr_diag_dsp.h", "lib/esp_sdr/src/esp_sdr_gapless.c", "lib/esp_sdr/src/esp_sdr_gapless_sort.h", "lib/esp_sdr/src/esp_sdr_ring.c", "lib/esp_sdr/src/esp_sdr_ring_stage.c", "lib/esp_sdr/src/esp_sdr_dumpring.c", "lib/esp_sdr/src/esp_sdr_paced.c", "lib/esp_sdr/src/esp_sdr_paced_blk.c", "lib/esp_sdr/src/esp_sdr_paced_blk.h", "lib/esp_sdr/src/esp_sdr_tx.c", "lib/esp_sdr/src/esp_sdr_tx_dac.c", "lib/esp_sdr/src/txs/", "apps/c6_bootstrap", "apps/zstack", "apps/chancap", "apps/mch2022_coproc", "apps/lora", "apps/pcap", "apps/multiapp", "apps/link", "apps/vrt_49_2", "apps/osmosdr"]

SUFFIXES = (".c", ".h")
# i, j, k: plain index counters; i, q: I/Q sample values. id is an English word, sh is Zephyr's shell handler
# parameter, p1 to p3 are the parameters of a k_thread_entry_t, ap is the va_list idiom.
ALLOWED_SHORT_NAMES = {"i", "j", "k", "q", "id", "sh", "p1", "p2", "p3", "ap"}
MAX_NESTING = 3
MAX_BODY_LINES = 80

CONTROL = {"if", "for", "while", "switch"}
BASE_TYPES = (
    r"(?:int|char|short|long|float|double|bool|_Bool|void|unsigned|signed|va_list|size_t|ssize_t|\w+_t"
    r"|(?:struct|union|enum)\s+\w+)"
)
MODIFIERS = r"(?:(?:const|volatile|static|register|unsigned|signed|long|short|ALWAYS_INLINE)\s+)*"
DECL = re.compile(r"^" + MODIFIERS + BASE_TYPES + r"\b(?P<rest>[\s*].*)$", re.S)
IDENT = re.compile(r"[A-Za-z_]\w*")
TOKEN = re.compile(r"[A-Za-z_]\w*|\d\w*|\S")


def blank(text):
    return re.sub(r"[^\n]", " ", text)


def strip_source(text):
    """The text with comments, string and character literals blanked, preprocessor lines removed and only the
    first arm of each #if group kept (#if 0 bodies are blanked). Line numbers and offsets stay the same."""
    out = []
    pos = 0
    size = len(text)
    while pos < size:
        ch = text[pos]
        two = text[pos:pos + 2]
        if two == "//":
            end = pos
            while end < size and (text[end] != "\n" or text[end - 1] == "\\"):
                end += 1
            out.append(blank(text[pos:end]))
            pos = end
        elif two == "/*":
            end = text.find("*/", pos + 2)
            end = size if end < 0 else end + 2
            out.append(blank(text[pos:end]))
            pos = end
        elif ch in "\"'":
            end = pos + 1
            while end < size and text[end] != ch and text[end] != "\n":
                end += 2 if text[end] == "\\" else 1
            end = min(end, size)
            if end < size and text[end] == ch:
                out.append(ch + blank(text[pos + 1:end]) + ch)
                end += 1
            else:  # unterminated: blank the rest of the line, keep its newline
                out.append(blank(text[pos:end]))
            pos = end
        else:
            out.append(ch)
            pos += 1
    return drop_preprocessor("".join(out))


def drop_preprocessor(code):
    """Blank directive lines (with their continuations) and the arms of #if groups after the first live one."""
    lines = code.split("\n")
    frames = []  # [parent live, an arm was taken]
    live = True
    n = 0
    while n < len(lines):
        line = lines[n]
        if not line.lstrip().startswith("#"):
            if not live:
                lines[n] = blank(line)
            n += 1
            continue
        directive = line
        last = n
        while lines[last].rstrip().endswith("\\") and last + 1 < len(lines):
            last += 1
            directive += " " + lines[last]
        match = re.match(r"\s*#\s*(\w+)\s*(.*)", directive)
        word, cond = (match.group(1), match.group(2).strip()) if match else ("", "")
        dead = re.fullmatch(r"\(?\s*0\s*\)?", cond) is not None
        if word in ("if", "ifdef", "ifndef"):
            frames.append([live, live and not dead])
            live = live and not dead
        elif word in ("elif", "else") and frames:
            parent, taken = frames[-1]
            arm_live = parent and not taken and not (word == "elif" and dead)
            frames[-1][1] = taken or arm_live
            live = arm_live
        elif word == "endif" and frames:
            live = frames.pop()[0]
        for at in range(n, last + 1):
            lines[at] = blank(lines[at])
        n = last + 1
    return "\n".join(lines)


def matching(code, pos, opening, closing):
    """Offset of the bracket that closes the one at pos, or len(code) when unbalanced."""
    depth = 0
    for at in range(pos, len(code)):
        if code[at] == opening:
            depth += 1
        elif code[at] == closing:
            depth -= 1
            if depth == 0:
                return at
    return len(code)


def top_level_groups(header):
    """(name, open offset, close offset) of every parenthesised group at depth 0 of a declaration header,
    and whether a top-level '=' occurs."""
    groups = []
    equals = False
    depth = 0
    start = 0
    for at, ch in enumerate(header):
        if ch in "([{":
            if depth == 0 and ch == "(":
                start = at
            depth += 1
        elif ch in ")]}":
            depth -= 1
            if depth == 0 and ch == ")":
                name = IDENT.findall(header[:start])
                groups.append((name[-1] if name else "", start, at))
        elif ch == "=" and depth == 0 and header[at - 1:at + 2] not in ("==", "!=", "<=", ">="):
            equals = True
    return groups, equals


def function_name(header):
    """The defined function's name for the text before a '{' at file scope, or None."""
    if re.match(r"^\s*(typedef\s+)?(struct|union|enum)\b[^()=]*$", header):
        return None
    if re.search(r"\b(struct|union|enum)\b\s*\w*\s*$", header):  # after a macro call without ';'
        return None
    groups, equals = top_level_groups(header)
    if equals:
        return None
    for name, _, _ in reversed(groups):
        if name and not name.startswith("__") and name not in CONTROL:
            return name
    return None


def functions(code):
    """Yield (name, name offset, body open offset, body close offset) of every function definition."""
    pos = 0
    depth = 0
    statement = 0
    while pos < len(code):
        ch = code[pos]
        if ch == ";":
            statement = pos + 1
        elif ch == "{":
            header = code[statement:pos]
            if re.match(r"^\s*extern\s*\"\s*\"\s*$", header):
                statement = pos + 1
                pos += 1
                continue
            end = matching(code, pos, "{", "}")
            name = function_name(header)
            if name:
                found = [m.start() for m in re.finditer(r"\b" + re.escape(name) + r"\s*\(", header)]
                yield name, statement + found[-1] if found else statement, pos, end
            pos = end
            statement = end + 1
        pos += 1


class Nesting:
    """Deepest control nesting of a function body, by a small statement parser over its tokens."""

    def __init__(self, code):
        self.tokens = [(m.group(0), m.start()) for m in TOKEN.finditer(code)]
        self.code = code
        self.deepest = 0
        self.deepest_at = 0

    def word(self, at):
        return self.tokens[at][0] if at < len(self.tokens) else ""

    def skip_group(self, at, opening, closing):
        depth = 0
        while at < len(self.tokens):
            token = self.tokens[at][0]
            depth += token == opening
            depth -= token == closing
            at += 1
            if depth == 0:
                break
        return at

    def enter(self, at, level):
        if level > self.deepest:
            self.deepest = level
            self.deepest_at = self.tokens[min(at, len(self.tokens) - 1)][1]

    def simple(self, at):
        """End of a simple statement: a ';' at depth 0, a balanced {} after ')', the end of a statement macro
        call without ';', or the '}' that closes the enclosing block (not consumed)."""
        depth = 0
        first = self.word(at)
        macro_call = re.match(r"^[A-Z][A-Z0-9_]*$", first) is not None and self.word(at + 1) == "("
        brace_after_paren = False
        while at < len(self.tokens):
            token = self.word(at)
            if token in ("(", "[", "{"):
                if token == "{" and depth == 0:
                    brace_after_paren = self.word(at - 1) == ")"
                depth += 1
            elif token in (")", "]", "}"):
                if depth == 0:
                    if token == "}":
                        return at
                else:
                    depth -= 1
                    if depth == 0 and token == "}" and brace_after_paren:
                        return at + 1
                    if depth == 0 and token == ")" and macro_call:
                        macro_call = False
                        if self.word(at + 1) not in ";+-*/%<>=&|^?.[,!" and self.word(at + 1) != "":
                            return at + 1
            elif token == ";" and depth == 0:
                return at + 1
            at += 1
        return at

    def block(self, at, level):
        while at < len(self.tokens) and self.word(at) != "}":
            token = self.word(at)
            if token in ("case", "default"):
                while at < len(self.tokens) and self.word(at) != ":":
                    at += 1
                at += 1
                continue
            at = self.statement(at, level)
        return at + 1

    def statement(self, at, level):
        token = self.word(at)
        if token == "{":
            return self.block(at + 1, level)
        if IDENT.fullmatch(token) and self.word(at + 1) == ":" and token not in ("case", "default"):
            return self.statement(at + 2, level)  # a label
        if token in CONTROL:
            self.enter(at, level + 1)
            at = self.skip_group(at + 1, "(", ")")
            at = self.statement(at, level + 1)
            if token == "if" and self.word(at) == "else":
                at += 1
                # an else-if chain stays on the level of its first if
                at = self.statement(at, level if self.word(at) == "if" else level + 1)
            return at
        if token == "do":
            self.enter(at, level + 1)
            at = self.statement(at + 1, level + 1)
            return self.skip_group(at + 1, "(", ")") + 1
        if token == "else":
            self.enter(at, level + 1)
            return self.statement(at + 1, level + 1)
        if re.match(r"^[A-Z][A-Z0-9_]*$", token) and self.word(at + 1) == "(":
            after = self.skip_group(at + 1, "(", ")")
            if self.word(after) == "{":
                # a scope macro such as K_SPINLOCK(&lock) { } is a loop
                self.enter(at, level + 1)
                return self.statement(after, level + 1)
        return self.simple(at)


def nesting(body):
    parser = Nesting(body)
    parser.block(0, 0)
    return parser.deepest, parser.deepest_at


def split_top_level(text, separator=","):
    parts = []
    depth = 0
    last = 0
    for at, ch in enumerate(text):
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == separator and depth == 0:
            parts.append((last, text[last:at]))
            last = at + 1
    parts.append((last, text[last:]))
    return parts


def declarator_name(declarator):
    """The declared name of 'x', '*x', 'x[4]' or 'x = 1', or None for function pointers and the like."""
    declarator = declarator.split("=")[0]
    if "(" in declarator:
        return None
    declarator = re.sub(r"\[.*?\]", "", declarator)
    names = IDENT.findall(declarator)
    return names[-1] if names else None


def declared_names(piece):
    """Names declared by one statement piece (text between ; { }), as (name, offset in piece)."""
    loop = re.match(r"^\s*for\s*\(\s*(.*)$", piece, re.S)
    text = loop.group(1) if loop else piece
    base = piece.find(text) if loop else 0
    lead = len(text) - len(text.lstrip())
    match = DECL.match(text.lstrip())
    if not match:
        return
    rest = match.group("rest")
    rest_at = base + lead + match.start("rest")
    for start, declarator in split_top_level(rest):
        name = declarator_name(declarator)
        if name and not re.match(r"^(const|volatile|unsigned|signed|long|short|int|char)$", name):
            yield name, rest_at + start + declarator.find(name)


def parameter_names(params):
    for _, param in split_top_level(params):
        if "(" in param:
            continue
        words = IDENT.findall(re.sub(r"\[.*?\]", "", param))
        while words and words[-1].startswith("__"):  # __unused and the like
            words.pop()
        if len(words) < 2 or words[-2] in ("struct", "union", "enum"):
            continue
        yield words[-1]


def line_of(code, offset):
    return code.count("\n", 0, offset) + 1


def check_text(text, path="<text>"):
    """Violations of C1 to C3 in the C source text, as 'path:line: function: rule: detail' strings."""
    code = strip_source(text)
    found = []
    for name, name_at, open_at, close_at in functions(code):
        line = line_of(code, name_at)
        header = code[name_at:open_at]
        params = header[header.find("(") + 1:header.rfind(")")] if "(" in header else ""
        for param in parameter_names(params):
            if len(param) <= 2 and param not in ALLOWED_SHORT_NAMES:
                found.append((line, name, "C1", f"parameter '{param}' is too short"))
        body = code[open_at + 1:close_at]
        length = line_of(code, close_at) - line_of(code, open_at) - 1
        if length > MAX_BODY_LINES:
            found.append((line, name, "C3", f"body has {length} lines, at most {MAX_BODY_LINES}"))
        depth, at = nesting(body)
        if depth > MAX_NESTING:
            found.append((line_of(code, open_at + 1 + at), name, "C2",
                          f"control nesting is {depth} levels, at most {MAX_NESTING}"))
        offset = 0
        for piece in re.split(r"([;{}])", body):
            for local, local_at in declared_names(piece):
                if len(local) <= 2 and local not in ALLOWED_SHORT_NAMES:
                    found.append((line_of(code, open_at + 1 + offset + local_at), name, "C1",
                                  f"variable '{local}' is too short"))
            offset += len(piece)
    return [f"{path}:{line}: {fn}: {rule}: {detail}" for line, fn, rule, detail in sorted(found)]


def files_under(entry):
    path = REPO / entry if not Path(entry).is_absolute() else Path(entry)
    if path.is_dir():
        return sorted(p for p in path.rglob("*") if p.suffix in SUFFIXES and p.is_file()
                      and "/build" not in p.as_posix())
    return [path] if path.is_file() else []


def check_paths(entries):
    found = []
    for entry in entries:
        for path in files_under(entry):
            try:
                rel = path.relative_to(REPO).as_posix()
            except ValueError:
                rel = path.as_posix()
            found += check_text(path.read_text(errors="replace"), rel)
    return found


def test_converted_modules_follow_the_style():
    found = check_paths(CONVERTED)
    assert not found, "code style violations (doc/dev/code-style.md):\n" + "\n".join(found)


# Scanner tests: small C snippets, one per rule.

def wrap(body, params="void"):
    return f"static void work({params})\n{{\n{body}\n}}\n"


def rules(text):
    return [v.split(": ")[2] for v in check_text(text)]


def test_nesting_of_three_passes():
    assert rules(wrap("if (a) { for (;;) { while (b) { x(); } } }")) == []


def test_nesting_of_four_fails():
    assert rules(wrap("if (a) { for (;;) { while (b) { if (c) { x(); } } } }")) == ["C2"]


def test_else_if_chain_adds_no_level():
    chain = "if (a) { x(); } else if (b) { y(); } else if (c) { z(); } else { w(); }"
    assert rules(wrap("for (;;) { while (d) { " + chain + " } }")) == []


def test_switch_case_adds_no_level():
    body = "switch (a) { case 1: if (b) { x(); } break; default: break; }"
    assert rules(wrap("if (c) { for (;;) { " + body + " } }")) == ["C2"]
    assert rules(wrap("if (c) { " + body + " }")) == []


def test_braceless_statements_count():
    assert rules(wrap("if (a) for (;;) while (b) x();")) == []
    assert rules(wrap("if (a) for (;;) while (b) if (c) x();")) == ["C2"]


def test_do_while_counts_one_level():
    assert rules(wrap("do { if (a) { for (;;) { x(); } } } while (b);")) == []
    assert rules(wrap("do { if (a) { for (;;) { while (c) x(); } } } while (b);")) == ["C2"]


def test_macro_wrapped_definition_is_found():
    text = "ESP_SDR_CODE(SAMPLE, fill) static ALWAYS_INLINE void fill(int count)\n{\n int n;\n}\n"
    violations = check_text(text)
    assert len(violations) == 1 and ": fill: C1:" in violations[0]


def test_braces_in_strings_and_comments_are_ignored():
    body = 'puts("{ { {"); /* } } } */ // }\n if (a) { x(); }'
    assert rules(wrap(body)) == []


def test_preprocessor_lines_are_skipped():
    assert rules("#define BAD(a) { int n; }\n" + wrap("x();")) == []


def test_body_length_limit():
    assert rules(wrap("\n".join(["x();"] * 80))) == []
    assert rules(wrap("\n".join(["x();"] * 81))) == ["C3"]


def test_short_names_fail():
    assert rules(wrap("int n;")) == ["C1"]
    assert rules(wrap("uint32_t t0 = 1;")) == ["C1"]
    assert rules(wrap("int count, n = 0, *p;")) == ["C1", "C1"]
    assert rules(wrap("x();", "int n")) == ["C1"]


def test_allowed_short_names_pass():
    assert rules(wrap("for (int i = 0; i < 4; i++) { x(); }")) == []
    assert rules(wrap("int16_t i, q;\nsize_t j, k;")) == []
    assert rules(wrap("for (int x = 0; x < 4; x++) { y(); }")) == ["C1"]


def test_speaking_names_pass():
    assert rules(wrap("uint32_t start_cycles = 0, *buffer;", "const struct ring *ring, size_t length_bytes")) == []


def test_data_tables_are_not_functions():
    assert rules("static const struct pair table[] = { { 1, 2 }, { 3, 4 } };\nstruct s { int n; };\n") == []


def test_struct_returning_function_is_found():
    assert rules("struct ring *ring_make(void)\n{\n int n;\n return 0;\n}\n") == ["C1"]


def test_bare_unsigned_and_va_list_are_types():
    assert rules(wrap("unsigned n;")) == ["C1"]
    assert rules(wrap("signed n;\nva_list v;")) == ["C1", "C1"]
    assert rules(wrap("for (unsigned n = 0; n < 4; n++) { x(); }")) == ["C1"]
    assert rules(wrap("unsigned count;")) == []


def test_other_allowed_short_names():
    assert rules(wrap("va_list ap;\nint id, sh;", "void *p1, void *p2, void *p3")) == []
    assert rules(wrap("int rc;")) == ["C1"]


def test_statement_macro_without_semicolon_ends_itself():
    body = "if (a) { IF_ENABLED(CONFIG_X, (x();)) for (;;) { while (b) { if (c) { y(); } } } }"
    assert rules(wrap(body)) == ["C2"]
    assert rules(wrap("if (a) { for (;;) { IF_ENABLED(CONFIG_X, (x();)) } }\nif (b) { y(); }")) == []
    assert rules(wrap("COND_CODE_1(CONFIG_X, (x();), (y();))\nif (a) { for (;;) { while (b) { z(); } } }")) == []


def test_labels_are_followed_by_their_statement():
    assert rules(wrap("if (a) { for (;;) { while (b) { out: x(); } } }")) == []
    assert rules(wrap("if (a) { for (;;) { while (b) { out: if (c) { x(); } } } }")) == ["C2"]
    assert rules(wrap("x = a ? b : c;\nif (a) { y(); }")) == []


def test_unterminated_quote_keeps_line_numbers():
    code = "static void a(void)\n{\n char c = 'x;\n}\nstatic void b(void)\n{\n int n;\n}\n"
    assert [v.split(": ")[0] for v in check_text(code)] == ["<text>:3", "<text>:7"]
    assert strip_source(code).count("\n") == code.count("\n")


def test_continuations_keep_line_numbers():
    code = 'static void a(void)\n{\n puts("one \\\n two");\n // note \\\n int m;\n int n;\n}\n'
    assert strip_source(code).count("\n") == code.count("\n")
    assert [v.split(": ")[0] for v in check_text(code)] == ["<text>:7"]


def test_if_zero_and_else_arms():
    assert rules("#if 0\nstatic void dead(void) { int n;\n#endif\n" + wrap("x();")) == []
    arms = "#ifdef A\nstatic void f(void) {\n#else\nstatic void f(int n) {\n#endif\n x();\n}\n"
    assert rules(arms) == []
    arms = "#ifdef A\nstatic void f(int n) {\n#else\nstatic void f(void) {\n#endif\n x();\n}\n"
    assert rules(arms) == ["C1"]
    assert rules("#if 0\n#else\nstatic void f(int n) { }\n#endif\n") == ["C1"]


def test_struct_after_macro_call_without_semicolon():
    text = "ESP_SDR_THING(x)\nstruct holder {\n int n;\n};\n" + wrap("x();")
    assert rules(text) == []


def test_scope_macro_counts_one_level():
    assert rules(wrap("if (a) { for (;;) { K_SPINLOCK(&lock) { x(); } } }")) == []
    assert rules(wrap("if (a) { for (;;) { K_SPINLOCK(&lock) { if (b) { x(); } } } }")) == ["C2"]


def test_braced_plain_else_adds_no_level():
    assert rules(wrap("if (a) { if (b) { for (;;) { x(); } } else { y(); } } else { z(); }")) == []
    assert rules(wrap("if (a) { if (b) { for (;;) { x(); } } else { for (;;) { while (c) { y(); } } } }")) == ["C2"]


def test_quote_characters_in_literals():
    body = "char open = '{'; char quote = '\\''; puts(\"\\\"{\"); if (a) { x(); }"
    assert rules(wrap(body)) == []


def test_multiline_define_with_continuations():
    text = "#define MACRO(a) \\\n do { \\\n int n; \\\n } while (0)\n" + wrap("x();")
    assert rules(text) == []


def test_extern_c_block_in_header():
    text = "#ifdef __cplusplus\nextern \"C\" {\n#endif\n" + wrap("int n;") + "#ifdef __cplusplus\n}\n#endif\n"
    assert rules(text) == ["C1"]


def test_function_pointer_and_unused_parameters():
    assert rules(wrap("x();", "void (*callback)(int n), int count __unused")) == []
    assert rules(wrap("x();", "void (*callback)(int n), int n __unused")) == ["C1"]


def main(argv):
    summary = "--summary" in argv
    paths = [a for a in argv if a != "--summary"]
    found = check_paths(paths or CONVERTED)
    counts = {}
    for violation in found:
        counts[violation.split(":")[0]] = counts.get(violation.split(":")[0], 0) + 1
    if summary:
        for path, count in sorted(counts.items(), key=lambda item: (-item[1], item[0])):
            print(f"{count:5d} {path}")
    else:
        print("\n".join(found))
    print(f"{len(found)} violations in {len(counts)} files", file=sys.stderr)
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
