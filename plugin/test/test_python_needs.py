#!/usr/bin/env python3
"""python_names.py: which version and which ability an app's script needs, and what does not raise it.

    python3 plugin/test/test_python_needs.py

@req PLG-209"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "plugin"))
import python_names  # noqa: E402

NET, NEW = "python-net", "python-1.1"
CASES = [
    ("import lumilang\nlumilang.set(a=1)", []),
    ("import lumilang\nlumilang.http.request('GET', 'https://a')", [NET]),
    ("import json, math\nprint(json.dumps(math.floor(2.5)))", []),
    ("import asyncio", [NET, NEW]),
    ("import asyncio as a\nfrom lumilang import http as h\nasync def main():\n    await h.fetch('GET', 'https://a')\na.run(main())", [NET, NEW]),
    ("from lumilang import http as h\nh.fetch('GET', 'https://a')", [NET, NEW]),
    ("import lumilang as panel\npanel.storage['a'] = 1", [NET, NEW]),
    ("import lumilang\nprint(lumilang.storage.get('a', 2))", [NET, NEW]),
    ("import lumilang\nkeep = lumilang.storage\nkeep['a'] = 1", [NET, NEW]),
    ("from datetime import date\nprint(date.today())", [NET, NEW]),
    ("import time\nprint(time.time())", [NET, NEW]),
    ("print('A'.casefold())", [NET, NEW]),
    ("import lumilang\nprint(lumilang.version)", [NEW]),
    ("import lumilang\nlumilang.json.stream(['/a'])", [NET]),
    ("import lumilang\nlumilang.json.stream('.[]')", [NET, NEW]),
    ("import lumilang\npaths = ['/a']\nlumilang.json.stream(paths)", [NET, NEW]),   # what it holds the reader does not know: the higher number
    ("import lumilang\nlumilang.xml.stream(['/a'], scratch=64)", [NET]),
    # behind a guard, a name does not raise the number
    ("import lumilang\nkeep = getattr(lumilang, 'storage', {})\nkeep['a'] = 1", []),
    ("import lumilang\nprint(getattr(lumilang, 'version', (1, 0)))", []),
    ("import lumilang\nif getattr(lumilang, 'version', (1, 0)) >= (1, 1):\n    lumilang.storage['a'] = 1", []),
    ("import lumilang\nNEW = getattr(lumilang, 'version', (1, 0)) >= (1, 1)\nif NEW:\n    lumilang.storage['a'] = 1", []),
    ("import lumilang\nif hasattr(lumilang, 'storage'):\n    lumilang.storage['a'] = 1", []),
    ("import lumilang\na = lumilang.storage.get('a') if hasattr(lumilang, 'storage') else 0", []),
    ("import lumilang\na = hasattr(lumilang, 'storage') and lumilang.storage.get('a')", []),
    ("try:\n    import time\nexcept ImportError:\n    time = None", []),
    ("import lumilang\ntry:\n    lumilang.storage['a'] = 1\nexcept AttributeError:\n    pass", []),
    # and a guard for something else is none
    ("import lumilang\ntry:\n    lumilang.storage['a'] = 1\nexcept ValueError:\n    pass", [NET, NEW]),
    ("import lumilang\nif lumilang.get('a'):\n    lumilang.storage['a'] = 1", [NET, NEW]),
    ("import lumilang\nif hasattr(lumilang, 'storage'):\n    pass\nlumilang.storage['a'] = 1", [NET, NEW]),
    ("import lumilang\nif getattr(lumilang, 'version', (1, 0)) >= (1, 1):\n    async def main():\n        pass", [NET, NEW]),   # the syntax counts anyway
    ("# asyncio\nprint('import asyncio')", []),
    ("class Own:\n    storage = 1\nprint(Own().storage)", []),
    ("class Own:\n    def __init__(self):\n        self.text = 1\n    def days(self):\n        return 2\nprint(Own().text, Own().days())", []),   # its own, called as a newer one of ours is
]
FORMS = {"lumilang.http.fetch": "1.0 python-net url,[body] url,[body],[timeout=]@1.2 url,[body],[timeout=],[retry=]@1.3", "lumilang.on": "1.0 python 1 1-2@1.2", ".each": "1.1 python-net 1 1-2@1.2"}
CALLS = [("http.fetch('a')", (1, 0)), ("http.fetch('a', 'b')", (1, 0)), ("http.fetch('a', timeout=1)", (1, 2)), ("http.fetch('a', retry=1)", (1, 3)), ("http.fetch(*all)", (1, 0)),
         ("on(1)", (1, 0)), ("on(1, 2)", (1, 2)), ("get(1).each()", (1, 1)), ("get(1).each(2)", (1, 2))]


def main() -> int:
    wrong = [f"{source!r} needs {said}, not {needs}" for source, needs in CASES if (said := python_names.needs_as_caps(source)) != needs]
    for call, version in CALLS:
        tree = python_names.ast.parse(f"import lumilang\nlumilang.{call}")
        reader = python_names.Reader(FORMS, tree)
        reader.visit(tree)
        said = max(since for since, _ in reader.found.values())
        wrong += [f"{call} needs {said}, not {version}"] if said != version else []
    if python_names.needs_as_caps("import asyncio", "1.0") != [NET] or python_names.needs_as_caps("x = 1", "1.10") != ["python-1.10"]:
        wrong.append("the manifest's version does not stand")
    for source, stated in (("async def main(): pass", "1.0"), ("x = 1", "1"), ("x = 1", 1.1), ("x = 1", "one.two")):
        try:
            python_names.needs_as_caps(source, stated)
            wrong.append(f"{stated!r} was taken for {source!r}")
        except ValueError:
            pass
    for line in wrong:
        print(f"  FAIL  {line}")
    print(f"test_python_needs: {len(CASES) + len(CALLS) + 5} checks, {len(wrong)} failed")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
