# SPDX-License-Identifier: GPL-3.0-or-later
"""A refactor of the converted modules keeps every string literal and every #include (doc/dev/code-style.md).

The files of a module (apps/<name>, lib/<name>, drivers/<name>, include/) that changed against a base are
compared as sets: the string literals of the old text and of the new text, comments stripped first, and the #include
lines. A moved literal passes; one added, dropped or edited fails, so a log line or a Kconfig, device tree or shell
name cannot change under a rename. Added includes of <esp_sdr/util/...> are allowed, every other include change
fails. Exceptions are listed with a reason in tests/host/data/refactor_literals_allow.tsv.

Base: $CODE_STYLE_BASE, else `git merge-base HEAD main`, else origin/main. A $CODE_STYLE_BASE that names no commit
fails the test. Without the variable the test skips when there is no base, or when HEAD is the base and nothing
differs (on main itself, in a shallow clone such as CI's fetch-depth 1).
Only modules that have a path in test_code_style.CONVERTED, and include/, are compared.

An allowlist entry names the base it was written against (a commit or its first characters, the first column). It
counts only when the run's base is that commit: against another base it is ignored, neither an exception nor stale,
because another base shows other differences.

Tool mode: python3 tests/host/test_refactor_literals.py [base] prints the differences."""

import os
import re
import subprocess
import sys

from csource import lex, strip_comments
from test_code_style import CONVERTED, REPO, SUFFIXES

ALLOW_FILE = REPO / "tests/host/data/refactor_literals_allow.tsv"
MODULE_ROOTS = ("apps", "lib", "drivers")
ALLOWED_NEW_INCLUDE = re.compile(r"#include <esp_sdr/util/[\w/]+\.h>")
INCLUDE = re.compile(r"^[ \t]*#[ \t]*include[ \t]*(<[^>\n]*>|\"[^\"\n]*\")", re.M)


def string_literals(text):
    """The set of the string literals of C text (with their quotes), comments and #include lines left out."""
    code = INCLUDE.sub("", strip_comments(text))
    return {code[start:end] for kind, start, end in lex(code) if kind == "string"}


def includes(text):
    """The set of the #include lines of C text, normalised to '#include <x>' or '#include "x"'."""
    return {"#include " + name for name in INCLUDE.findall(strip_comments(text))}


def module_of(path):
    parts = path.split("/")
    if parts[0] in MODULE_ROOTS and len(parts) > 2:
        return "/".join(parts[:2])
    return "include" if parts[0] == "include" else None


def is_converted(module):
    return module == "include" or any(entry.rstrip("/").startswith(module) or module.startswith(entry.rstrip("/"))
                                      for entry in CONVERTED)


def differences(old_texts, new_texts):
    """[(kind, text, side)] of the modules' texts: kind 'string' or 'include', side '+' or '-'."""
    old_strings, new_strings, old_includes, new_includes = set(), set(), set(), set()
    for text in old_texts:
        old_strings |= string_literals(text)
        old_includes |= includes(text)
    for text in new_texts:
        new_strings |= string_literals(text)
        new_includes |= includes(text)
    found = [("string", item, "-") for item in sorted(old_strings - new_strings)]
    found += [("string", item, "+") for item in sorted(new_strings - old_strings)]
    found += [("include", item, "-") for item in sorted(old_includes - new_includes)]
    found += [("include", item, "+") for item in sorted(new_includes - old_includes) if not ALLOWED_NEW_INCLUDE.fullmatch(item)]
    return found


def read_allowlist(text):
    """{(base, module, text): reason}; columns tab separated: base, module, the literal or include line, reason."""
    allowed = {}
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        columns = line.split("\t")
        if len(columns) != 4 or not all(column.strip() for column in columns):
            raise ValueError(f"allowlist line {number}: want base, module, literal and reason, tab separated")
        base, module, literal, reason = (column.strip() for column in columns)
        if not re.fullmatch(r"[0-9a-f]{7,40}", base):
            raise ValueError(f"allowlist line {number}: the base is a commit hash of 7 to 40 hex digits")
        allowed[(base, module, literal)] = reason
    return allowed


def entries_for(allowed, base):
    """{(module, text): reason} of the entries written against base; the others are ignored."""
    return {(module, literal): reason for (entry_base, module, literal), reason in allowed.items()
            if base.startswith(entry_base)}


def load_allowlist():
    return read_allowlist(ALLOW_FILE.read_text()) if ALLOW_FILE.exists() else {}


def git(*args):
    result = subprocess.run(["git", *args], cwd=REPO, capture_output=True, text=True)
    return result.stdout if result.returncode == 0 else None


def find_base(override=None):
    """The commit to compare with, or None."""
    candidates = [override or os.environ.get("CODE_STYLE_BASE")]  # a given base is never replaced by another
    if not candidates[0]:
        merge_base = git("merge-base", "HEAD", "main")
        candidates = [merge_base.strip() if merge_base else None, "origin/main"]
    for candidate in candidates:
        if candidate and git("rev-parse", "--verify", "--quiet", candidate + "^{commit}"):
            return git("rev-parse", candidate + "^{commit}").strip()
    return None


def changed_files(base):
    """Paths of .c and .h files that differ from base in the working tree, new files included."""
    names = (git("diff", "--name-only", "--no-renames", base, "--") or "").split()
    names += (git("ls-files", "--others", "--exclude-standard") or "").split()
    return sorted({name for name in names if name.endswith(SUFFIXES)})


def old_text(base, path):
    return git("show", f"{base}:{path}") or ""


def new_text(path):
    file = REPO / path
    return file.read_text(errors="replace") if file.is_file() else ""


def module_differences(base):
    """{module: [(kind, text, side)]} of the converted modules whose files changed against base."""
    modules = {}
    for path in changed_files(base):
        module = module_of(path)
        if module and is_converted(module):
            modules.setdefault(module, []).append(path)
    return {module: found for module, paths in sorted(modules.items())
            if (found := differences([old_text(base, p) for p in paths], [new_text(p) for p in paths]))}


def unallowed(found, allowed):
    return {module: [d for d in items if (module, d[1]) not in allowed] for module, items in found.items()
            if any((module, d[1]) not in allowed for d in items)}


def describe(found):
    return [f"{module}: {kind} {side} {text}" for module, items in found.items() for kind, text, side in items]


def comparison():
    """(base, "") to compare with, or (None, why not); a $CODE_STYLE_BASE that names no commit raises."""
    base = find_base()
    if base is None and os.environ.get("CODE_STYLE_BASE"):
        raise AssertionError(f"CODE_STYLE_BASE={os.environ['CODE_STYLE_BASE']} names no commit in this repository")
    if base is None:
        return None, "no base to compare with: set CODE_STYLE_BASE, or have a main or origin/main branch"
    if git("rev-parse", "HEAD").strip() == base and not changed_files(base):
        return None, "HEAD is the base and nothing changed: nothing to compare (a shallow clone has no history either)"
    return base, ""


def test_refactor_keeps_string_literals_and_includes():
    import pytest

    base, reason = comparison()
    if base is None:
        pytest.skip(reason)
    found = unallowed(module_differences(base), entries_for(load_allowlist(), base))
    assert not found, ("string literals or includes changed against " + base[:12]
                       + " (tests/host/data/refactor_literals_allow.tsv takes a reasoned exception):\n"
                       + "\n".join(describe(found)))


def test_allowlist_entries_are_in_use():
    import pytest

    allowed = load_allowlist()
    if not allowed:
        return
    base, reason = comparison()
    if base is None:
        pytest.skip(reason)
    used = {(module, d[1]) for module, items in module_differences(base).items() for d in items}
    stale = sorted(set(entries_for(allowed, base)) - used)
    assert not stale, "allowlist entries that match no difference, delete them:\n" + "\n".join("\t".join(e) for e in stale)


def test_allowlist_entries_have_reasons():
    for (base, module, literal), reason in load_allowlist().items():
        assert module_of(module + "/x/y") == module or module == "include", module
        assert len(reason) > 20, f"{module} {literal}: say why"


# Self-tests on inline C snippets.

def diff(old, new):
    return differences([old], [new])


def test_comments_and_includes_do_not_count_as_literals():
    assert string_literals('/* "no" */ // "nor"\n#include "a.h"\nint x = f("yes");\n') == {'"yes"'}
    assert string_literals('char c = \'"\'; const char *s = "a \\" b";') == {'"a \\" b"'}


def test_a_renamed_variable_keeps_the_literals():
    old = 'void f(int a) { log("x %d", a); }\n'
    assert diff(old, 'void f(int value) { log("x %d", value); }\n') == []


def test_a_changed_added_or_dropped_literal_fails():
    old = 'void f(void) { log("x %d"); log("y"); }\n'
    assert diff(old, 'void f(void) { log("x %u"); log("y"); }\n') == [("string", '"x %d"', "-"), ("string", '"x %u"', "+")]
    assert diff(old, 'void f(void) { log("y"); }\n') == [("string", '"x %d"', "-")]
    assert diff(old, 'void f(void) { log("x %d"); log("y"); log("z"); }\n') == [("string", '"z"', "+")]


def test_a_literal_moved_inside_the_module_or_repeated_passes():
    assert differences(['a("x");\n', 'b("y");\n'], ['a("x"); b("y");\n', '\n']) == []
    assert diff('a("x"); b("x");\n', 'a("x");\n') == []


def test_a_literal_moved_out_of_a_comment_or_into_one_is_seen():
    assert diff('a(1); /* "x" */\n', 'a("x");\n') == [("string", '"x"', "+")]
    assert diff('a("x");\n', 'a(1); // "x"\n') == [("string", '"x"', "-")]


def test_util_includes_may_be_added_but_not_dropped():
    old = '#include <zephyr/kernel.h>\n'
    assert diff(old, old + '#include <esp_sdr/util/cycles.h>\n') == []
    assert diff(old + '#include <esp_sdr/util/cycles.h>\n', old) == [("include", "#include <esp_sdr/util/cycles.h>", "-")]


def test_any_other_include_change_fails():
    old = '#include <zephyr/kernel.h>\n#include "a.h"\n'
    assert diff(old, old + '#include <esp_sdr/esp_sdr.h>\n') == [("include", "#include <esp_sdr/esp_sdr.h>", "+")]
    assert diff(old, '#include <zephyr/kernel.h>\n') == [("include", '#include "a.h"', "-")]
    assert diff(old, '#include <zephyr/kernel.h>\n#  include  "a.h"\n') == []
    assert diff(old, old.replace("a.h", "b.h")) == [("include", '#include "a.h"', "-"), ("include", '#include "b.h"', "+")]


def test_modules_are_found_by_path():
    assert module_of("apps/link/src/ofdm.c") == "apps/link"
    assert module_of("lib/esp_sdr/src/x/y.c") == "lib/esp_sdr"
    assert module_of("include/esp_sdr/util/cycles.h") == "include"
    assert module_of("tests/host/x.c") is None and module_of("apps/x.c") is None
    assert is_converted("apps/link") and is_converted("lib/esp_sdr") and is_converted("drivers/foo")
    assert is_converted("apps/ubertooth") and is_converted("apps/micropython")
    assert not is_converted("apps/not_converted")


def test_allowlist_text_is_parsed_strictly():
    import pytest

    assert read_allowlist("# c\n\n994da862\tapps/link\t\"x\"\tthe text moved to the shell\n") == {
        ("994da862", "apps/link", '"x"'): "the text moved to the shell"}
    for bad in ("994da862\tapps/link\t\"x\"\n", "994da862\tapps/link\t\"x\"\t\n", "994da862 apps/link \"x\" reason\n",
                "apps/link\t\"x\"\treason\t\n", "main\tapps/link\t\"x\"\treason\n"):
        with pytest.raises(ValueError):
            read_allowlist(bad)


def test_entries_count_only_against_the_base_they_were_written_for():
    allowed = {("994da862", "apps/link", '"x"'): "r", ("268a2e7", "apps/link", '"y"'): "r"}
    assert entries_for(allowed, "994da862" + "0" * 32) == {("apps/link", '"x"'): "r"}
    assert entries_for(allowed, "268a2e7" + "1" * 33) == {("apps/link", '"y"'): "r"}
    assert entries_for(allowed, "abcdef0" + "0" * 33) == {}


def test_a_code_style_base_that_names_no_commit_fails_instead_of_skipping(monkeypatch):
    import pytest

    monkeypatch.setenv("CODE_STYLE_BASE", "no-such-commit-anywhere")
    with pytest.raises(AssertionError, match="names no commit"):
        comparison()
    monkeypatch.delenv("CODE_STYLE_BASE")


def test_allowed_differences_are_dropped():
    found = {"apps/link": [("string", '"x"', "-"), ("string", '"y"', "+")]}
    assert unallowed(found, {("apps/link", '"x"'): "r"}) == {"apps/link": [("string", '"y"', "+")]}
    assert unallowed(found, {("apps/link", '"x"'): "r", ("apps/link", '"y"'): "r"}) == {}


def main(argv):
    base = find_base(argv[0] if argv else None)
    if base is None:
        print("no base", file=sys.stderr)
        return 2
    found = unallowed(module_differences(base), entries_for(load_allowlist(), base))
    print("\n".join(describe(found)))
    print(f"{sum(len(i) for i in found.values())} differences in {len(found)} modules against {base[:12]}", file=sys.stderr)
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
