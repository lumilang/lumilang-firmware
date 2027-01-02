"""One program for two Pythons: test_python_parts.py runs it in CPython and, as an app, in the panel's MicroPython, and both must
set the same values. Random cases come from a small generator both compute alike. @req PLG-207 @req PLG-208"""
import asyncio, lumilang
import datetime
from datetime import date, timedelta
seed = [SEED]

def rnd(n):
    seed[0] = (seed[0] * 1103 + 12345) % 1000003
    return seed[0] % n

def what(f):   # the value as text, or the name of what it raises
    try:
        return repr(f())
    except (ValueError, TypeError, OverflowError, KeyError, AttributeError) as e:
        return type(e).__name__

part = {"n": 0}
def say(name, texts):
    """A group's texts as one number, and its first one to read."""
    h = 7
    for t in texts:
        for c in t:
            h = (h * 31 + ord(c)) % 1000003
    part["n"] += 1
    lumilang.set(**{"v" + str(part["n"]): name + " " + str(h) + " " + texts[0] + " " + texts[-1]})

def some_date():
    return date(1 + rnd(9999), 1 + rnd(12), 1 + rnd(28))

def edges(y):
    """Each day around a year's ends and February's, and the walk over them."""
    out = []
    for m, d in ((1, 1), (2, 28), (3, 1), (12, 31)):
        one = date(y, m, d)
        for step in (-1, 0, 1):
            if y in (1, 9999) and step and (m, d) in ((1, 1), (12, 31)):
                continue
            b = one + timedelta(step)
            out.append(str(b) + str(b.weekday()) + str((b - one).days) + str(b.year + b.month + b.day))
    return out

def operations():
    a, b, n = some_date(), some_date(), timedelta(rnd(8000) - 4000)
    return [what(f) for f in (
        lambda: a + n, lambda: a - n, lambda: n + a, lambda: n - a, lambda: a - b, lambda: a + b, lambda: n + n, lambda: n - timedelta(weeks=3),
        lambda: a < b, lambda: a <= b, lambda: a > b, lambda: a >= a, lambda: a == b, lambda: a != b, lambda: a == date(a.year, a.month, a.day),
        lambda: a == n, lambda: a != n, lambda: a < n, lambda: n < timedelta(5), lambda: n == timedelta(n.days), lambda: a < 5, lambda: a == 5, lambda: a + 5, lambda: 5 + a,
        lambda: hash(a) == hash(date(a.year, a.month, a.day)), lambda: {a: 1}[date.fromisoformat(str(a))], lambda: {a: 1}[b if a != b else 0],
        lambda: str(n), lambda: bool(n), lambda: bool(a), lambda: a.isoformat() == str(a), lambda: a.weekday(), lambda: sorted([a, b, a + timedelta(1)])[0] == min(a, b),
        lambda: max([a, b]) == (a if a > b else b), lambda: a in [b, a], lambda: "%s|%s" % (a, n), lambda: f"{a}", lambda: (a + n) - a == n)]

def made():
    y, m, d = rnd(10020) - 10, rnd(15) - 1, rnd(35) - 1
    text = "%04d-%02d-%02d" % (abs(y), abs(m), abs(d))
    at = rnd(10)
    bad = text[:at] + "x /:-+ \t٣"[rnd(9)] + text[at + 1:]
    return [what(lambda: date(y, m, d)), what(lambda: date(day=d, year=y, month=m)), what(lambda: date.fromisoformat(text)),
            what(lambda: date.fromisoformat(bad)), what(lambda: date.fromisoformat(text + "x")), what(lambda: date.fromisoformat(text[:9]))]

def odd():
    big = 999999999
    return [what(f) for f in (
        lambda: timedelta(), lambda: timedelta(0), lambda: str(timedelta()), lambda: str(timedelta(1)), lambda: str(timedelta(-1)), lambda: str(timedelta(2)),
        lambda: timedelta(big), lambda: timedelta(-big), lambda: timedelta(big + 1), lambda: timedelta(-big - 1), lambda: timedelta(big) + timedelta(1),
        lambda: timedelta(-big) - timedelta(1), lambda: timedelta(big) + timedelta(-1), lambda: timedelta(weeks=big), lambda: timedelta(days=-7, weeks=1),
        lambda: date(9999, 12, 31) + timedelta(1), lambda: date(1, 1, 1) - timedelta(1), lambda: date(1, 1, 1) + timedelta(big), lambda: date(9999, 12, 31) - date(1, 1, 1),
        lambda: date(1, 1, 1).weekday(), lambda: date(2027, 1), lambda: date(), lambda: date(2027, 1, 2, 3), lambda: date("2027", 1, 2), lambda: date(2027, 1.5, 2),
        lambda: date.fromisoformat(""), lambda: date.fromisoformat(20270102), lambda: timedelta("1"), lambda: timedelta(seconds_=1), lambda: date(2027, 1, 2).nothing,
        lambda: date(2027, 1, 2).year, lambda: timedelta(3).days, lambda: timedelta(3).nothing, lambda: setattr_year(date(2027, 1, 2)),
        lambda: type(date(2027, 1, 2) - date(2027, 1, 1)) is timedelta, lambda: datetime.date is date, lambda: isinstance(date.today(), date), lambda: -big < (date.today() - date(1970, 1, 1)).days)]

def setattr_year(one):
    one.year = 5

LETTERS = [chr(c) for r in ((0, 0x149), (0x14A, 0x180), (0x386, 0x387), (0x388, 0x38B), (0x38C, 0x38D), (0x38E, 0x390), (0x391, 0x3A2), (0x3A3, 0x3B0), (0x3B1, 0x3CF),
                            (0x400, 0x460), (0x1E9E, 0x1E9F), (0x4E00, 0x4E10), (0x1F600, 0x1F608)) for c in range(r[0], r[1])]

def folds():
    a = "".join([LETTERS[rnd(len(LETTERS))] for _ in range(rnd(40))])
    b = a.casefold()
    return [repr([ord(c) for c in b]), str(len(b)), str(b.casefold() == b), str(b in (a + "x").casefold())]

async def main():
    def group(name, make, count):
        out = []
        for _ in range(count):
            out += make()
        say(name, out)
    for c in range(0, len(LETTERS), 64):
        say("letters" + str(c), [str(ord(one)) + ":" + "-".join([str(ord(f)) for f in one.casefold()]) for one in LETTERS[c:c + 64]])
        await asyncio.sleep(0)
    say("fold", [what(f) for f in (lambda: "".casefold(), lambda: "MÜLL Straße ΟΔΟΣ".casefold(), lambda: "a".casefold(1), lambda: b"A".casefold(), lambda: str.casefold("Ä"),
                                   lambda: list(map(str.casefold, ["A", "Ö"])), lambda: str.casefold(5), lambda: "A,B".casefold().split(","))])
    say("methods", [str([m for m in METHODS.split() if not hasattr("", m)]), str([hasattr(b"", m) for m in ("lower", "casefold", "decode")])])
    say("odd", odd())
    for start in range(GROUPS):
        group("edges", lambda: edges(1 + rnd(9999)), 6)
        await asyncio.sleep(0)
        group("made", made, 12)
        await asyncio.sleep(0)
        group("operations", operations, 4)
        await asyncio.sleep(0)
        group("folds", folds, 20)
        await asyncio.sleep(0)
    for y in (1, 4, 100, 400, 1899, 1900, 1999, 2000, 2026, 2027, 2028, 2100, 2400, 9996, 9999):
        say("year" + str(y), edges(y))
        await asyncio.sleep(0)
    lumilang.set(done=1)

METHODS = "find rfind index rindex join split splitlines rsplit startswith endswith strip lstrip rstrip format replace count partition rpartition lower upper isspace isalpha isdigit isupper islower encode"
asyncio.create_task(main())
