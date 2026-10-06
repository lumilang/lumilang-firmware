#!/usr/bin/env python3
"""emitcheck — can every report line the probe can print actually be printed?

`probe_emitf()` formats into a fixed stack buffer and, when the result will
not fit, drops the line and prints how many bytes it needed instead. That is
the right behaviour - a truncated JSON line is unparseable, not short - but
nothing was checking the buffer against the literals, so two of the decay
header's three `begin` lines (786 and 820 bytes against a 768-byte buffer)
were dropped from every transcript ever taken and only a human counting
characters noticed.

This is the check nobody had to remember to run: every `probe_emitf()` format
literal in `probe/main/` is measured against the buffer size read out of
`console.c`, so a line added tomorrow fails the build rather than the board.

WHAT IT MEASURES, AND WHY THAT IS THE RIGHT BOUND TO USE. The format literal
itself, before substitution - not the formatted output, which depends on
values nothing here can know. That is a lower bound on the emitted length
wherever a conversion is at least as long as its specifier (`%d` -> two or
more digits for anything past 9, `%s` -> any non-empty string), so a literal
that already does not fit can never fit. A literal that does fit may still
overflow once a long `%s` is substituted; `probe_emitf` still catches that at
runtime and says so. This closes the silent half.

A literal that merely *fits* is not enough, which is why this checks a MARGIN
rather than the bare size: the fixed portion is a lower bound on the emitted
length - every `%d` becomes at least one digit and every `%s` at least one
character - so a literal sitting just under the buffer overflows the moment a
substitution is longer than its specifier, and does it silently on a board.
A literal is refused past MARGIN_PCT of the buffer.

    emitcheck.py check       every literal fits with margin, which is printed
    emitcheck.py list        every literal by length, longest first
    emitcheck.py selftest    fixtures, not the real tree: proves `check`
                             actually fails on a literal that does not fit

Lizard's own C tokenizer via `tools/csource.py`, not a regex: adjacent string
literals, escapes and line-spliced strings are exactly where a hand-rolled
scanner gets this wrong, and this tree already depends on lizard.  @req HW-12
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import lizard

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCAN = os.path.join("probe", "main")
BUFFER_IN = os.path.join("probe", "main", "console.c")
BUFFER_RE = re.compile(r"void\s+probe_emitf\s*\([^)]*\)\s*\{\s*char\s+buf\[(\d+)\]")

ESCAPES = {"n": "\n", "t": "\t", "r": "\r", "0": "\0",
           '"': '"', "'": "'", "\\": "\\"}

# A literal may use at most this share of the buffer. 85% leaves 15% for the
# substitutions the literal's own length cannot account for.
MARGIN_PCT = 85


def buffer_size(root):
    """The size of probe_emitf's buffer, read from the C rather than repeated.

    A constant copied into a checker is a constant that drifts away from the
    thing it checks, which is how this class of bug got here.
    """
    text = open(os.path.join(root, BUFFER_IN), encoding="utf-8").read()
    m = BUFFER_RE.search(text)
    if not m:
        raise SystemExit("emitcheck: %s no longer declares the `char buf[N]` "
                         "this check sizes against. Update BUFFER_RE to match."
                         % BUFFER_IN)
    return int(m.group(1))


def unescape(literal):
    """A C string literal's bytes, without its quotes."""
    body, out, i = literal[1:-1], [], 0
    while i < len(body):
        if body[i] == "\\" and i + 1 < len(body):
            out.append(ESCAPES.get(body[i + 1], body[i + 1]))
            i += 2
        else:
            out.append(body[i])
            i += 1
    return "".join(out)


def emit_literals(text):
    """(line, literal) for every probe_emitf() format argument in `text`.

    The format argument is the run of adjacent string literals immediately
    after the open paren, which is how every call in this tree is written and
    what the `format(printf, 1, 2)` attribute on `probe_emitf` requires: a
    non-literal format would not compile under `-Wformat-nonliteral`.
    """
    toks, lines = [], []
    line = 1
    for tok in lizard.CLikeReader.generate_tokens(text):
        if tok.strip():
            toks.append(tok)
            lines.append(line)
        line += tok.count("\n")
    out = []
    for i, tok in enumerate(toks):
        if tok != "probe_emitf" or i + 1 >= len(toks) or toks[i + 1] != "(":
            continue
        parts, j = [], i + 2
        while j < len(toks) and toks[j].startswith('"'):
            parts.append(unescape(toks[j]))
            j += 1
        if parts:
            out.append((lines[i], "".join(parts)))
    return out


def scan(root):
    found = []
    for dirpath, _, names in os.walk(os.path.join(root, SCAN)):
        for name in sorted(names):
            if not name.endswith((".c", ".h", ".inc")):
                continue
            path = os.path.join(dirpath, name)
            rel = os.path.relpath(path, root)
            text = open(path, encoding="utf-8", errors="replace").read()
            for line, lit in emit_literals(text):
                found.append((len(lit), rel, line, lit))
    found.sort(reverse=True)
    return found


def cmd_list(root):
    for n, rel, line, lit in scan(root):
        print("%5d  %s:%d  %s" % (n, rel, line, lit[:64]))
    return 0


def cmd_check(root, quiet=False):
    size = buffer_size(root)
    found = scan(root)
    if not found:
        print("emitcheck: no probe_emitf() literals found under %s - the "
              "checker is scanning the wrong tree" % SCAN)
        return 1
    ceiling = size * MARGIN_PCT // 100
    over = [f for f in found if f[0] > ceiling]
    for n, rel, line, lit in over:
        print("%s:%d: a probe_emitf format literal is %d bytes against a %d-"
              "byte emit buffer, past the %d%% a literal may use. Its own "
              "length is a LOWER bound on what it prints, so this line is "
              "dropped at runtime - silently, into an error nobody reads - as "
              "soon as one substitution runs long\n    %s"
              % (rel, line, n, size, MARGIN_PCT, lit[:80]))
    if over:
        return 1
    if not quiet:
        n, rel, line, _ = found[0]
        print("emitcheck: %d literals, longest %d bytes (%s:%d), buffer %d, "
              "ceiling %d, margin %d"
              % (len(found), n, rel, line, size, ceiling, ceiling - n))
    return 0


SELFTEST_FITS = '''
void probe_emitf(const char *fmt, ...)
{
    char buf[64];
}
static void f(void) {
    probe_emitf("{\\"t\\":\\"ok\\"}");
    probe_emitf("{\\"t\\":\\"two\\","
                "\\"part\\":%d}", 1);
}
'''

# 58 of a 64-byte buffer: under the buffer, past the 85% ceiling. The case
# the bare size check would pass and a board would then lose.
SELFTEST_OVER = SELFTEST_FITS.replace(
    '"{\\"t\\":\\"ok\\"}"', '"%s"' % ("x" * 58))


def selftest():
    import contextlib
    import io
    import shutil
    import tempfile
    ok = True
    for name, body, want in (("fits", SELFTEST_FITS, 0),
                             ("over", SELFTEST_OVER, 1)):
        root = tempfile.mkdtemp()
        try:
            d = os.path.join(root, SCAN)
            os.makedirs(d)
            with open(os.path.join(d, "console.c"), "w") as fh:
                fh.write(body)
            # The "over" fixture is meant to fail, and its diagnostic in a
            # green CI log reads exactly like a real one. Kept, not dropped:
            # a fixture that fails for the wrong reason has to be readable.
            said = io.StringIO()
            with contextlib.redirect_stdout(said):
                got = cmd_check(root, quiet=True)
            if got != want:
                sys.stdout.write(said.getvalue())
                print("selftest: fixture %r returned %d, wanted %d"
                      % (name, got, want))
                ok = False
        finally:
            shutil.rmtree(root)
    # A literal spliced across a line and one with an escaped quote must be
    # measured whole - the two cases a regex scanner gets wrong.
    lits = emit_literals('probe_emitf("ab" "cd");')
    assert lits and lits[0][1] == "abcd", lits
    lits = emit_literals(r'probe_emitf("a\"b");')
    assert lits and lits[0][1] == 'a"b', lits
    print("selftest: %s" % ("pass" if ok else "FAIL"))
    return 0 if ok else 1


def main(argv):
    cmd = argv[1] if len(argv) > 1 else "check"
    if cmd == "check":
        return cmd_check(ROOT)
    if cmd == "list":
        return cmd_list(ROOT)
    if cmd == "selftest":
        return selftest()
    print(__doc__)
    return 2


if __name__ == "__main__":
    import signal
    signal.signal(signal.SIGPIPE, signal.SIG_DFL)   # `| head` is not an error
    sys.exit(main(sys.argv))
