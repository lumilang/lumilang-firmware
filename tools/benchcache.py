#!/usr/bin/env python3
"""benchcache - measured rows kept by the content they were measured from, in one store every lab mounts. @req MEA-21

    benchcache.py status [--verbose]   the store: entries, bytes, deny rules and tools whose cache is off
    benchcache.py clear-alarm TOOL     turn TOOL's cache back on once the key that missed an input is fixed; deny rules stay
    benchcache.py deny FIELD=VALUE...  never serve an entry whose manifest has these values (dotted fields: inputs.scripts=...)
    benchcache.py prune [--bytes N]    move the least recently used entries to the trash until at most N bytes remain

The measuring tools (lvbase make/compare, benchset bench/profile/replay/variants, pixelbench run) call `Cache.measured` per
row. A row's key has two parts. Its family, the full sha256 of the declared inputs as canonical JSON: the binary's digest,
the exact command, environment and working directory, the shared objects the binary loads, the host CPU's flags, the
scripts that read the figures, valgrind's or QEMU's own files; for a build, the tracked tree as `git write-tree` of a
temporary index holding the working tree's tracked files (uncommitted edits included, docs/ and requirements/ left out) and
the build's environment. Its reads: every file the run opened that the family does not already pin (tracked or not, ignored,
in a submodule, under docs/ or requirements/, or outside the tree, and a file it looked for and did not find), recorded by
tools/benchcache_reads.c; a file the run wrote before it read it is an output. A row is stored only when two fresh runs of one key gave identical figures with status ok, and never
rewritten. One hit in 20, and the first hit measured on another lab kind or host, is measured again; a difference turns the
tool's cache off, denies the family and the differing manifest fields, and prints an alarm naming both runs.
Store: $BENCH_CACHE_DIR, else /root/.ccache/benchcache (the compiler cache volume every lab mounts).
"""
import argparse
import atexit
import datetime
import hashlib
import json
import os
import platform
import random
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

VERSION = 1
HERE = Path(__file__).resolve().parent
TRACER_SOURCE = HERE / "benchcache_reads.c"
DEFAULT_STORE = "/root/.ccache/benchcache"
STORE_BYTES = 2 << 30
PRUNE_EVERY_SECONDS = 3600
TRASH_GRACE_SECONDS = 86400
VERIFY_SHARE = 1 / 20
# Not hashed as reads: the toolchain and the shared objects enter the family by version and digest instead.
SYSTEM_PREFIXES = ("/usr/", "/lib/", "/lib64/", "/etc/", "/proc/", "/sys/", "/dev/", "/run/", "/root/.ccache/")
# This file and the read tracer: an entry a tracer recorded before a fix to it is not read by the fixed one.
SCRIPT = hashlib.sha256(Path(__file__).read_bytes() + TRACER_SOURCE.read_bytes()).hexdigest()
# Names that differ between two labs and that no build or render reads (`git grep` finds no reader): kubernetes' service
# links, the shell's own; LAB_NAME counts by presence alone (plugc.py turns the tree dump on in any lab).
VOLATILE_NAME = re.compile(r"^(HOSTNAME|PWD|OLDPWD|SHLVL|_|BASH_FUNC_.*|[A-Z0-9_]+_(SERVICE_HOST|SERVICE_PORT(_[A-Z0-9_]+)?|PORT(_\d+_(TCP|UDP)(_(ADDR|PORT|PROTO))?)?))$")
LOADER = "/lib64/ld-linux-x86-64.so.2"


class Unkeyed(Exception):
    """A run whose inputs the key cannot establish: it is measured, never stored."""


def utc_now():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def lab_name():
    return os.environ.get("LAB_NAME") or socket.gethostname()


def digest_text(value):
    """The sha256 of VALUE as canonical JSON."""
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


FILE_DIGESTS = {}
FILE_DIGESTS_LOCK = threading.Lock()


def file_digest(path):
    """sha256 of a file's bytes, remembered while its inode, size, modification and change times stay."""
    information = os.stat(path)
    stamp = (str(path), information.st_ino, information.st_size, information.st_mtime_ns, information.st_ctime_ns)
    with FILE_DIGESTS_LOCK:
        if stamp in FILE_DIGESTS:
            return FILE_DIGESTS[stamp]
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    with FILE_DIGESTS_LOCK:
        FILE_DIGESTS[stamp] = digest.hexdigest()
    return FILE_DIGESTS[stamp]


def tool_digest(*paths):
    """One hash of the scripts that turn a run's output into figures."""
    return digest_text([SCRIPT] + [file_digest(path) for path in paths])


def environment_digest(environment):
    """A hash of the environment a build or an unmeasured run sees, less the names that differ between labs and nothing reads."""
    kept = {name: ("set" if name == "LAB_NAME" else value) for name, value in environment.items() if not VOLATILE_NAME.match(name)}
    return digest_text(kept)


def binary_digest(binaries, name):
    """The digest of one built binary: a lazy build's recorded one, else the file's."""
    return binaries.digest(name) if hasattr(binaries, "digest") else file_digest(binaries[name])


def command_version(command):
    try:
        ran = subprocess.run(command, capture_output=True, text=True, timeout=60, check=False)
    except OSError:
        return None
    said = (ran.stdout or ran.stderr).strip()
    first = said.splitlines()[0] if said else None
    return first if not ran.returncode else f"{first} (exit {ran.returncode})"


# ---------------------------------------------------------------- the host a row runs on

def cpu_flags():
    """The host CPU's model and feature flags: valgrind's guest model and glibc's ifunc picks follow them."""
    try:
        text = Path("/proc/cpuinfo").read_text()
    except OSError:
        return platform.machine()
    model = next((line.split(":", 1)[1].strip() for line in text.splitlines() if line.startswith("model name")), "")
    flags = next((line.split(":", 1)[1].split() for line in text.splitlines() if line.startswith("flags")), [])
    return digest_text([platform.machine(), model, sorted(flags)])


LIBRARIES = {}


def libraries(binary):
    """{shared object: digest} of what the loader maps for BINARY (memcpy and malloc are counted in its Ir)."""
    path = str(Path(binary).resolve())
    remembered = (path, file_digest(path)) if os.path.isfile(path) else None
    if remembered in LIBRARIES:
        return LIBRARIES[remembered]
    found = {}
    if os.path.exists(LOADER):
        listed = subprocess.run([LOADER, "--list", path], capture_output=True, text=True, check=False)
        if listed.returncode:
            found[f"{LOADER} --list {path} failed with {listed.returncode}"] = "unlisted"   # a static or foreign binary: keyed as such
        for line in listed.stdout.splitlines() if not listed.returncode else []:
            match = re.search(r"(?:=>\s*)?(/\S+)\s+\(0x", line)
            if match and os.path.isfile(match.group(1)):
                found[match.group(1)] = file_digest(match.group(1))
    if remembered:
        LIBRARIES[remembered] = found
    return found


def platform_digest(binaries, name):
    """This host's bytes of the shared objects binary NAME loads (a lazy build names their paths) and the CPU's flags."""
    paths = binaries.library_paths(name) if hasattr(binaries, "library_paths") else list(libraries(binaries[name]))
    return digest_text({"libraries": {path: file_digest(path) if os.path.isfile(path) else "absent" for path in paths}, "cpu": cpu_flags()})


def valgrind_files():
    """The digests of valgrind's launcher, its callgrind tool and preloads, and callgrind_annotate."""
    launcher = shutil.which("valgrind")
    annotate = shutil.which("callgrind_annotate")
    tools = sorted(Path("/usr/libexec/valgrind").glob("*callgrind*")) + sorted(Path("/usr/libexec/valgrind").glob("vgpreload_core*"))
    return digest_text({str(path): file_digest(path) for path in [launcher, annotate, *tools] if path and os.path.isfile(path)})


def site():
    """Where a run is made, beyond its key: an entry measured on another lab kind, image or host is measured again once."""
    return {"lab_kind": os.environ.get("LAB_KIND"), "image": os.environ.get("LAB_IMAGE_KIND"), "kernel": platform.release(),
            "cpu": cpu_flags(), "glibc": "-".join(platform.libc_ver())}


# ---------------------------------------------------------------- the tracked tree

BUILD_UNPINNED = ("docs", "requirements")   # prose no build compiles; a build that reads one of them still keys on it


def tracked_tree(tree, unpinned=(), commit=None):
    """(the git tree of TREE's tracked files as they are on disk, uncommitted edits and deletions included, or of COMMIT; the
    set of tracked paths). Files of a submodule and the directories UNPINNED are not tracked here: they count as reads."""
    tree = Path(tree)
    index = Path(subprocess.run(["git", "-C", str(tree), "rev-parse", "--path-format=absolute", "--git-path", "index"],
                                capture_output=True, text=True, check=True).stdout.strip())
    with tempfile.TemporaryDirectory() as scratch:
        temporary = Path(scratch) / "index"
        environment = dict(os.environ, GIT_INDEX_FILE=str(temporary))
        if index.is_file() and commit is None:
            shutil.copyfile(index, temporary)
        else:
            subprocess.run(["git", "-C", str(tree), "read-tree", commit or "HEAD"], env=environment, check=True, capture_output=True)
        if commit is None:
            subprocess.run(["git", "-C", str(tree), "add", "-u"], env=environment, check=True, capture_output=True)
        if unpinned:
            subprocess.run(["git", "-C", str(tree), "rm", "-r", "-q", "-f", "--cached", "--ignore-unmatch", "--", *unpinned],
                           env=environment, check=True, capture_output=True)
        written = subprocess.run(["git", "-C", str(tree), "write-tree"], env=environment, check=True, capture_output=True, text=True)
        listed = subprocess.run(["git", "-C", str(tree), "ls-files", "-z", "--cached", "-s"], env=environment, check=True,
                                capture_output=True, text=True)
    paths = set()
    for record in listed.stdout.split("\0"):
        if record:
            mode, _, rest = record.partition(" ")
            if mode != "160000":
                paths.add(rest.split("\t", 1)[1])
    return written.stdout.strip(), paths


# ---------------------------------------------------------------- the read trace

TRACER_LOCK = threading.Lock()


def tracer_library(store):
    """The read tracer, compiled once per source and compiler into the store (or a temp directory without one)."""
    source = TRACER_SOURCE.read_bytes()
    compiler = command_version(["cc", "--version"]) or "cc"
    directory = (store / "tracer") if store else Path(tempfile.gettempdir()) / f"benchcache-tracer-{os.getuid()}"
    library = directory / f"reads-{digest_text([source.hex(), compiler])[:32]}.so"
    with TRACER_LOCK:
        if not library.is_file():
            directory.mkdir(parents=True, exist_ok=True)
            scratch = library.with_name(f"{library.name}.{os.getpid()}.{threading.get_ident()}")
            built = subprocess.run(["cc", "-shared", "-fPIC", "-O2", "-o", str(scratch), str(TRACER_SOURCE), "-ldl"],
                                   capture_output=True, text=True, check=False)
            if built.returncode:
                raise Unkeyed(f"the read tracer did not build: {built.stderr[-300:]}")
            os.replace(scratch, library)
    return library


class Trace:
    """One traced run: the environment that turns the tracer on, and the inputs it recorded."""

    def __init__(self, library):
        handle, name = tempfile.mkstemp(prefix="benchcache-trace-")
        os.close(handle)
        self.path = Path(name)
        self.bytecode_directory = tempfile.mkdtemp(prefix="benchcache-pycache-")
        # a fresh bytecode cache: a .pyc an earlier run left is derived from tracked source, not an input
        self.environment = {"LD_PRELOAD": str(library), "BENCH_CACHE_TRACE": str(self.path), "PYTHONPYCACHEPREFIX": self.bytecode_directory}

    def events(self):
        """[(kind, normalised path)] in the order the runs opened them."""
        found = []
        for line in self.path.read_text(errors="replace").splitlines():
            if len(line) > 2 and line[1] == " ":
                found.append((line[0], os.path.normpath(line[2:])))
        return found

    def close(self):
        self.path.unlink(missing_ok=True)
        shutil.rmtree(self.bytecode_directory, ignore_errors=True)


def parents(path):
    return [str(parent) for parent in Path(path).parents]


def first_events(events):
    """({path: what the run did with it first: R read, E found, A not found, output}, paths written, paths removed)."""
    first, written, removed = {}, set(), set()
    for kind, path in events:
        if kind in "DM":
            removed.add(path)   # a directory the run made counts as its own, as a file it removed does
            continue
        if kind == "W":
            written.add(path)
        if first.get(path) == "E" and kind == "R":
            first[path] = "R"   # looked up, then read: its bytes count
        first.setdefault(path, "output" if kind == "W" else kind)
    return first, written, removed


def recorded_state(path, kind, written, removed):
    """What a read PATH must still be for a hit: its digest, "present" or "absent"; None for the run's own scratch."""
    exists = os.path.exists(path)
    if kind == "A":
        if exists and path in written:
            return None   # looked for, then made by the run
        if exists:
            raise Unkeyed(f"{path} was missing when the run looked for it and is there now")
        return "absent"
    if not exists:
        if path in written or path in removed or any(parent in removed for parent in parents(path)):
            return None   # made or removed by the run
        raise Unkeyed(f"{path} was there when the run looked for it and is gone")
    return "present" if kind == "E" else file_digest(path)


TREE_MARK = "<tree>/"


def not_an_input(path, removed):
    """A system file, a directory, or a file inside a directory the run made or removed."""
    return path.startswith(SYSTEM_PREFIXES) or os.path.isdir(path) or any(parent in removed for parent in parents(path))


def inputs_of(events, tree, tracked, declared):
    """{path: sha256, "present" or "absent"} of the files a run read or looked up that the family does not pin: not tracked in
    TREE (when TRACKED names its files), not DECLARED, not a system file, and not written by the run before it read them (a
    file rewritten by another process while the run read it still counts: its bytes are hashed). A path inside TREE is written `<tree>/...`: a worktree of another commit at a path of the same
    length shares the row. Raises Unkeyed when a read file is gone, or a missing one appeared and the run did not make it."""
    root = str(Path(tree).resolve()) + "/" if tree else None
    first, written, removed = first_events(events)
    reads = {}
    for path, kind in first.items():
        pinned = path in declared or (root and path.startswith(root) and path[len(root):] in tracked)
        if kind == "output" or pinned or not_an_input(path, removed):
            continue
        state = recorded_state(path, kind, written, removed)
        if state is not None:
            reads[TREE_MARK + path[len(root):] if root and path.startswith(root) else path] = state
    return reads


def reads_hold(reads, tree=None):
    """Whether every recorded input is as it was, `<tree>/` read as TREE."""
    root = str(Path(tree).resolve()) + "/" if tree else None
    for path, digest in reads.items():
        if path.startswith(TREE_MARK):
            if not root:
                return False
            path = root + path[len(TREE_MARK):]
        try:
            now = ("absent" if not os.path.exists(path) else "present" if digest == "present" else
                   file_digest(path) if not os.path.isdir(path) else "directory")
        except OSError:
            return False
        if now != digest:
            return False
    return True


# ---------------------------------------------------------------- the cost of a run

METER = threading.local()
NESTING = threading.local()   # the trace environment of the row this thread measures now, if any


def run(command, directory, environment, timeout=3600, text=True):
    """subprocess.run with the process' own CPU seconds (user + system, its waited children included) added to this thread's
    meter: a stored row carries what measuring it cost."""
    process = subprocess.Popen(command, cwd=directory, env=environment, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               stdin=subprocess.DEVNULL, text=text, errors="replace" if text else None)
    collected = {}

    def drain(name, stream):
        collected[name] = stream.read()
    readers = [threading.Thread(target=drain, args=(name, stream)) for name, stream in (("out", process.stdout), ("err", process.stderr))]
    for reader in readers:
        reader.start()
    expired = threading.Event()

    def expire():
        expired.set()
        process.kill()
    timer = threading.Timer(timeout, expire)
    timer.start()
    try:
        _, status, usage = os.wait4(process.pid, 0)
    finally:
        timer.cancel()
    process.returncode = os.waitstatus_to_exitcode(status)
    for reader in readers:
        reader.join()
    add_cost(usage.ru_utime + usage.ru_stime)
    if expired.is_set():
        raise subprocess.TimeoutExpired(command, timeout)
    return subprocess.CompletedProcess(command, process.returncode, collected.get("out"), collected.get("err"))


def meter():
    return getattr(METER, "seconds", 0.0)


def add_cost(seconds):
    """CPU seconds of a run for this thread's meter (run() adds its own; a caller that ran a process itself adds them here)."""
    METER.seconds = meter() + seconds


class MeteredSubprocess:
    """Stands in for the `subprocess` module of a tree's own tool (corpus_parity): its run() is metered and carries the trace of
    the row this thread measures."""
    TimeoutExpired = subprocess.TimeoutExpired
    CalledProcessError = subprocess.CalledProcessError

    def __getattr__(self, name):
        return getattr(subprocess, name)

    def run(self, command, capture_output=False, text=False, timeout=None, cwd=None, check=False, env=None, **_):  # namecheck: ok subprocess.run's own keywords
        environment = dict(env or os.environ, **(getattr(NESTING, "environment", None) or {}))
        ran = run(command, cwd, environment, timeout or 3600, text=text)
        if check and ran.returncode:
            raise subprocess.CalledProcessError(ran.returncode, command, ran.stdout, ran.stderr)
        return ran


# ---------------------------------------------------------------- the store

def store_root():
    """The store's directory, or None when there is no volume to keep it on."""
    configured = os.environ.get("BENCH_CACHE_DIR")
    base = Path(configured) if configured else Path(DEFAULT_STORE)
    try:
        mounted = base.parent.is_dir()
    except PermissionError:   # /root of a machine this user is not root on
        mounted = False
    if not configured and not mounted:
        return None
    return base / f"v{VERSION}"


def sealed(value):
    """VALUE with a sha256 of its body: a truncated or edited entry reads as a miss."""
    return dict(value, checksum=digest_text(value))


def unsealed(record):
    """The body of a sealed record, or None when its checksum does not hold."""
    if not isinstance(record, dict) or "checksum" not in record:
        return None
    body = {key: value for key, value in record.items() if key != "checksum"}
    return body if digest_text(body) == record["checksum"] else None


def publish(path, value, replace):
    """Write PATH from a synced file of its own: by link, so the first writer wins (False when PATH existed), or by rename."""
    path.parent.mkdir(parents=True, exist_ok=True)
    scratch = path.with_name(f".{path.name}.{os.getpid()}.{threading.get_ident()}")
    with open(scratch, "w") as handle:
        handle.write(json.dumps(value, sort_keys=True))
        handle.flush()
        os.fsync(handle.fileno())
    try:
        if replace:
            os.replace(scratch, path)
        else:
            os.link(scratch, path)
    except FileExistsError:
        return False
    finally:
        scratch.unlink(missing_ok=True)
    directory = os.open(path.parent, os.O_RDONLY)
    try:
        os.fsync(directory)
    finally:
        os.close(directory)
    return True


def write_once(path, value):
    """Publish an immutable record; an existing PATH is never replaced. False when it already existed."""
    return False if path.exists() else publish(path, value, replace=False)


def write_over(path, value):
    publish(path, value, replace=True)


def read_json(path):
    try:
        return json.loads(path.read_text())
    except (OSError, ValueError):
        return None


def entry_files(store):
    return list((store / "rows").rglob("*.json")) if (store / "rows").is_dir() else []


def field(record, dotted):
    for part in dotted.split("."):
        if not isinstance(record, dict) or part not in record:
            return None
        record = record[part]
    return record


def prune(store, limit=STORE_BYTES):
    """Move entries and candidates to the trash, least recently used first (a hit touches its entry), until at most LIMIT bytes
    remain; empty the trash of what lay there a day (a reader that listed a moved entry finds no file and misses)."""
    trash = store / "trash"
    for path in trash.glob("*.json") if trash.is_dir() else []:
        if time.time() - path.stat().st_mtime > TRASH_GRACE_SECONDS:
            path.unlink(missing_ok=True)
    sized = []
    for part in ("rows", "candidates"):
        for path in (store / part).rglob("*.json") if (store / part).is_dir() else []:
            try:
                information = path.stat()
            except FileNotFoundError:
                continue
            sized.append((information.st_mtime, information.st_size, path))
    total = sum(size for _, size, _ in sized)
    dropped = 0
    trash.mkdir(parents=True, exist_ok=True)
    for _, size, path in sorted(sized):
        if total <= limit:
            break
        try:
            os.replace(path, trash / f"{path.parent.name}-{path.name}")
            os.utime(trash / f"{path.parent.name}-{path.name}")
        except FileNotFoundError:
            continue
        total -= size
        dropped += 1
    return dropped, total


class Cache:
    """One tool's view of the store for one invocation, with its counts."""

    def __init__(self, tool, enabled=True, store=None, verify_share=None, quiet=False):
        self.tool = tool
        self.store = store if store is not None else store_root()
        share = os.environ.get("BENCH_CACHE_VERIFY")
        self.verify_share = verify_share if verify_share is not None else float(share) if share else VERIFY_SHARE
        self.lock = threading.Lock()
        self.counts = {"hits": 0, "misses": 0, "verified": 0, "fresh": 0, "stored": 0, "saved": 0.0, "checking": 0.0}
        self.why_off = None if enabled else "--no-cache"
        self.quiet = quiet
        if self.store is None and not self.why_off:
            self.why_off = f"no store: {DEFAULT_STORE} has no volume here and BENCH_CACHE_DIR is not set"
        disabled = unsealed(read_json(self.store / "disabled" / f"{tool}.json")) if self.store and not self.why_off else None
        if disabled:
            self.why_off = f"turned off by the alarm of {disabled['made']}: {disabled['why']}"
        if self.why_off and not quiet and enabled:
            print(f"benchcache {tool}: cache off ({self.why_off}); every row is measured fresh", file=sys.stderr)
        self.tracked = {}
        self.here = site()
        self.sites_checked = set()

    @property
    def enabled(self):
        return self.why_off is None

    def say(self, text):
        if not self.quiet:
            print(text, file=sys.stderr, flush=True)

    def tree_inputs(self, tree):
        """(git tree of TREE's tracked files as on disk, the tracked paths), once per tree in this invocation."""
        key = str(Path(tree).resolve())
        if key not in self.tracked:
            self.tracked[key] = tracked_tree(tree, BUILD_UNPINNED)
        return self.tracked[key]

    def full_inputs(self, inputs, tree=None, pin_tree=False):
        """INPUTS with the length of the working directory's path (it moves Ir); for a build, the path itself (a binary may carry
        it) and the tracked tree."""
        if tree is not None:
            inputs = dict(inputs, directory_length=len(str(Path(tree).resolve())))
        if pin_tree:
            inputs = dict(inputs, directory=str(Path(tree).resolve()), tracked_tree=self.tree_inputs(tree)[0])
        return inputs

    def family_key(self, kind, inputs):
        return digest_text({"version": VERSION, "script": SCRIPT, "tool": self.tool, "kind": kind, "inputs": inputs})

    def family_directory(self, part, family):
        return self.store / part / family[:2] / family

    def deny_rules(self):
        return [rule for rule in (read_json(self.store / "deny.json") or []) if isinstance(rule, dict)]

    def denied(self, entry, rules):
        return any(all(field(entry, name) == value for name, value in rule.items()) for rule in rules)

    def lookup(self, family, tree=None):
        """The newest stored entry of FAMILY whose checksum, key and recorded inputs (in TREE) hold and no deny rule matches, or
        None."""
        directory = self.family_directory("rows", family)
        rules = self.deny_rules()
        found = []
        for path in directory.glob("*.json") if directory.is_dir() else []:
            entry = unsealed(read_json(path))
            if entry and entry.get("family") == family and not self.denied(entry, rules) and reads_hold(entry["reads"], tree):
                found.append((entry, path))
        if not found:
            return None
        entry, path = max(found, key=lambda pair: pair[0]["made"])
        try:
            os.utime(path)
        except OSError:
            pass
        return entry

    def alarm(self, family, label, entry, figures):
        """Turn the tool off and deny the family and every entry sharing a site field that differs between the two runs."""
        why = (f"{label}: a stored row (measured {entry.get('made')} in {entry.get('lab')}, key {family[:12]}) differs from a "
               f"fresh run of the same key: its key misses an input")
        record = sealed({"made": utc_now(), "lab": lab_name(), "why": why, "family": family, "stored": entry, "fresh": figures,
                         "site": self.here})
        rules = self.deny_rules() + [{"family": family}]
        rules += [{f"site.{name}": value} for name, value in (entry.get("site") or {}).items() if value != self.here.get(name)]
        write_over(self.store / "deny.json", rules)
        write_over(self.store / "disabled" / f"{self.tool}.json", record)
        self.why_off = f"the alarm just raised: {why}"
        print(f"benchcache ALARM {self.tool}: {why}. Its cache is off and the key denied; fix the key, then clear the alarm.",
              file=sys.stderr, flush=True)

    def measured(self, kind, label, inputs, measure, tree=None, pin_tree=False, declared=(), traced=None, keep=None):
        """The figures of one row: stored ones when the key hits, else MEASURE(environment) run fresh.

        INPUTS: the declared inputs (JSON, or a function giving them, called only when the cache is on); TREE: the working
        directory of the run (it joins the inputs); PIN_TREE: a build, whose family pins TREE's tracked files by their git
        tree (a row hashes each file it read instead, so a change to files it did not read still hits); DECLARED: paths the inputs pin already (binaries by digest); MEASURE: called with
        the environment additions of a traced run, returns the figures; TRACED: when tracing would change the figures
        (callgrind's Ir), a separate run called with that environment to record the reads; KEEP: whether figures may be
        stored (default: status ok). A row measured inside another row's measurement is not looked up: the outer row's
        trace records its reads."""
        keep = keep or (lambda figures: isinstance(figures, dict) and figures.get("status") == "ok")
        outer = getattr(NESTING, "environment", None)
        if outer is not None:
            return measure(outer)
        if not self.enabled:
            return self.fresh(measure, {})
        inputs = self.full_inputs(inputs() if callable(inputs) else inputs, tree, pin_tree)
        family = self.family_key(kind, inputs)
        entry = self.lookup(family, tree)
        if entry and not self.must_verify(entry):
            with self.lock:
                self.counts["hits"] += 1
                self.counts["saved"] += entry.get("cost_seconds", 0.0)
            self.say(f"from the cache: {label}: measured {entry['made']} in {entry['lab']}, key {family[:12]}")
            return entry["figures"]
        if entry:
            before = meter()
            figures = self.fresh(measure, {})
            with self.lock:
                self.counts["checking"] += meter() - before
            if figures == entry["figures"]:
                with self.lock:
                    self.counts["verified"] += 1
                self.say(f"benchcache {self.tool}: {label}: hit measured again, identical (key {family[:12]})")
            else:
                self.alarm(family, label, entry, figures)
            return figures
        with self.lock:
            self.counts["misses"] += 1
        return self.measure_and_keep(kind, label, inputs, family, measure, tree, pin_tree, declared, traced, keep)

    def must_verify(self, entry):
        """A sample of hits, and the first hit of an entry measured on another site, are measured again."""
        other = digest_text(entry.get("site"))
        if entry.get("site") != self.here and other not in self.sites_checked:
            self.sites_checked.add(other)
            return True
        return random.random() < self.verify_share

    def fresh(self, measure, environment):
        NESTING.environment = environment
        try:
            figures = measure(environment)
        finally:
            NESTING.environment = None
        with self.lock:
            self.counts["fresh"] += 1
        return figures

    def measure_and_keep(self, kind, label, inputs, family, measure, tree, pin_tree, declared, traced, keep):
        try:
            trace = Trace(tracer_library(self.store))
        except Unkeyed as why:
            self.say(f"benchcache {self.tool}: {label}: {why}; measured fresh, not stored")
            return self.fresh(measure, {})
        try:
            before = meter()
            figures = self.fresh(measure, {} if traced else trace.environment)
            cost = meter() - before
            if not keep(figures):
                return figures
            if traced:
                traced(trace.environment)
            tracked = self.tree_inputs(tree)[1] if pin_tree else set()
            declared_paths = {os.path.normpath(str(Path(path).resolve())) for path in declared}
            reads = inputs_of(trace.events(), tree, tracked, declared_paths)
        except Unkeyed as why:
            self.say(f"benchcache {self.tool}: {label}: {why}; not stored")
            return figures
        finally:
            trace.close()
        self.keep(kind, label, inputs, family, reads, figures, cost)
        return figures

    def keep(self, kind, label, inputs, family, reads, figures, cost):
        """A first run leaves a candidate; a second run of the same key and reads with the same figures stores the entry, holding
        both runs' reads (a scratch name one run looked for in vain is another's)."""
        reads_digest = digest_text({path: state for path, state in reads.items() if state != "absent"})
        candidate_path = self.family_directory("candidates", family) / f"{reads_digest}.json"
        record = {"family": family, "kind": kind, "label": label, "tool": self.tool, "inputs": inputs, "reads": reads,
                  "reads_digest": reads_digest, "figures": figures, "made": utc_now(), "lab": lab_name(), "site": self.here,
                  "cost_seconds": round(cost, 3)}
        candidate = unsealed(read_json(candidate_path))
        if candidate is None or candidate.get("figures") != figures or candidate.get("site") != self.here:
            if candidate is not None and candidate.get("figures") != figures:
                earlier = candidate.get("figures") if isinstance(candidate.get("figures"), dict) else {}
                fields = sorted(name for name in set(earlier) | set(figures) if earlier.get(name) != figures.get(name))
                self.say(f"benchcache {self.tool}: {label}: two fresh runs of key {family[:12]} differ in {', '.join(fields[:5])}; not stored")
            write_over(candidate_path, sealed(record))
            return
        record["reads"] = {**candidate["reads"], **reads}
        record["runs"] = [{"made": candidate["made"], "lab": candidate["lab"]}, {"made": record["made"], "lab": record["lab"]}]
        record["cost_seconds"] = max(record["cost_seconds"], candidate.get("cost_seconds", 0.0))
        path = self.family_directory("rows", family) / f"{reads_digest}.json"
        if write_once(path, sealed(record)):
            with self.lock:
                self.counts["stored"] += 1
        else:
            existing = unsealed(read_json(path))
            if existing and existing["figures"] != figures:
                self.say(f"benchcache {self.tool}: {label}: CONFLICT: an entry of key {family[:12]} holds other figures; kept as it was")
        candidate_path.unlink(missing_ok=True)

    def summary(self):
        counts = self.counts
        lookups = counts["hits"] + counts["misses"] + counts["verified"]
        found = counts["hits"] + counts["verified"]
        rate = f"{100.0 * found / lookups:.1f} % of {lookups} lookups found in the store" if lookups else "no lookups"
        state = f"cache off ({self.why_off})" if self.why_off else "cache on"
        return (f"benchcache {self.tool}: {state}; {counts['hits']} hits, {counts['misses']} misses, {counts['verified']} verified hits, "
                f"{counts['fresh']} rows measured fresh, {counts['stored']} stored; hit rate {rate}; "
                f"{counts['saved']:,.1f} CPU-s saved (the stored runs' own cost), {counts['checking']:,.1f} CPU-s measuring hits again")

    def finish(self):
        """Print the summary, and prune the store at most once an hour."""
        if not self.quiet:
            print(self.summary(), file=sys.stderr, flush=True)
        if self.store and self.store.is_dir():
            stamp = self.store / "pruned"
            if not stamp.exists() or time.time() - stamp.stat().st_mtime > PRUNE_EVERY_SECONDS:
                stamp.touch()
                prune(self.store)


def tool_cache(tool, enabled=True):
    """The cache of one tool invocation; its summary prints when the process exits."""
    cache = Cache(tool, enabled)
    atexit.register(cache.finish)
    return cache


# ---------------------------------------------------------------- the command line

def command_status(options):
    store = options.store
    if store is None or not store.is_dir():
        print(f"benchcache: no store at {store}")
        return 0
    entries = entry_files(store)
    size = sum(path.stat().st_size for path in entries)
    print(f"benchcache: {store}: {len(entries)} entries, {size:,} B (bound {STORE_BYTES:,} B)")
    for rule in read_json(store / "deny.json") or []:
        print(f"  deny {rule}")
    for path in sorted((store / "disabled").glob("*.json")) if (store / "disabled").is_dir() else []:
        record = read_json(path) or {}
        print(f"  off {path.stem}: {record.get('made')} in {record.get('lab')}: {record.get('why')}")
        if options.verbose:
            print(json.dumps({"stored": record.get("stored"), "fresh": record.get("fresh")}, indent=1, sort_keys=True))
    return 0


def command_clear_alarm(options):
    path = options.store / "disabled" / f"{options.tool}.json"
    if not path.is_file():
        print(f"benchcache: {options.tool}'s cache is not turned off")
        return 1
    path.unlink()
    print(f"benchcache: {options.tool}'s cache is on again; the deny rules stay")
    return 0


def command_deny(options):
    rule = dict(pair.split("=", 1) for pair in options.rule)
    rules = (read_json(options.store / "deny.json") or []) + [rule]
    write_over(options.store / "deny.json", rules)
    print(f"benchcache: entries matching {rule} are no longer served")
    return 0


def command_prune(options):
    dropped, total = prune(options.store, options.bytes)
    print(f"benchcache: moved {dropped} files to the trash; {total:,} B remain")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--store", help="the store's directory (default: $BENCH_CACHE_DIR, else " + DEFAULT_STORE + ")")
    commands = parser.add_subparsers(dest="command", required=True)
    status = commands.add_parser("status", help="entries, bytes, deny rules, tools turned off")
    status.add_argument("--verbose", action="store_true", help="also print both runs of each alarm")
    clear = commands.add_parser("clear-alarm", help="turn a tool's cache back on")
    clear.add_argument("tool")
    deny = commands.add_parser("deny", help="never serve entries whose manifest fields have these values")
    deny.add_argument("rule", nargs="+", metavar="FIELD=VALUE")
    pruning = commands.add_parser("prune", help="move least recently used entries to the trash")
    pruning.add_argument("--bytes", type=int, default=STORE_BYTES)
    options = parser.parse_args(argv)
    options.store = Path(options.store) / f"v{VERSION}" if options.store else store_root()
    return {"status": command_status, "clear-alarm": command_clear_alarm, "deny": command_deny,
            "prune": command_prune}[options.command](options)


if __name__ == "__main__":
    sys.exit(main())
