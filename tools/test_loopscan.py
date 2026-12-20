#!/usr/bin/env python3
"""tools/loopscan.py: what it counts as a loop, a function and a degree, and that its gate fires. @req CI-26"""
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import loopscan as L  # noqa: E402

FAILS = []


def expect(what, got, want):
    if got != want:
        FAILS.append(f"{what}: got {got!r}, want {want!r}")


def scan_text(src):
    with tempfile.TemporaryDirectory() as d:
        p = Path(d) / "t.c"
        p.write_text(src)
        return L.scan([p])


def test_reading():
    fns = scan_text(r'''
#define LOG(x) do { for (;;) {} } while (0)
#define WIDE \
    { for (;;) {} }
static const char *s = "{ for (;;) }";
static int tbl[] = { 1, 2 };
struct p { int (*f)(int); };
UNPADDED_BEGIN
typedef struct __attribute__((designated_init)) { int a; } held_t;
UNPADDED_END
/* @cost O(n) per call */
static int marked(int n) { int s = 0; for (int i = 0; i < n; i++) s++; return s; }
/* { for (;;) */
static int __attribute__((noinline)) plain(int n) { LOG(n); if (n) n++; else if (n > 2) n--; else n = 0; return n; }
static int braceless(int n) { int s = 0; for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) s++; return s; }
static int labelled(int n) { switch (n) { case 1: for (int i = 0; i < n; i++) {} break; default: break; } return 0; }
static int str(void) { const char *t = "for (;;) {"; char c = '{'; return t[0] + c; }
''')
    expect("functions found", sorted(fns), ["braceless", "labelled", "marked", "plain", "str"])
    expect("a cost above a function after a region mark is its own", fns["marked"]["cost"], "O(n) per call")
    expect("an else-if chain and a looping macro are not loops", fns["plain"]["depth"], 0)
    expect("brace-less nesting", fns["braceless"]["depth"], 2)
    expect("a loop after a case label", fns["labelled"]["depth"], 1)
    expect("braces in strings and chars", fns["str"]["depth"], 0)


def test_degrees():
    fns = scan_text('''
#define SMALL 8
static int leaf(int n) { for (int i = 0; i < n; i++) {} return 0; }
static int hidden(int n) { for (int i = 0; i < n; i++) leaf(n); return 0; }
static int once(int n) { for (int i = leaf(n); i < n; i++) {} return 0; }
static int fixed(int n) { for (int i = 0; n && i < SMALL; i++) leaf(n); for (int k = SMALL - 1; k >= 0; k--) {} return 0; }
static int ping(int n);
static int pong(int n) { for (int i = 0; i < n; i++) ping(n - 1); return 0; }
static int ping(int n) { for (int i = 0; i < n; i++) pong(n - 1); return 0; }
''')
    expect("a call in a loop adds its callee's degree", fns["hidden"]["degree"], 2)
    expect("a for-init call runs once", fns["once"]["degree"], 1)
    expect("constant-bounded loops add nothing", fns["fixed"]["degree"], 1)
    expect("mutual recursion adds nothing", fns["ping"]["degree"], 1)
    for body, want in (("1", 0), ("shapes", 1), ("shapes x names", 2), ("fp x (names + ptx x instr)", 3),
                       ("log xrefs", 0), ("n^2", 2), ("n²", 2), ("w x h + tasks", 2)):
        expect(f"degree of O({body})", L.degree(body), want)


def test_loop_macros():
    functions = scan_text(r'''
#define EACH(it, parent) \
    for (lumiv_t it = first(parent); ok(it); it = next(it))
#define UNTIL(it, parent) while ((it = next(it)))
#define NOT_A_LOOP(x) ((x) + 1)
static int leaf(int n) { for (int i = 0; i < n; i++) {} return 0; }
static int one(int n) { EACH(k, n) { n++; } return n; }
static int nested(int n) { EACH(k, n) UNTIL(j, k) n++; return n; }
static int arg(int n) { EACH(k, leaf(n)) n++; return n; }
static int body(int n) { EACH(k, n) leaf(k); return n; }
static int plain(int n) { return NOT_A_LOOP(n); }
''')
    expect("a for macro is a loop", functions["one"]["depth"], 1)
    expect("a while macro nests in it", functions["nested"]["depth"], 2)
    expect("its arguments run once, outside it", (functions["arg"]["depth"], functions["arg"]["degree"]), (1, 1))
    expect("a call in its body adds its callee's degree", functions["body"]["degree"], 2)
    expect("a macro that is no loop is none", functions["plain"]["depth"], 0)


def test_if_twins():
    fns = scan_text('''
/* @cost O(n) per frame; n <= 8 */
static int leaf(int n) { for (int i = 0; i < n; i++) {} return 0; }
#if REAL
/* @cost O(n) per frame; n <= 1024 */
static int real_first(int n) { for (int i = 0; i < n; i++) {} return 0; }
static int bare(int n) { for (int i = 0; i < n; i++) {} return 0; }
#else
static int real_first(int n) { return leaf(n); }
static int bare(int n) { return n; }
#endif
#if !REAL
static int stub_first(int n) { return n; }
#else
static int stub_first(int n) { for (int i = 0; i < n; i++) leaf(n); return 0; }
#endif
''')
    expect("the looping arm counts, though the stub comes last", fns["bare"]["depth"], 1)
    expect("the looping arm counts, though it comes last", fns["stub_first"]["degree"], 2)
    expect("the arm with @cost keeps it", fns["real_first"]["declared"], 1)
    expect("a twin is reported at its first body", fns["bare"]["line"], 7)
    errs = L.findings(fns, set())
    expect("both looping twins without @cost are refused", sorted(e.split(": ")[1] for e in errs), ["bare", "stub_first"])


def test_gate():
    fns = scan_text('''
/* @cost O(n) per patch; n <= 8 */
static int leaf(int n) { for (int i = 0; i < n; i++) {} return 0; }
/* @cost O(n) per patch; n <= 8 */
static int under(int n) { for (int i = 0; i < n; i++) leaf(n); return 0; }
/* A comment above.
 * @cost O(n) per patch; n <= 8; bounded: leaf sees the same 8 */
static int said(int n) { for (int i = 0; i < n; i++) leaf(n); return 0; }
static int bare(int n) { while (n--) {} return n; }
''')
    errs = L.findings(fns, {"gone"})
    expect("understated", sum("under:" in e and "scans 2" in e for e in errs), 1)
    expect("justified in the line", sum("said:" in e for e in errs), 0)
    expect("missing", sum("bare:" in e and "no @cost" in e for e in errs), 1)
    expect("a vanished baseline entry", sum("gone no longer exists" in e for e in errs), 1)
    expect("a baselined function passes", sum("bare" in e for e in L.findings(fns, {"bare"})), 0)
    held = L.findings(fns, {"bare"}, {"under": "reason"})
    expect("a held understated cost passes", sum("under:" in error and "scans" in error for error in held), 0)
    refused = L.findings(fns, {"bare"}, {"said": "reason"})
    expect("a held function that needs no holding is refused", sum("held: said " in error for error in refused), 1)
    expect("selftest", L.cmd_selftest(None), 0)


def test_renderer():
    t0 = time.process_time()                                 # CPU, not wall: CI and pre-push run steps side by side
    fns = L.scan(L.default_files())
    took = time.process_time() - t0
    if took > 2.0:
        FAILS.append(f"the renderer scan took {took:.2f} s of CPU, over the 2 s budget")
    try:
        import lizard
    except ImportError:
        FAILS.append("lizard is missing: the function-count cross-check cannot run (CI-14)")
        return
    names = {f.name for p in L.default_files() for f in lizard.analyze_file(str(p)).function_list}
    names.discard("__attribute__")   # lizard reads `typedef struct __attribute__((x)) {` as a function of that name
    expect("functions loopscan finds that lizard does not", sorted(set(fns) - names), [])
    expect("functions lizard finds that loopscan does not", sorted(names - set(fns)), [])


if __name__ == "__main__":
    for check in (test_reading, test_degrees, test_loop_macros, test_if_twins, test_gate, test_renderer):
        check()
    for f in FAILS:
        print("FAIL", f)
    print("test_loopscan:", "FAILED" if FAILS else "ok")
    sys.exit(1 if FAILS else 0)
