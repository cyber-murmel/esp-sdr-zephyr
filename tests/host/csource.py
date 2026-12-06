# SPDX-License-Identifier: GPL-3.0-or-later
"""A small scanner for C sources, shared by the code style tests (test_code_style.py, test_code_rules.py,
test_refactor_literals.py). No parser: it blanks comments and literals, selects the arms of #if groups and finds
function definitions by their braces. Offsets and line numbers of the text never change."""

import re

CONTROL = {"if", "for", "while", "switch"}
IDENT = re.compile(r"[A-Za-z_]\w*")


def blank(text):
    return re.sub(r"[^\n]", " ", text)


def lex(text):
    """Split C text into (kind, start, end) runs: 'code', 'comment', 'string' (with its quotes, or up to the end
    of the line when unterminated) and 'char'. A // comment ends at a newline that no backslash continues."""
    runs = []
    pos = 0
    size = len(text)
    code_start = 0
    while pos < size:
        ch = text[pos]
        two = text[pos:pos + 2]
        if two == "//":
            end = pos
            while end < size and (text[end] != "\n" or text[end - 1] == "\\"):
                end += 1
            kind = "comment"
        elif two == "/*":
            end = text.find("*/", pos + 2)
            end = size if end < 0 else end + 2
            kind = "comment"
        elif ch in "\"'":
            end = pos + 1
            while end < size and text[end] != ch and text[end] != "\n":
                end += 2 if text[end] == "\\" else 1
            end = min(end, size)
            terminated = end < size and text[end] == ch
            end += terminated
            kind = ("string" if ch == '"' else "char") if terminated else "comment"  # unterminated: blanked
        else:
            pos += 1
            continue
        if code_start < pos:
            runs.append(("code", code_start, pos))
        runs.append((kind, pos, end))
        pos = code_start = end
    if code_start < size:
        runs.append(("code", code_start, size))
    return runs


def strip_comments(text):
    """The text with comments blanked; string and character literals and preprocessor lines stay."""
    return "".join(blank(text[a:b]) if kind == "comment" else text[a:b] for kind, a, b in lex(text))


def blank_literals(text):
    """The text with comments blanked and the insides of literals blanked (their quotes stay)."""
    out = []
    for kind, start, end in lex(text):
        if kind in ("string", "char"):
            out.append(text[start] + blank(text[start + 1:end - 1]) + text[end - 1])
        else:
            out.append(blank(text[start:end]) if kind == "comment" else text[start:end])
    return "".join(out)


def directive_words(lines, at):
    """(word, condition, last line index) of the directive that starts at line index at, continuations joined."""
    directive = lines[at]
    last = at
    while lines[last].rstrip().endswith("\\") and last + 1 < len(lines):
        last += 1
        directive += " " + lines[last]
    match = re.match(r"\s*#\s*(\w+)\s*(.*)", directive)
    return (match.group(1), match.group(2).strip(), last) if match else ("", "", last)


class Arm:
    """One arm of an #if group: body lines first to end (exclusive), live unless '#if 0' or '#elif 0'."""

    def __init__(self, first, live):
        self.first = first
        self.end = first
        self.live = live
        self.groups = []  # the #if groups inside this arm


def preprocessor_groups(lines):
    """(top level groups, all groups, directive line indexes) of code whose comments are blanked. A group is
    the list of its Arms; groups are listed outer before inner."""
    top = []
    every = []
    directives = set()
    stack = []
    at = 0
    while at < len(lines):
        if not lines[at].lstrip().startswith("#"):
            at += 1
            continue
        word, cond, last = directive_words(lines, at)
        dead = re.fullmatch(r"\(?\s*0\s*\)?", cond) is not None
        if word in ("if", "ifdef", "ifndef"):
            group = [Arm(last + 1, not (word == "if" and dead))]
            (stack[-1][-1].groups if stack else top).append(group)
            every.append(group)
            stack.append(group)
        elif word in ("elif", "else") and stack:
            stack[-1][-1].end = at
            stack[-1].append(Arm(last + 1, not (word == "elif" and dead)))
        elif word == "endif" and stack:
            stack.pop()[-1].end = at
        directives.update(range(at, last + 1))
        at = last + 1
    for group in stack:  # unbalanced: the arms run to the end
        group[-1].end = len(lines)
    return top, every, directives


def uncovered(arm, covered):
    """Whether an arm or any arm inside it is live and not yet shown."""
    return arm.live and (id(arm) not in covered
                         or any(uncovered(inner, covered) for group in arm.groups for inner in group))


def arm_plans(top):
    """Selections of arms (sets of id(arm)) that together show every live arm: in each pass a group offers the
    first arm not yet shown, or one that holds such an arm, else its first live arm; the groups inside arms that
    are not selected are not reached. The first selection takes every group's first live arm."""
    plans = []
    covered = set()
    while not plans or any(uncovered(arm, covered) for group in top for arm in group):
        chosen = set()
        pending = [group for group in top]
        while pending:
            live = [arm for arm in pending.pop(0) if arm.live]
            if not live:
                continue
            arm = next((one for one in live if uncovered(one, covered)), live[0])
            chosen.add(id(arm))
            pending.extend(arm.groups)
        if plans and chosen <= covered:
            break
        covered |= chosen
        plans.append(chosen)
    return plans


def apply_plan(lines, top, every, directives, chosen):
    """A copy of the lines with the directives and the arms outside the selection blanked."""
    lines = list(lines)
    for at in directives:
        lines[at] = blank(lines[at])
    for group in every:
        for arm in group:
            if id(arm) not in chosen:
                for at in range(arm.first, min(arm.end, len(lines))):
                    lines[at] = blank(lines[at])
    return "\n".join(lines)


def drop_preprocessor(code, pass_number=0):
    """Blank the directive lines (with their continuations) and the arms of the #if groups that the selection
    of that pass leaves out (arm_plans). Pass 0 keeps the first live arm of each group, as the compiler sees
    the text when every first condition holds; '#if 0' bodies are always blanked."""
    lines = code.split("\n")
    top, every, directives = preprocessor_groups(lines)
    plans = arm_plans(top)
    return apply_plan(lines, top, every, directives, plans[min(pass_number, len(plans) - 1)])


def strip_source(text, pass_number=0):
    """The text with comments, string and character literals blanked, preprocessor lines removed and one arm of
    each #if group kept (arm 0: the first live one; #if 0 bodies are blanked). Line numbers and offsets stay."""
    return drop_preprocessor(blank_literals(text), pass_number)


def source_variants(text):
    """strip_source() once per selection of arms (arm_plans) that together show every live arm of every #if
    group. A function is judged in each, so the #else side is read as well as the first arm."""
    lines = blank_literals(text).split("\n")
    top, every, directives = preprocessor_groups(lines)
    return [apply_plan(lines, top, every, directives, chosen) for chosen in arm_plans(top)]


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


def functions_ex(code):
    """Yield (name, name offset, body open offset, body close offset, statement start offset) of every function
    definition. The text from the statement start to the name holds its macros and qualifiers."""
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
                yield name, statement + found[-1] if found else statement, pos, end, statement
            pos = end
            statement = end + 1
        pos += 1


def functions(code):
    """Yield (name, name offset, body open offset, body close offset) of every function definition."""
    for name, name_at, open_at, close_at, _ in functions_ex(code):
        yield name, name_at, open_at, close_at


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


def line_of(code, offset):
    return code.count("\n", 0, offset) + 1

