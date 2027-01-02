#!/usr/bin/env python3
"""caps/cap_python/names.json against what the panel's Python has: every name in both builds of it, with and without the network's worker,
each name's arguments as the sources declare them, and the promise to apps, that nothing the last release had went away or changed.

    python3 plugin/test/test_python_names.py             check
    python3 plugin/test/test_python_names.py --write     add what is new under the version cap_python.h states, and take the arguments anew

It sees names and, of what is written in this repository's C, arguments. What a name does it cannot see, nor the arguments of what
MicroPython brings: those change with its pin alone. @req PLG-209"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(HERE), str(HERE.parent)]
import python_names  # noqa: E402
import test_python_compatibility as document  # noqa: E402
import test_python_parts as session  # noqa: E402

CAP = ROOT / "plugin" / "caps" / "cap_python"
PRIVATE = ("bounded", "task_failed", "top_level")   # what panel_asyncio.py and python_dev_async.c tell each other
VERSION = tuple(int(re.search(rf"#define CAP_PYTHON_{part} (\d+)", (CAP / "include" / "cap_python.h").read_text())[1]) for part in ("MAJOR", "MINOR"))
# dir() of every module and its types, and of one value of each kind a script has without an import. asyncio's files are no app's: what
# it takes from them stands in asyncio itself.
WALK = '''
def walk(path, thing):
    for name in dir(thing):
        if name[0] == "_" or path + name in found: continue
        found.append(path + name)
        try: inner = getattr(thing, name)
        except Exception: continue
        kind = type(inner)
        if path == "asyncio." and (kind == type(lumilang) or name in %r): found.pop()
        elif kind == type(lumilang) or kind == type and path[:8] != "builtins" or name == "storage": walk(path + name + ".", inner)

def methods(things):
    for thing in things:
        for name in dir(thing):
            if name[0] != "_" and "." + name not in found: found.append("." + name)

import lumilang
found = []
for name in %r:
    try: one = __import__(name)
    except Exception: continue
    found.append(name)
    walk(name + ".", one)
methods(("", b"", [], {}, (), 1, 1.0, None, True, range(1), Exception()))
'''
VALUES = '''
async def values():
    answer = await lumilang.http.fetch("GET", "%s/status/200")
    methods((answer, lumilang.json.stream(["/a"]), lumilang.xml.stream(["/a"])))
    answer.close()
    from datetime import date, timedelta
    methods((date(2027, 1, 2), timedelta(1)))
    try: await lumilang.http.fetch("GET", "http://127.0.0.1:1/")
    except OSError as error: methods((error,))
    methods((lumilang.http.request("GET", "%s/status/200"),))
    for at in range(0, len(found), 20): lumilang.set("n" + str(at), " ".join(found[at:at + 20]))
    lumilang.set(done=1)
import asyncio
asyncio.create_task(values())
'''


def modules() -> list:
    """Every module's name in either build: MicroPython's own table of them, and those an import makes."""
    package = session.dev.dev_package("CAP_PYTHON_SESSION")
    own = re.findall(r"MP_QSTR_(\w+)\)", (package / "genhdr" / "moduledefs.h").read_text())
    made = re.search(r"qstr_short_t PUBLIC\[\] = \{(.*?)\}", (CAP / "python_dev_async.c").read_text())[1]
    return sorted({*own, *re.findall(r"MP_QSTR_(\w+)", made), "asyncio", "time", "calendar", "datetime"} - {"__main__", "select"})


def document_names(work: Path, names: list) -> set:
    script = work / "walk.py"
    script.write_text(WALK % (PRIVATE, names) + "print(' '.join(found))\n")
    made = subprocess.run([str(document.build(work, 64)), str(script)], capture_output=True, text=True, timeout=60)
    if made.returncode:
        sys.exit(f"test_python_names: the document build ran no walk: {made.stderr}")
    return set(made.stdout.split())


def session_names(work: Path, names: list) -> set:
    (work / "session").mkdir()
    binary = session.build(work / "session")
    server = session.http.server.ThreadingHTTPServer(("127.0.0.1", 0), session.Server)
    session.threading.Thread(target=server.serve_forever, daemon=True).start()
    panel = session.Panel(binary, server.server_address[1], work)
    said = panel.play(("scarf-hare", WALK % (PRIVATE, names) + VALUES % (panel.origin, panel.origin)))[0]
    server.shutdown()
    if said.get("end") != "done":
        sys.exit(f"test_python_names: the session ran no walk: {said}")
    return {name for key, text in said.items() if re.fullmatch(r"n\d+", key) for name in text.split()}


def body_of(sources: dict, function: str) -> str:
    found = next(filter(None, (re.search(rf"^(?:static )?\w+ \**{function}\([^;{{]*\)\s*\{{.*?^}}", source, re.S | re.M) for source in sources.values())), None)
    return found[0] if found else ""


def named_arguments(sources: dict, function: str, deep=2) -> str:
    """"method,url,[body],[scratch=]" of the mp_arg_t table `function` or one it hands its keywords to reads: in brackets what may be left out,
    with `=` what is given by name alone."""
    body = body_of(sources, function)
    table = re.search(r"mp_arg_t \w+\[\w*\] = \{(.*?)\n\s*\};", body, re.S)
    if table:
        return ",".join(name if "REQUIRED" in flags else f"[{name}{'=' if 'KW_ONLY' in flags else ''}]" for name, flags in re.findall(r"MP_QSTR_(\w+), ([^{]*)", table[1]))
    onward = re.findall(r"(\w+)\([^()]*\b(?:keywords|named)\b[^()]*\)", body.partition("{")[2]) if deep else []
    return next(filter(None, (named_arguments(sources, one, deep - 1) for one in onward)), "")


def count_of(sources: dict, kind: str, counts: list) -> str:
    """The arguments a MicroPython macro declares: "1", "1-2", "2+", or their names."""
    if kind == "KW":
        return named_arguments(sources, counts[-1]) or f"{counts[0]}+,names"
    return {"VAR": f"{counts[0]}+", "VAR_BETWEEN": "-".join(counts[:2])}.get(kind, kind)


def arguments() -> dict:
    """{object: its arguments} of the functions this repository gives a script, from the sources' declarations; a method's count its object too."""
    sources = {path: path.read_text() for path in sorted([*CAP.glob("*.[ch]"), *CAP.parent.glob("cap_*/cap_*_python.c")])}
    said = {}
    for source in sources.values():
        for kind, name, rest in re.findall(r"MP_DEFINE_CONST_FUN_OBJ_(\w+)\((\w+), ([^)]*)\)", source):
            said[name] = count_of(sources, kind, rest.split(", "))
    for source in sources.values():   # a class method's object around its function, and a name one build defines for an object
        for name, held in re.findall(r"MP_DEFINE_CONST_(?:STATIC|CLASS)METHOD_OBJ\((\w+), MP_ROM_PTR\(&(\w+)\)", source) + re.findall(r"#define (\w+) (\w+_obj)\n", source):
            said[name] = said.get(held, "")
    return said


def tables() -> dict:
    """{name as a script writes it: its object in the sources}, from each module's and type's table."""
    found = {}
    for path in sorted([*CAP.glob("*.[ch]"), *CAP.parent.glob("cap_*/cap_*_python.c")]):
        for body in re.findall(r"(?:mp_rom_map_elem_t \w+\[\] = \{|#define PYTHON_LUMILANG_CORE_ENTRIES)(.*?)(?:\};|\n\n|\Z)", path.read_text(), re.S):
            own = re.search(r"MP_QSTR___name__\), MP_ROM_QSTR\(MP_QSTR_(\w+)\)", body)
            core = "PYTHON_LUMILANG_CORE_ENTRIES" in body or own and own[1] == "lumilang"
            for name, held in re.findall(r"MP_QSTR_(\w+)\), MP_ROM_PTR\(&(\w+)\)", body):
                if core or own:
                    module = "lumilang" if core else own[1]
                    for start in (f"{module}.", f"lumilang.{module}."):
                        found[start + name] = held
                else:
                    found.setdefault(f".{name}", held)
    return found


def forms_of(held: list, now: str, this: str, since: str) -> list:
    """The arguments a name took, one behind the other, when it now takes `now`."""
    forms = [form for form in held if form != "-"]   # `-` in a name entered by hand: not written yet
    if not now:
        return []
    if now == (forms or [""])[-1].split("@")[0]:
        return forms
    forms = [form for form in forms if not form.endswith(f"@{this}")] if since != this else []
    return [*forms, f"{now}@{this}" if forms else now]


def entries(held: dict, document_has: set, session_has: set) -> dict:
    """names.json's entries as the two builds make them: a name that is there keeps its version, and arguments it did not take before come
    behind the former ones with their own."""
    declared, rows, out, this = arguments(), tables(), {}, f"{VERSION[0]}.{VERSION[1]}"
    for name in sorted(document_has | session_has):
        since, _, *forms = held.get(name, this + " -").split()
        here = name in document_has
        held_by = rows.get(name, rows.get("." + name.split(".")[-1], "") if name.count(".") > 1 else "")
        now = "" if name[0] == "." and here else declared.get(held_by, "")   # a built-in type's method is MicroPython's, whatever a method of ours is called
        out[name] = " ".join([since, "python" if here else "python-net", *forms_of(forms, now, this, since)])
    return out


def last_release() -> dict:
    """names.json of the newest published firmware; of one from before PLG-209, what this file says 1.0 had."""
    def git(*arguments):
        return subprocess.run(["git", *arguments], cwd=ROOT, capture_output=True, text=True, timeout=300)

    def newest():
        return git("for-each-ref", "--sort=-creatordate", "--count=1", "--format=%(refname)", "refs/tags/firmware-*").stdout.strip()

    if not newest():   # a clone without tags
        git("fetch", "-q", "--filter=blob:none", "origin", "refs/tags/firmware-*:refs/tags/firmware-*")
    tag = newest()
    if not tag:
        sys.exit("test_python_names: neither this clone nor origin has a tag firmware-*, the published firmware to compare with")
    place = f"{tag}:{python_names.NAMES.relative_to(ROOT)}"
    if git("rev-parse", "--verify", "-q", place).returncode == 0:
        return json.loads(git("show", place).stdout)
    names = python_names.read()["names"]
    return {"version": "1.0", "names": {name: entry for name, entry in names.items() if entry.split()[0] == "1.0"}}


def only_more(before: str, now: str) -> bool:
    """Whether every call that fitted `before` fits `now`: what must be given is the same, and what may be given is there still."""
    if before == now:
        return True
    if before and not before[0].isdigit():
        was, later = before.split(","), now.split(",")
        return later[:len(was)] == was and all(one.startswith("[") for one in later[len(was):])
    least, _, most = before.partition("-")
    now_least, _, now_most = now.partition("-")
    return least.isdigit() and now_least.isdigit() and int(now_least) <= int(least) and int(now_most or now_least) >= int(most or least)


def broken_promises(released: dict, now: dict, version: tuple) -> list:
    """What an app written for the last release would miss, and a version that does not follow from what changed."""
    was, wrong, more = python_names.version_of(released["version"]), [], bool(set(now) - set(released["names"]))
    for name, entry in released["names"].items():
        before, after = entry.split(), now.get(name, "").split()
        held = after and (before[1] == after[1] or after[1] == "python") and before[0] == after[0]
        if not held or len(before) > 2 and (len(after) < 3 or not only_more(before[-1].split("@")[0], after[-1].split("@")[0])):
            wrong.append(f"{name} was `{entry}` in the last release and is now `{now.get(name, 'gone')}`: an app that uses it breaks, which takes the next major version")
        more |= before != after
    if version[0] > was[0]:
        return [] if version == (was[0] + 1, 0) else [f"after {released['version']} comes {was[0] + 1}.0"]
    least = (was[0], was[1] + more)
    if not least <= version <= (was[0], was[1] + 1):
        wrong.append(f"the version is {version[0]}.{version[1]}; with what changed since {released['version']} it is {least[0]}.{least[1]}")
    return wrong + [f"{name} is new since the last release, and its entry says {now[name].split()[0]}"
                    for name in sorted(set(now) - set(released["names"])) if python_names.version_of(now[name].split()[0]) != version]


def promise_selftest() -> list:
    """The comparison shown able to fail: (now, version, whether it holds)."""
    released = {"version": "1.1", "names": {"a": "1.0 python 1", "b": "1.1 python-net x,[y]"}}
    same = released["names"]
    cases = [(same, (1, 1), True), ({"a": same["a"]}, (1, 1), False), ({"a": same["a"]}, (2, 0), True), ({**same, "a": "1.0 python 2"}, (1, 2), False),
             ({**same, "a": "1.0 python 1 1-2@1.2"}, (1, 2), True), ({**same, "a": "1.0 python 1 1-2@1.2"}, (1, 1), False), ({**same, "b": "1.1 python-net x,[y] x,[y],[z]@1.2"}, (1, 2), True),
             ({**same, "b": "1.1 python-net x"}, (1, 2), False), ({**same, "b": "1.1 python-net x,[y],z"}, (1, 2), False), ({**same, "a": "1.0 python-net 1"}, (1, 1), False),
             ({**same, "c": "1.2 python"}, (1, 2), True), ({**same, "c": "1.1 python"}, (1, 1), False), ({**same, "c": "1.3 python"}, (1, 3), False), (same, (1, 3), False)]
    return [f"the comparison is wrong about {now} at {version}" for now, version, holds in cases if bool(broken_promises(released, now, version)) == holds]


def main() -> int:
    held, names = python_names.read(), modules()
    with tempfile.TemporaryDirectory(prefix="python-names-") as scratch:
        work = Path(scratch)
        built = entries(held["names"], document_names(work, names), session_names(work, names))
    stated = {**held, "version": f"{VERSION[0]}.{VERSION[1]}", "names": built}
    if "--write" in sys.argv[1:]:
        python_names.NAMES.write_text(json.dumps(stated, indent=1, ensure_ascii=False) + "\n")
        print(f"test_python_names: {len(built)} names written, {stated['version']}")
        return 0
    wrong = promise_selftest() + broken_promises(last_release(), built, VERSION)
    for name in sorted(set(built) ^ set(held["names"]) | {name for name in built if built[name] != held["names"].get(name)}):
        wrong.append(f"{name}: names.json says `{held['names'].get(name, 'nothing')}`, the build `{built.get(name, 'nothing')}` (--write takes it over)")
    if held.get("version") != stated["version"]:
        wrong.append(f"names.json is for {held.get('version')}, cap_python.h says {stated['version']}")
    wrong += [f"{failure} (the walk)" for failure in session.failures]
    for line in wrong:
        print(f"  FAIL  {line}")
    print(f"test_python_names: {len(built)} names, Python {stated['version']}, {len(wrong)} wrong")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
