"""csource — blank a C source file's comments and string/char literals, so
neither can be mistaken for code by a text-based scanner.

    from csource import blank_c_comments_and_strings

WHY LIZARD, NOT A REGEX: three call sites (plugin/test/test_boundaries.py,
panel/test/test_render_boundary.py, panel/test/test_lvgl_boundary.py) each
hand-rolled their own version of this - the same problem solved three times,
each a fresh chance for the same class of bug. `lizard` is already a pinned
dependency here (tools/complexcheck.py, .github/ci-requirements.txt) and
its own C/C++ tokenizer (lizard.CLikeReader.generate_tokens, a public
staticmethod) already tells a comment, a string and a char literal apart
from real code - it is what lizard's own complexity analysis trusts to do
exactly this. Reusing it means this can't quietly disagree with what lizard
itself sees walking the same file, and it is measurably more correct than
the regex it replaces: a string literal continued across a line via a
trailing backslash (legal C - translation phase 2 line splicing) is real
but rare; every one of the three hand-rolled regexes it replaces excluded
`\\n` from what `\\.` could match, so a continued string's text - anything
in it, including something that reads exactly like a real function call -
passed through completely unblanked. Confirmed with the exact case:
`"line one\\\\\nline two lv_obj_del()"` came back untouched by the old
regex and correctly blanked by this one. Preferring a mature tool over a
hand-rolled one is this repo's own strict default (CLAUDE.md) absent a
verified reason not to; no such reason applies here - lizard is already a
dependency and needs nothing new installed.

Position-preserving (comments/strings become spaces, embedded newlines
kept), so every caller's line numbers survive - the strictest of the three
originals' contracts, which the other two (each only ever `findall()`-ing a
token set out of the result, uninterested in position) are satisfied by for
free.

@req CI-10
"""
import lizard


def blank_c_comments_and_strings(text):
    """`text` with every comment, string literal and char literal replaced
    by spaces (newlines kept, so line numbers do not move)."""
    out = []
    for tok in lizard.CLikeReader.generate_tokens(text):
        if tok.startswith("/*") or tok.startswith("//") or \
           tok.startswith('"') or tok.startswith("'"):
            out.append("".join(c if c == "\n" else " " for c in tok))
        else:
            out.append(tok)
    return "".join(out)
