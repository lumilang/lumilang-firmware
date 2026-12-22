#!/usr/bin/env python3
"""memhistory - the LVGL pool and heap a LumiLang document costs, commit by commit.

    memhistory.py measure   [--commit REV] [--here]      rows for one commit, to stdout
    memhistory.py record    [--baseline [--all]] [--pr N]  append HEAD's rows to the CSV; --baseline records what grew in the
                                                         ratchet, --all every figure
    memhistory.py check                                  HEAD against benchmarks/memory-baseline.json: a regression fails, a saving warns
    memhistory.py lower                                  record the savings of HEAD in the baseline (the scheduled run)
    memhistory.py verify                                 the baseline covers the CSV's latest rows; no build (pre-push)
    memhistory.py backfill  --from REV [--to REV]        coarse pass, then bisect every change
    memhistory.py bisect    DOC METRIC GOOD BAD          which commits moved one number
    memhistory.py crossfill                              fill the cross rows a bisect made possible
    memhistory.py report    [--top N] [--out FILE]       largest changes and sparklines, markdown

The renderer is the wasm32 build of lumilang/engine/lumilang.c that tools/wasmsim builds
(pointers are four bytes, as on the boards, and it is the one build that counts
the heap: @@LUMILANG heap_live/heap_peak exist since 9ac9c9e9, #943). Each commit is
built with its own wasmsim.py and LVGL pin, the module is cached (gzip) per
commit, and rendering needs only the module, the runner and the document, which
is read from git. A commit that does not build, lacks a document or a counter
is a row with a status, never an abort. README.md beside the CSV has the columns.

@req MEA-1
"""
import argparse
import bisect
import csv
import gzip
import hashlib
import itertools
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.request
from pathlib import Path

VERSION = "1"
ROOT = Path(__file__).resolve().parent.parent
CSV_PATH = ROOT / "benchmarks" / "memory-history.csv"
EVENTS_PATH = ROOT / "benchmarks" / "memory-history.events.csv"
FIXTURES = ROOT / "benchmarks" / "fixtures"
COLUMNS = ["commit", "commit_date", "subject", "pr", "content_key", "doc", "board", "doc_source", "doc_sha",
           "doc_bytes", "doc_values", "status", "pool_total", "pool_used", "pool_high_water",
           "heap_live", "heap_peak", "nodes", "widgets", "heap_per_value", "pool_per_widget",
           "renderer_build", "lvgl", "tool_version"]
METRICS = ["pool_used", "pool_high_water", "heap_live", "heap_peak", "nodes", "widgets"]
MEASURED = ("ok", "partial", "no_heap")          # statuses that carry numbers worth comparing

# doc -> where it lives in the tree, newest layout first; the first path that exists wins.
DOCS = {
    "audio_mixer": ["lumilang/examples/audio_mixer/audio_mixer.lumi.json"],
    "thermostat": ["lumilang/examples/thermostat/thermostat.lumi.json"],
    "clock_face": ["lumilang/examples/clock-face/clock-face.lumi.json"],
    "clock_classical": ["plugin/plugins/clock-faces/classical.lumi.json"],
    "energy_house": ["lumilang/examples/energy_house/energy_house.lumi.json"],
    "heatpump_house": ["lumilang/examples/heatpump_house/heatpump_house.lumi.json"],
    "room_iso": ["lumilang/examples/room_iso/room_iso.lumi.json"],
    "room_pixel": ["lumilang/examples/room_pixel/room_pixel.lumi.json"],
    "energy_flow": ["lumilang/examples/energy-flow/energy-flow.lumi.json"],
    "heatpump": ["lumilang/examples/heatpump/heatpump.lumi.json"],
    "instrument_radar": ["lumilang/examples/instrument_radar/instrument_radar.lumi.json"],
    "instrument_ais": ["lumilang/examples/instrument_ais/instrument_ais.lumi.json"],
    "instrument_attitude": ["lumilang/examples/instrument_attitude/instrument_attitude.lumi.json"],
}
BOARDS = ["480x320", "320x240"]
# Anything that can change what the renderer reports; a commit touching none of these cannot move a number.
INPUT_PATHS = ["panel/main", "panel/components/plug", "plugin/host", "tools/wasmsim",
               "panel/test/lvglcmp/cmp_heap.c", "panel/test/lvglcmp/cmp_heap.h", "lumilang/examples",
               "lumilang/engine", "plugin/plugins/clock-face", "plugin/targets.json"]
TOLERANCE = 0.01
META = ("commit", "commit_date", "subject", "pr", "content_key")
BASELINE_PATH = ROOT / "benchmarks" / "memory-baseline.json"
RATCHET = ("pool_high_water", "heap_live", "heap_peak")
RATCHET_TOL = {"rel": 0.005, "abs": 16}


def sh(args, cwd=None, env=None, timeout=None, check=False):
    r = subprocess.run(args, cwd=cwd, env=env, capture_output=True, text=True, timeout=timeout)
    if check and r.returncode:
        raise RuntimeError(f"{' '.join(map(str, args))}: {r.stderr.strip()[-400:]}")
    return r


def git(*args, repo=ROOT, check=True):
    r = sh(["git", *args], cwd=repo, check=check)
    return r.stdout


def work_dir(a=None):
    d = Path(getattr(a, "work", None) or os.environ.get("MEMHISTORY_WORK")
             or Path.home() / ".cache" / "memhistory")
    d.mkdir(parents=True, exist_ok=True)
    return d


def sha12(rev, repo=ROOT):
    return git("rev-parse", "--short=12", rev + "^{commit}", repo=repo).strip()


def pr_of(subject):
    m = re.search(r"\(#(\d+)\)\s*$", subject)
    return m.group(1) if m else ""


def content_key(rev, repo=ROOT, paths=None):
    """What the numbers depend on: the renderer's inputs and the fixtures, as git trees. Same key, same numbers."""
    ids = []
    for p in paths or INPUT_PATHS + ["benchmarks/fixtures"]:
        r = sh(["git", "rev-parse", "-q", "--verify", f"{rev}:{p}"], cwd=repo)
        ids.append(r.stdout.strip() if r.returncode == 0 else "-")
    engine = sh(["git", "rev-parse", "-q", "--verify", f"{rev}:lumilang-engine"], cwd=repo)
    if not paths and engine.returncode == 0:   # lumilang/ links into this submodule; a commit before the move keeps its key
        ids.append(engine.stdout.strip())
    return hashlib.sha1(" ".join(ids).encode()).hexdigest()[:12]


def commit_meta(rev, repo=ROOT, pr=None):
    out = git("log", "-1", "--format=%h%x00%cI%x00%s", rev, repo=repo).rstrip("\n").split("\0")
    return {"commit": sha12(rev, repo), "commit_date": out[1], "subject": out[2],
            "pr": pr or pr_of(out[2]), "content_key": content_key(rev, repo)}


# --------------------------------------------------------------------------
# documents
# --------------------------------------------------------------------------

def count_values(v):
    if isinstance(v, dict):
        return 1 + sum(count_values(x) for x in v.values())
    if isinstance(v, list):
        return 1 + sum(count_values(x) for x in v)
    return 1


def doc_identity(text):
    try:
        values = count_values(json.loads(text))
    except ValueError:
        values = 0
    return {"doc_sha": hashlib.sha1(text.encode()).hexdigest()[:12],
            "doc_bytes": len(text.encode()), "doc_values": values}


def panel_form(name, text, work):
    """`text` as a panel is sent it: scale, ticks and needle lowered by the library, as libdoc does for every other tool.

    The renderer reads only that form (an unlowered one is `partial`: a placeholder and a warning), so a tree document naming
    one is rendered lowered; any other text comes back as written."""
    sys.path[:0] = [str(ROOT / "lumilang")]
    import libdoc
    folder = work / "docs"
    folder.mkdir(exist_ok=True)
    source = folder / f"{name}.lumi.json"
    source.write_text(text)
    return libdoc.resolved_text(source)


def tree_doc(rev, name, repo=ROOT):
    """The document as the commit has it, or None when the commit has no such file."""
    for p in DOCS[name]:
        r = sh(["git", "show", f"{rev}:{p}"], cwd=repo)
        if r.returncode == 0:
            return r.stdout
        if p.startswith("lumilang/"):   # lumilang/ links into the engine submodule: read it at the engine commit rev pins
            pin = sh(["git", "rev-parse", f"{rev}:lumilang-engine"], cwd=repo)
            if pin.returncode == 0:
                shown = sh(["git", "show", f"{pin.stdout.strip()}:{p}"], cwd=Path(repo) / "lumilang-engine")
                if shown.returncode == 0:
                    return shown.stdout
    return None


# --------------------------------------------------------------------------
# reading what the renderer says
# --------------------------------------------------------------------------

def parse_output(text):
    mem, lumilang, widgets = {}, None, 0
    for line in text.splitlines():
        try:
            if line.startswith("@@MEM "):
                m = json.loads(line[6:])
                mem[m["tag"]] = m
            elif line.startswith("@@LUMILANG ") and lumilang is None:
                lumilang = json.loads(line[len("@@LUMILANG "):])
            elif line.startswith("@@W "):
                widgets += 1
        except ValueError:
            continue
    return mem, lumilang, widgets


def per(a, b):
    return "" if not a or not b else f"{a / b:.1f}"


def counters(mem, lumilang, widgets):
    o, d, b = mem["open"], mem.get("drawn"), mem.get("boot")
    n = {"pool_total": o["total"], "pool_used": o["used"],
         "pool_high_water": max(o["max_used"], d["max_used"] if d else 0),
         "nodes": lumilang.get("nodes", "") if lumilang else "", "widgets": widgets or "",
         "pool_per_widget": per(o["used"] - (b["used"] if b else 0), widgets)}
    if lumilang and "heap_live" in lumilang:
        n["heap_live"], n["heap_peak"] = lumilang["heap_live"], lumilang["heap_peak"]
    return n


def row_from_output(text, err=""):
    """(status, numbers) from one render's stdout; the status says what is missing."""
    mem, lumilang, widgets = parse_output(text)
    if lumilang is None and ("refusing" in err or "lumilang_load:" in err):
        return "refused", {}
    if lumilang is None and not mem:
        return "render_failed", {}
    if lumilang is not None and not lumilang.get("ok"):
        return "refused", {}
    if "open" not in mem:
        return "no_counters", {}
    n = counters(mem, lumilang, widgets)
    if lumilang is None:
        return "no_counters", n
    if lumilang.get("unknown_types") or lumilang.get("ignored_props") or lumilang.get("truncated"):
        return "partial", n
    return ("ok" if "heap_live" in n else "no_heap"), n


# --------------------------------------------------------------------------
# building a commit's renderer
# --------------------------------------------------------------------------

def lvgl_pin(rev, repo):
    r = sh(["git", "show", f"{rev}:panel/main/idf_component.yml"], cwd=repo)
    m = re.search(r'lvgl/lvgl:\s*"[~^]?(\d+\.\d+)', r.stdout) if r.returncode == 0 else None
    return m.group(1) if m else "9.4"


def lvgl_of(d):
    try:
        t = (Path(d) / "lv_version.h").read_text()
        return ".".join(re.search(rf"LVGL_VERSION_{k} (\d+)", t).group(1) for k in ("MAJOR", "MINOR"))
    except (OSError, AttributeError):
        return None


def lvgl_dir(ver, work, trust_env=False):
    env = os.environ.get("LVGL_DIR")
    if env and (lvgl_of(env) == ver or (trust_env and Path(env).is_dir())):
        return Path(env)
    d = work / f"lvgl-{ver}" / "lvgl"
    if not d.exists():
        url = f"https://github.com/lvgl/lvgl/archive/refs/tags/v{ver}.0.tar.gz"
        tmp = work / f"lvgl-{ver}.tgz"
        urllib.request.urlretrieve(url, tmp)
        with tarfile.open(tmp) as t:
            t.extractall(work / f"lvgl-{ver}")
        (work / f"lvgl-{ver}" / f"lvgl-{ver}.0").rename(d)
        tmp.unlink()
        for junk in ("demos", "docs", "examples", "tests", "scripts", "zephyr", "xmls", "env_support"):
            shutil.rmtree(d / junk, ignore_errors=True)
    return d


def wamr_dir():
    base = Path(os.environ.get("WAMR_HOST", "/opt/wamr"))
    return base / "ref" if (base / "ref" / "lib").is_dir() else base


def cjson_env(work):
    """An old commit's wasmsim.py looks for cJSON only under $IDF_PATH; point it at $CJSON_DIR when there is no IDF copy."""
    idf = Path(os.environ.get("IDF_PATH", "/nonexistent"))
    cj = os.environ.get("CJSON_DIR")
    if (idf / "components/json/cJSON/cJSON.c").exists() or not cj:
        return {}
    fake = work / "fakeidf"
    (fake / "components/json").mkdir(parents=True, exist_ok=True)
    link = fake / "components/json/cJSON"
    if not link.exists():
        link.symlink_to(cj)
    return {"IDF_PATH": str(fake)}


def runner(work):
    """Built from this tree's wasmrun.c once: an old commit's runner cannot load wasi-libc modules."""
    w = wamr_dir()
    lib = w / "lib" / "libvmlib.a"
    # keyed by source and runtime: a runner cached against another WAMR loads no module (#1418's render_failed)
    key = hashlib.sha256((ROOT / "tools/wasmsim/wasmrun.c").read_bytes() + str(lib.resolve()).encode()
                         + (lib.read_bytes() if lib.exists() else b"")).hexdigest()[:12]
    out = work / "bin" / f"wasmrun-{key}"
    if out.exists():
        return out
    out.parent.mkdir(exist_ok=True)
    r = sh([os.environ.get("HOSTCC", "cc"), "-O2", "-std=gnu17", "-o", str(out),
            str(ROOT / "tools/wasmsim/wasmrun.c"), f"-I{w}/include", f"{w}/lib/libvmlib.a",
            "-lpthread", "-lm"])
    if r.returncode:
        raise RuntimeError("runner did not build: " + r.stderr.strip()[-300:])
    return out


class Cache:
    """work/wasm/<sha>.wasm.gz and work/wasm/<sha>.json (how the build went)."""

    def __init__(self, work):
        self.dir = work / "wasm"
        self.dir.mkdir(exist_ok=True)

    def info(self, c):
        p = self.dir / f"{c}.json"
        return json.loads(p.read_text()) if p.exists() else None

    def wasm(self, c, scratch):
        gz = self.dir / f"{c}.wasm.gz"
        if not gz.exists():
            return None
        out = scratch / f"{c}.wasm"
        out.write_bytes(gzip.decompress(gz.read_bytes()))
        return out

    def put(self, c, info, wasm=None):
        if wasm:
            (self.dir / f"{c}.wasm.gz").write_bytes(gzip.compress(Path(wasm).read_bytes(), 6))
        (self.dir / f"{c}.json").write_text(json.dumps(info))


def checkout(rev, work, ver):
    """The worktree at rev, its build directory pointing at this LVGL version's."""
    wt = work / "wt"
    rev = git("rev-parse", rev + "^{commit}").strip()   # here, not in wt: wt's own HEAD is the last commit built
    if not wt.exists():
        git("worktree", "add", "--detach", str(wt), rev)
    else:
        git("checkout", "-q", "-f", "--detach", rev, repo=wt)
    git("clean", "-qfd", "-e", "tools/wasmsim/build", repo=wt)
    bd = work / f"build-{ver}"
    bd.mkdir(exist_ok=True)
    link = wt / "tools" / "wasmsim" / "build"
    if link.is_symlink():
        link.unlink()
    elif link.exists():
        shutil.rmtree(link)
    link.parent.mkdir(parents=True, exist_ok=True)
    link.symlink_to(bd)
    return wt


def build(rev, work, cache, here=False, log=print):
    """Cached build of rev: returns info {ok, lvgl, seconds, reason}. here: this checkout, in place."""
    c = sha12(rev)
    info = None if here else cache.info(c)
    if info:
        return info
    ver = lvgl_pin(rev, ROOT)
    t0 = time.time()
    wt = ROOT if here else checkout(rev, work, ver)
    ws = wt / "tools" / "wasmsim" / "wasmsim.py"
    env = dict(os.environ)
    if not here:   # this tree's wasmsim reads $CJSON_DIR; another -I path would rebuild the shared module (CI-12)
        env.update(cjson_env(work))
    fail = {"ok": False, "lvgl": ver, "seconds": 0, "reason": ""}
    try:
        env["LVGL_DIR"] = str(lvgl_dir(ver, work, trust_env=here))
    except Exception as e:
        return dict(fail, reason=f"LVGL {ver} unavailable: {e}")      # not cached: a blip must not condemn a commit
    if not ws.exists():
        info = dict(fail, reason="no wasm renderer (tools/wasmsim) yet")
    else:
        out = wt / "tools" / "wasmsim" / "build" / "render.wasm"
        out.unlink(missing_ok=True)
        log(f"build {c} (LVGL {ver}) ...")
        r = sh([sys.executable, str(ws), "build"], cwd=wt, env=env, timeout=1800)
        secs = round(time.time() - t0, 1)
        # the runner may fail on an old commit; the module is what counts
        tail = [ln for ln in (r.stdout + r.stderr).splitlines() if "error" in ln.lower()][:3]
        info = {"ok": True, "lvgl": ver, "seconds": secs, "reason": "", "path": str(out) if here else ""} if out.exists() \
            else dict(fail, seconds=secs, reason=" | ".join(tail)[:300] or "no render.wasm")
    if not here:
        cache.put(c, info, out if info["ok"] else None)
    return info


# --------------------------------------------------------------------------
# measuring
# --------------------------------------------------------------------------

def render(run, wasm, docdir, doc, board, environment=None):
    r = sh([str(run), "--dir", str(docdir), "--", str(wasm), "--size", board, "--doc", str(doc)],
           env=environment, timeout=120)
    status, nums = row_from_output(r.stdout, r.stderr)
    if status == "render_failed":
        print(f"memhistory: {board} rendered nothing (exit {r.returncode}): {r.stderr.strip()[-300:]}", file=sys.stderr)
    return status, nums


def environment_charged(run, wasm, fixtures):
    """The heap bytes a variable of the environment adds to a fixture's figures; None when a render counts none.

    A pod's environment names every Kubernetes service of its namespace, so a charge moves every figure with the cluster."""
    document = min(Path(fixtures).glob("*.lumi.json"))
    plain = {name: value for name, value in os.environ.items() if not name.startswith("LUMILANG_")}
    heaps = [render(run, wasm, document.parent, document, BOARDS[0], environment)[1].get("heap_live")
             for environment in (plain, dict(plain, LUMILANG_PROBE_SERVICE_HOST="0" * 400))]
    return None if None in heaps else heaps[1] - heaps[0]


def make_row(meta, doc, board, source, text, status, nums, lvgl, renderer="wasm32"):
    row = {k: "" for k in COLUMNS}
    row.update(meta)
    row.update(doc=doc, board=board, doc_source=source, status=status, renderer_build=renderer,
               lvgl=lvgl, tool_version=VERSION)
    if text is not None:
        row.update(doc_identity(text))
    row.update(nums)
    if row["heap_live"] != "" and row["doc_values"]:
        row["heap_per_value"] = per(int(row["heap_live"]), int(row["doc_values"]))
    return row


def render_docs(items, meta, wasm, lvgl, work, boards):
    """items: [(doc, source, text or None)] -> rows. A missing document is a row, not a hole."""
    run = runner(work)
    rows = []
    d = work / "docs"
    d.mkdir(exist_ok=True)
    for name, source, text in items:
        for b in boards:
            if text is None:
                rows.append(make_row(meta, name, b, source, None, "missing", {}, lvgl))
                continue
            f = d / "doc.json"
            f.write_text(text)
            status, nums = render(run, wasm, d, f, b)
            rows.append(make_row(meta, name, b, source, text, status, nums, lvgl))
    return rows


def fixture_items(fixtures):
    return [(p.name[:-len(".lumi.json")], "fixture", p.read_text())
            for p in sorted(Path(fixtures).glob("*.lumi.json"))] if fixtures else []


def lowered(name, text, work, current):
    """Only the commit this checkout is at is lowered: its library and lumilanglib are the ones that lower its documents."""
    return panel_form(name, text, work) if current and text is not None else text


def measure_commit(rev, work, cache, docs, boards, fixtures, here=False, log=print, pr=None):
    """Rows for one commit: tree documents, fixtures; a failed build is one row with doc=board=*."""
    meta = commit_meta(rev, pr=pr)
    info = build(rev, work, cache, here, log)
    if not info["ok"]:
        if info["reason"].startswith("LVGL"):
            raise RuntimeError(info["reason"])
        return [make_row(meta, "*", "*", "tree", None, "build_failed", {}, info["lvgl"])]
    wasm = Path(info["path"]) if here else cache.wasm(meta["commit"], work)
    items = [(name, "tree", lowered(name, tree_doc(rev, name), work, here or meta["commit"] == sha12("HEAD"))) for name in docs] + fixture_items(fixtures)
    try:
        return render_docs(items, meta, wasm, info["lvgl"], work, boards)
    finally:
        if not here:
            wasm.unlink(missing_ok=True)


def changed_docs(prow, crow):
    """Documents the earlier commit had that this one has differently and has no cross row for yet."""
    have = {(r["doc"], r["doc_sha"]) for r in crow if r["doc_source"] == "cross"}
    mine = {r["doc"]: r["doc_sha"] for r in crow if r["doc_source"] == "tree"}
    return {r["doc"] for r in prow if r["status"] in MEASURED and (r["doc"], r["doc_sha"]) not in have
            and mine.get(r["doc"]) not in (None, "", r["doc_sha"])}


def cross_items(prev_rev, prev_rows):
    """The previous commit's documents, to be drawn by this commit's renderer."""
    out = []
    for name in sorted({r["doc"] for r in prev_rows if r["doc_source"] == "tree"}):
        t = tree_doc(prev_rev, name)
        if t is not None:
            out.append((name, "cross", t))
    return out


# --------------------------------------------------------------------------
# the CSV
# --------------------------------------------------------------------------

def key(r):
    return (r["commit"], r["doc"], r["board"], r["doc_source"], r["doc_sha"], r["renderer_build"])


def mainline_rank(repo=ROOT):
    """commit -> position on the first-parent history of HEAD: the order commits happened in (dates can lie)."""
    out = sh(["git", "rev-list", "--first-parent", "--reverse", "HEAD"], cwd=repo).stdout.split()
    return {c[:12]: i for i, c in enumerate(out)}


class Store:
    def __init__(self, path, rank=None, columns=None, keyfn=None):
        self.path = Path(path)
        self.rank = rank or {}
        self.columns = columns or COLUMNS
        self.keyfn = keyfn or key
        self.rows = []
        if self.path.exists():
            with open(self.path, newline="") as f:
                self.rows = list(csv.DictReader(f))
        self.keys = {self.keyfn(r) for r in self.rows}

    def add(self, rows):
        """Append rows not already there; returns how many were new. Order is date, then arrival."""
        new = [r for r in rows if self.keyfn(r) not in self.keys]
        for r in new:
            self.keys.add(self.keyfn(r))
        self.rows += new
        # A commit off the mainline (a PR branch's, squashed away on merge) sits after the last mainline commit dated
        # at or before it, so a later mainline commit's rows stay the latest; with no mainline at all, the date orders.
        dated = sorted((row["commit_date"], self.rank[row["commit"]]) for row in self.rows if row["commit"] in self.rank)
        dates = [date for date, _ in dated]
        highest = list(itertools.accumulate((rank for _, rank in dated), max))

        def place(row):
            if row["commit"] in self.rank:
                return self.rank[row["commit"]]
            at = bisect.bisect_right(dates, row["commit_date"])
            return (highest[at - 1] if at else -1) + 0.5 if dated else float("inf")

        order = {}
        for row in self.rows:
            order.setdefault(row["commit"], (place(row), row["commit_date"], len(order)))
        self.rows.sort(key=lambda row: order[row["commit"]])
        return len(new)

    def save(self):
        self.path.parent.mkdir(parents=True, exist_ok=True)
        tmp = self.path.with_suffix(".tmp")
        with open(tmp, "w", newline="") as f:
            w = csv.DictWriter(f, self.columns, lineterminator="\n")
            w.writeheader()
            w.writerows({k: r.get(k, "") for k in self.columns} for r in self.rows)
        tmp.replace(self.path)

    def commits(self):
        return list(dict.fromkeys(r["commit"] for r in self.rows))

    def has_content(self, key, renderer="wasm32"):
        return any(r["content_key"] == key and r.get("renderer_build", renderer) == renderer for r in self.rows)

    def has(self, commit, renderer="wasm32"):
        return any(r["commit"] == commit and r.get("renderer_build", renderer) == renderer for r in self.rows)

    def at(self, commit, sources=("tree", "fixture")):
        return {(r["doc"], r["board"], r["doc_source"]): r for r in self.rows
                if r["commit"] == commit and r["doc_source"] in sources}


# --------------------------------------------------------------------------
# comparing, and bisecting
# --------------------------------------------------------------------------

def num(v):
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


def rows_differ(a, b, tol=TOLERANCE, metrics=METRICS):
    """a, b: {series: row}. True when a status changed or a metric moved by more than tol."""
    for k in set(a) | set(b):
        x, y = a.get(k), b.get(k)
        if x is None or y is None:
            continue
        if x["status"] != y["status"]:
            return True
        if x["status"] not in MEASURED:
            continue
        for m in metrics:
            p, q = num(x[m]), num(y[m])
            if p is None or q is None:
                continue
            if abs(p - q) / max(abs(p), abs(q), 1) > tol:
                return True
    return False


def attribute(differs, ensure, i, j, out):
    """i < j are measured and differ. Fills out with the adjacent pairs where the change happened.

    ensure(i, j) measures a commit strictly between them and returns its index, or None if none can be;
    a pair that cannot be narrowed (or whose halves each stay under tolerance) is reported as it is.
    """
    if j - i <= 1:
        out.append((i, j))
        return
    m = ensure(i, j)
    if m is None:
        out.append((i, j))
        return
    left, right = differs(i, m), differs(m, j)
    if left:
        attribute(differs, ensure, i, m, out)
    if right:
        attribute(differs, ensure, m, j, out)
    if not left and not right:
        out.append((i, j))


def candidates(lo, hi, repo=ROOT, paths=None):
    """First-parent commits after lo up to hi that touch a renderer input, oldest first."""
    out = git("rev-list", "--first-parent", "--reverse", f"{lo}..{hi}", "--", *(paths or INPUT_PATHS), repo=repo)
    return [sha12(c) for c in out.split()]


class Session:
    """Measures commits on demand into the store, remembering which would not build."""

    def __init__(self, a):
        self.a = a
        self.work = work_dir(a)
        self.cache = Cache(self.work)
        self.store = Store(a.csv, mainline_rank())
        self.docs = [d for d in a.docs.split(",") if d] if getattr(a, "docs", None) else list(DOCS)
        self.boards = a.boards.split(",") if getattr(a, "boards", None) else BOARDS
        fx = getattr(a, "fixtures", None)
        self.fixtures = Path(fx) if fx else (FIXTURES if FIXTURES.is_dir() else None)
        self.builds = 0
        self.build_seconds = 0.0

    def measure(self, rev, force=False):
        c = sha12(rev)
        if self.store.has(c) and not force:
            return self.store.at(c)
        cached = self.cache.info(c)
        rows = measure_commit(rev, self.work, self.cache, self.docs, self.boards, self.fixtures,
                              here=getattr(self.a, "here", False), log=self.log, pr=getattr(self.a, "pr", None))
        if not cached:
            self.builds += 1
            self.build_seconds += (self.cache.info(c) or {}).get("seconds", 0)
        self.keep(rows)
        return self.store.at(c)

    def keep(self, rows):
        self.add_cross(rows)
        self.store.add(rows)
        self.store.save()

    def log(self, msg):
        print(msg, file=sys.stderr, flush=True)

    def cross(self, p, c, crow):
        """Cross rows for commit c: the documents of the commit before it (p) that changed, on c's renderer."""
        prow = [r for r in self.store.rows if r["commit"] == p and r["doc_source"] == "tree"]
        want = changed_docs(prow, crow)
        items = [i for i in cross_items(p, prow) if i[0] in want]
        info = self.cache.info(c)
        if not items or not info or not info["ok"]:
            return []
        wasm = self.cache.wasm(c, self.work)
        try:
            return render_docs(items, {k: crow[0][k] for k in META},
                               wasm, info["lvgl"], self.work, self.boards)
        finally:
            Path(wasm).unlink(missing_ok=True)

    def add_cross(self, rows):
        mine = self.store.rank.get(rows[0]["commit"], float("inf"))
        before = [x for x in self.store.commits() if x != rows[0]["commit"] and self.store.rank.get(x, -1) < mine]
        if before:
            rows += self.cross(before[-1], rows[0]["commit"], rows)


def events(path=EVENTS_PATH):
    if not Path(path).exists():
        return []
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


# --------------------------------------------------------------------------
# commands
# --------------------------------------------------------------------------

def cmd_measure(a):
    s = Session(a)
    rows = measure_commit(a.commit, s.work, s.cache, s.docs, s.boards, s.fixtures, a.here, s.log)
    w = csv.DictWriter(sys.stdout, COLUMNS, lineterminator="\n")
    w.writeheader()
    w.writerows(rows)
    return 1 if rows[0]["status"] == "build_failed" else 0


def cmd_record(a):
    s = Session(a)
    meta = commit_meta(a.commit, pr=a.pr)
    c = meta["commit"]
    if a.baseline or not (s.store.has(c) or s.store.has_content(meta["content_key"])):
        rows = measure_commit(a.commit, s.work, s.cache, s.docs, s.boards, s.fixtures, a.here, s.log, a.pr)
    else:
        rows = []
    if rows and rows[0]["status"] == "build_failed":
        print(f"{c}: the renderer did not build; nothing recorded", file=sys.stderr)
        return 1
    if rows and not (s.store.has(c) or s.store.has_content(meta["content_key"])):
        s.keep(rows)
        print(f"{c}: {len(rows)} rows appended to {a.csv}")
    else:
        print(f"{c}: same renderer inputs as a recorded commit, no rows appended")
    if a.baseline:
        write_recorded(rows, c, a)
        print(f"baseline written to {a.baseline_file}")
    return 0


# --------------------------------------------------------------------------
# the ratchet: a committed baseline the renderer's cost may neither exceed nor undercut
# --------------------------------------------------------------------------

def figures(rows):
    """({series/metric: bytes}, {series: status}) of a commit's tree and fixture rows; missing documents are not asked."""
    out, bad = {}, {}
    for r in rows:
        if r["doc_source"] not in ("tree", "fixture") or r["doc"] == "*" or r["status"] == "missing":
            continue
        series = f"{r['doc']}{'~fixture' if r['doc_source'] == 'fixture' else ''}/{r['board']}"
        if r["status"] != "ok":
            bad[series] = r["status"]
            continue
        out.update({f"{series}/{m}": int(r[m]) for m in RATCHET})
    return out, bad


def ratchet(base, now, tol):
    """[(key, was, is, kind)] for what moved beyond max(abs, rel * was) either way, or appeared or vanished."""
    out = []
    for k in sorted(set(base) | set(now)):
        b, n = base.get(k), now.get(k)
        if b is None or n is None:
            out.append((k, b, n, "new" if b is None else "gone"))
            continue
        slack = max(tol["abs"], tol["rel"] * b)
        if abs(n - b) > slack:
            out.append((k, b, n, "regressed" if n > b else "improved"))
    return out


def write_document(doc, path):
    Path(path).write_text(json.dumps(doc, indent=1, sort_keys=True) + "\n")


def write_baseline(rows, commit, path):
    """Every figure of `rows` as the baseline, `measured_at` the commit (a full record)."""
    now, bad = figures(rows)
    if bad:
        raise SystemExit(f"cannot baseline: {bad}")
    write_document({"measured_at": commit, "tolerance": RATCHET_TOL, "figures": now}, path)


RAISES, SAVINGS = {"regressed", "new", "gone"}, {"improved"}   # what a pull request records, what the scheduled run records


def baseline_with(base, now, kinds):
    """`base` with the figures whose ratchet kind is in `kinds` taken from `now` ("gone" drops one). Every other figure, the
    tolerance and `measured_at` stay as they are, so two changes recording different figures touch different lines."""
    kept = dict(base["figures"])
    for key, _, is_, kind in ratchet(base["figures"], now, base["tolerance"]):
        if kind in kinds and is_ is None:
            del kept[key]
        elif kind in kinds:
            kept[key] = is_
    return dict(base, figures=kept)


def write_recorded(rows, commit, args):
    """`record --baseline`: what grew, appeared or vanished since the committed baseline; every figure with --all or when
    none is committed. A saving is not this change's to record: the scheduled run lowers it (`lower`)."""
    path = Path(args.baseline_file)
    if args.all or not path.exists():
        return write_baseline(rows, commit, path)
    now, bad = figures(rows)
    if bad:
        raise SystemExit(f"cannot baseline: {bad}")
    write_document(baseline_with(json.loads(path.read_text()), now, RAISES), path)


FIX = ("python3 tools/memhistory.py record --baseline && git add benchmarks/memory-baseline.json "
       "benchmarks/memory-history.csv  (commit both; the row carries this PR's number)")


def blocking(problems, bad):
    """What fails a check: a series not ok, a regression, a new or vanished figure; a saving only warns."""
    return list(bad) + [key for key, _, _, kind in problems if kind != "improved"]


def lowering(problems, bad):
    """True when HEAD only saves: a figure improved past its tolerance and nothing else moved or failed."""
    return not blocking(problems, bad) and bool(problems)


def measure_head(arguments):
    """(session, baseline, rows, figures, not-ok series, ratchet problems) of HEAD; None when the renderer did not build."""
    session = Session(arguments)
    base = json.loads(Path(arguments.baseline_file).read_text())
    rows = measure_commit("HEAD", session.work, session.cache, session.docs, session.boards, session.fixtures, True, session.log)
    if rows[0]["status"] == "build_failed":
        print(f"memhistory {arguments.cmd}: the wasm renderer did not build, so nothing was measured", file=sys.stderr)
        return None
    module = ROOT / "tools" / "wasmsim" / "build" / "render.wasm"
    charged = environment_charged(runner(session.work), module, session.fixtures) if session.fixtures else 0
    if charged:   # None: the fixture did not render, and its own row says so
        print(f"memhistory {arguments.cmd}: a variable of the environment adds {charged} B to a document's heap, so no figure "
              "holds; heap_mark() in plugin/host/render/host_render.c has to come after libc's copy", file=sys.stderr)
        return None
    now, bad = figures(rows)
    return session, base, rows, now, bad, ratchet(base["figures"], now, base["tolerance"])


def cmd_check(a):
    measured = measure_head(a)
    if measured is None:
        return 1
    _, base, _, now, bad, problems = measured
    for series, st in sorted(bad.items()):
        print(f"  {series}: {st}, not ok")
    for k, was, is_, kind in problems:
        if kind != "improved":
            pct = f" ({(is_ - was) / was * 100:+.1f}%)" if was and is_ is not None else ""
            print(f"  {k}: {kind}, baseline {was} now {is_}{pct}")
    if blocking(problems, bad):
        print("The renderer's cost moved from benchmarks/memory-baseline.json. A regression is a bug to fix; "
              "an intended change is recorded so the next one is held to it:\n  " + FIX)
        return 1
    saved = sum(kind == "improved" for _, _, _, kind in problems)
    print(f"memhistory check: {len(now)} figures within tolerance of the baseline (recorded in full at {base['measured_at']})"
          + (f"; {saved} improved, left for the scheduled run on main to record (`memhistory.py lower`)" if saved else ""))
    return 0


def lower_baseline(arguments):
    measured = measure_head(arguments)
    if measured is None:
        return 1
    session, base, rows, now, bad, problems = measured
    if not lowering(problems, bad):
        print("memhistory lower: nothing to lower, or a figure above the baseline that a person decides")
        return 0
    meta = commit_meta("HEAD")
    if not (session.store.has(meta["commit"]) or session.store.has_content(meta["content_key"])):
        session.keep(rows)
    write_document(baseline_with(base, now, SAVINGS), arguments.baseline_file)
    print(f"memhistory lower: {len(problems)} saving(s) written to {arguments.baseline_file}")
    return 0


def disagreements(base, rows):
    """The baseline figures the CSV's latest rows exceed past the tolerance, or have no row: a raise not recorded. A latest row
    below its figure is a saving, which the scheduled run records, so it is no disagreement."""
    last = {}
    for r in rows:
        if r["doc_source"] in ("tree", "fixture") and r["status"] == "ok":
            last[f"{r['doc']}{'~fixture' if r['doc_source'] == 'fixture' else ''}/{r['board']}"] = r
    latest = {f"{series}/{metric}": int(row[metric]) for series, row in last.items() for metric in RATCHET if row[metric] != ""}
    bad = []
    for figure, was, is_, kind in ratchet(base["figures"], latest, base.get("tolerance", RATCHET_TOL)):
        if kind in ("regressed", "gone"):
            bad.append(f"  {figure}: baseline {was}, latest CSV row {is_ if is_ is not None else 'none'}")
    return bad


def cmd_verify(a):
    """No build: the CSV and the baseline were updated together (the CSV's latest row per series is the baseline)."""
    base = json.loads(Path(a.baseline_file).read_text())
    bad = disagreements(base, Store(a.csv).rows)
    if bad:
        print("benchmarks/memory-baseline.json and memory-history.csv disagree:\n" + "\n".join(bad) + "\n  " + FIX)
        return 1
    print(f"memhistory verify: baseline and CSV agree on {len(base['figures'])} figures")
    return 0


def cmd_backfill(a):
    s = Session(a)
    hi = sha12(a.to)
    lo = a.start
    cands = ([sha12(lo)] if a.include_start else []) + candidates(lo, hi)
    cands = list(dict.fromkeys(cands))
    ev = {sha12(e["commit"]) for e in events() if e["commit"] and e["kind"] != "pending"}
    pick = {0, len(cands) - 1} | {i for i, c in enumerate(cands) if c in ev}
    pick |= set(range(0, len(cands), a.step))
    s.log(f"{len(cands)} candidate commits, coarse pass measures {len(pick)}")
    for i in sorted(pick):
        s.measure(cands[i])
    resolve(s, cands, a.tolerance)
    s.log(f"builds: {s.builds}, build time {s.build_seconds:.0f}s "
          f"({s.build_seconds / max(s.builds, 1):.1f}s each)")
    return 0


def resolve(s, cands, tol):
    """Bisect between every pair of measured neighbours that differ, until adjacent."""
    def get(i):
        return s.store.at(cands[i]) if s.store.has(cands[i]) else None

    def ok(i):
        r = get(i)
        return r and not any(x["status"] == "build_failed" for x in r.values())

    def differs(i, j):
        return rows_differ(get(i), get(j), tol)

    def ensure(i, j):
        mid = (i + j) // 2
        order = [mid] + [x for d in range(1, j - i) for x in (mid + d, mid - d) if i < x < j]
        for m in order:
            if not s.store.has(cands[m]):
                s.measure(cands[m])
            if ok(m):
                return m
        return None

    measured = [i for i in range(len(cands)) if ok(i)]
    out = []
    for i, j in zip(measured, measured[1:]):
        if differs(i, j):
            attribute(differs, ensure, i, j, out)
    return out


def cmd_bisect(a):
    s = Session(a)
    lo, hi = sha12(a.good), sha12(a.bad)
    cands = list(dict.fromkeys([lo] + candidates(lo, hi)))
    if cands[-1] != hi:
        cands.append(hi)
    s.measure(lo)
    s.measure(hi)
    metrics = [a.metric]
    pick = lambda i: next((r for k, r in s.store.at(cands[i]).items()                  # noqa: E731
                           if k[0] == a.doc and (a.board is None or k[1] == a.board)
                           and k[2] == "tree"), None)

    def differs(i, j):
        x, y = pick(i), pick(j)
        return bool(x and y and rows_differ({0: x}, {0: y}, 0, metrics))

    def ensure(i, j):
        for m in sorted(range(i + 1, j), key=lambda m: abs(m - (i + j) // 2)):
            if not s.store.has(cands[m]):
                s.measure(cands[m])
            if pick(m):
                return m
        return None

    out = []
    if differs(0, len(cands) - 1):
        attribute(differs, ensure, 0, len(cands) - 1, out)
    for i, j in out:
        x, y = pick(i), pick(j)
        meta = commit_meta(cands[j])
        adjacent = "" if j - i == 1 else f" (within {j - i} commits)"
        print(f"{meta['commit']} {meta['commit_date'][:10]} {a.metric} {x[a.metric]} -> {y[a.metric]}"
              f"  {meta['subject']}{adjacent}")
    if not out:
        print(f"{a.metric} of {a.doc} is the same at both ends")
    s.log(f"builds: {s.builds}")
    return 0


def cmd_crossfill(a):
    s = Session(a)
    s.store.rows = [r for r in s.store.rows if r["doc_source"] != "cross"]
    s.store.keys = {key(r) for r in s.store.rows}
    cs = s.store.commits()
    added = 0
    for p, c in zip(cs, cs[1:]):
        crow = [r for r in s.store.rows if r["commit"] == c]
        added += s.store.add(s.cross(p, c, crow))
    s.store.save()
    print(f"{added} cross rows added")
    return 0


# --------------------------------------------------------------------------
# report
# --------------------------------------------------------------------------

SPARK = "▁▂▃▄▅▆▇█"


def sparkline(vals):
    vals = [v for v in vals if v is not None]
    if not vals:
        return ""
    lo, hi = min(vals), max(vals)
    return "".join(SPARK[0 if hi == lo else int((v - lo) / (hi - lo) * 7)] for v in vals)


def series(rows, source="tree"):
    out = {}
    for r in rows:
        if r["doc_source"] == source and r["status"] in MEASURED:
            out.setdefault((r["doc"], r["board"]), []).append(r)
    return out


def changes(rows):
    """Every step between neighbouring measured rows of a series, with its cause."""
    cross = {(r["commit"], r["doc"], r["board"], r["doc_sha"]): r for r in rows if r["doc_source"] == "cross"}
    out = []
    for source in ("tree", "fixture"):
        for (doc, board), rs in series(rows, source).items():
            for x, y in zip(rs, rs[1:]):
                for m in ("pool_used", "heap_live"):
                    p, q = num(x[m]), num(y[m])
                    if p is None or q is None or p == q:
                        continue
                    cause = "renderer"
                    if source == "tree" and x["doc_sha"] != y["doc_sha"]:
                        z = cross.get((y["commit"], doc, board, x["doc_sha"]))
                        zq = num(z[m]) if z and z["status"] in MEASURED else None
                        if zq is None:
                            cause = "document or renderer (not separable)"
                        else:
                            dr, dd = zq - p, q - zq
                            cause = f"renderer {dr:+.0f}, document {dd:+.0f}"
                    out.append({"commit": y["commit"], "date": y["commit_date"][:10], "subject": y["subject"],
                                "doc": doc, "board": board, "source": source, "metric": m,
                                "before": p, "after": q, "delta": q - p, "cause": cause,
                                "range": y["commit"]})
    return out


def esc(s):
    return s.replace("|", "\\|")


def report(rows, top=25, board=None):
    board = board or BOARDS[0]
    out = ["| commit | date | doc | board | source | metric | before | after | delta | cause | title |",
           "|---|---|---|---|---|---|---|---|---|---|---|"]
    ch = sorted((c for c in changes(rows) if c["board"] == board), key=lambda c: -abs(c["delta"]))[:top]
    for c in ch:
        out.append(f"| {c['commit']} | {c['date']} | {c['doc']} | {c['board']} | {c['source']} | {c['metric']} "
                   f"| {c['before']:.0f} | {c['after']:.0f} | {c['delta']:+.0f} | {esc(c['cause'])} | {esc(c['subject'])} |")
    out += ["", "| series | board | metric | first | last | points | trend |", "|---|---|---|---|---|---|---|"]
    for source in ("tree", "fixture"):
        for (doc, b), rs in sorted(series(rows, source).items()):
            if b != board:
                continue
            for m in ("pool_used", "heap_live"):
                v = [num(r[m]) for r in rs]
                v = [x for x in v if x is not None]
                if v:
                    out.append(f"| {doc} ({source}) | {b} | {m} | {v[0]:.0f} | {v[-1]:.0f} | {len(v)} | `{sparkline(v)}` |")
    ev = events()
    if ev:
        out += ["", "| commit | kind | note |", "|---|---|---|"]
        out += [f"| {e['commit']} | {e['kind']} | {esc(e['note'])} |" for e in ev]
    return "\n".join(out) + "\n"


def cmd_report(a):
    text = report(Store(a.csv, mainline_rank()).rows, a.top, a.board)
    if a.out:
        Path(a.out).write_text(text)
    else:
        print(text)
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--csv", default=str(CSV_PATH))
    ap.add_argument("--baseline-file", default=str(BASELINE_PATH))
    ap.add_argument("--work", help="build and cache directory (default $MEMHISTORY_WORK or ~/.cache/memhistory)")
    ap.add_argument("--docs", help="comma list; default every document in DOCS")
    ap.add_argument("--boards", help=f"comma list of WxH; default {','.join(BOARDS)}")
    ap.add_argument("--fixtures", help=f"directory of *.lumi.json fixtures; default {FIXTURES.relative_to(ROOT)}")
    sub = ap.add_subparsers(dest="cmd", required=True)
    for n, fn in (("measure", cmd_measure), ("record", cmd_record)):
        p = sub.add_parser(n)
        p.add_argument("--commit", default="HEAD")
        p.add_argument("--here", action="store_true", help="build in this checkout, not a worktree")
        if n == "record":
            p.add_argument("--baseline", action="store_true", help="also record what grew, appeared or vanished in the committed baseline")
            p.add_argument("--all", action="store_true", help="with --baseline: every figure, savings and provenance included")
            p.add_argument("--pr", help="PR number for the row (default: the (#N) the title ends in)")
        p.set_defaults(fn=fn)
    for name, handler, help_text in (("check", cmd_check, "HEAD against the committed baseline"),
                                     ("lower", lower_baseline, "record HEAD when it only saves"),
                                     ("verify", cmd_verify, "the baseline covers the CSV's latest rows (no build)")):
        sub.add_parser(name, help=help_text).set_defaults(fn=handler, here=True)
    p = sub.add_parser("backfill")
    p.add_argument("--from", dest="start", required=True)
    p.add_argument("--to", default="HEAD")
    p.add_argument("--step", type=int, default=8, help="coarse pass: every Nth candidate commit")
    p.add_argument("--tolerance", type=float, default=TOLERANCE)
    p.add_argument("--include-start", action="store_true")
    p.set_defaults(fn=cmd_backfill, here=False)
    p = sub.add_parser("bisect")
    p.add_argument("doc")
    p.add_argument("metric", choices=METRICS)
    p.add_argument("good")
    p.add_argument("bad")
    p.add_argument("--board")
    p.set_defaults(fn=cmd_bisect, here=False)
    p = sub.add_parser("crossfill")
    p.set_defaults(fn=cmd_crossfill, here=False)
    p = sub.add_parser("report")
    p.add_argument("--top", type=int, default=25)
    p.add_argument("--board", help="the board the tables show (default the first)")
    p.add_argument("--out")
    p.set_defaults(fn=cmd_report)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
