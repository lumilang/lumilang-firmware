#!/usr/bin/env python3
"""benchtimeline - what a bench run sent to a board and what the board said back, and a watch for the board going silent.

    benchtimeline.py watch BOARD [--out FILE] [--seconds N] [--return-wait S]   listen to one board and write its timeline
    benchtimeline.py summary FILE                                               print the summary a timeline ended with

A Timeline holds its own broker connection that only subscribes (disp/<id>/dn/# and the board's up/ctrl, up/health, up/status, up/log): the board
is sent nothing for it and publishes nothing for it. One JSON line per event: start, command (time, topic, bytes, verb), answer (latency),
health (up_ms, reset reason, version, heap_int, heap_int_min), status (the board's online or last-will offline), fault (a crash record),
broker (this tool's own connection lost or back), retained (what the broker replayed on subscribing, never counted as live), silent, return, summary.
Silent: nothing live (an answer, a health report, an online) for max(10 s, 2.5 health intervals), the interval measured from the gaps between the board's own
reports arriving (150 s at mqtt-link's 60 s default). Then the tool stops sending (`halted`), keeps listening, and records the reset reason, uptime and crash
record when the board returns, or that it did not within the return wait. The board has no reboot counter: a restart is an up_ms that falls.
A driver that sends by another route (a deploy subprocess) checks `halted` first; a framebench.Board does it in ask(). A command's text is kept only for the verbs in HEAD_VERBS; any other line is a size and a hash, so a setup line never reaches the file. @req MEA-19
"""
import argparse
import datetime
import hashlib
import json
import os
import statistics
import sys
import threading
import time
from pathlib import Path

DEFAULT_INTERVAL_SECONDS = 60.0   # mqtt-link's MQTT_LINK_HEALTH_S until the board's own reports say otherwise
WINDOW_INTERVALS = 2.5
WINDOW_FLOOR_SECONDS = 10.0
RETURN_WAIT_SECONDS = 900.0
FAULT_WAIT_SECONDS = 30.0   # crash_report publishes after the broker answers, so after the first health
GROUP_GAP_SECONDS = 2.0
OWN_STAMP_SECONDS = 5.0
HEAD_VERBS = frozenset("ALIVE HEALTH MEM INFO TREE FOLLOW FRAME FSTATE PIE PLUGLIST DEBUG NEXTAPP RESTART CRASH".split())
RESET_NAMES = ("unknown", "poweron", "external", "software", "panic", "int_wdt", "task_wdt", "wdt", "deepsleep", "brownout", "sdio", "usb", "jtag",
               "efuse", "pwr_glitch", "cpu_lockup")
HEALTH_KEYS = ("up_ms", "reset", "version", "heap_int", "heap_int_min", "heap", "heap_min")
SUBSCRIBED = ("dn/#", "up/ctrl", "up/health", "up/status", "up/log")


def stamp(seconds):
    return datetime.datetime.fromtimestamp(seconds, datetime.timezone.utc).strftime("%H:%M:%S.%f")[:-3] + "Z"


def reset_name(code):
    return RESET_NAMES[code] if isinstance(code, int) and 0 <= code < len(RESET_NAMES) else str(code)


class Timeline:
    """The run's record and the silence watch; `hear` and `tick` take the time so a test can drive them."""

    def __init__(self, path, board, dial=None, now=None):
        self.path = Path(path)
        self.board = board
        self.dial = dial
        self.lock = threading.RLock()
        self.begin = now or time.time()
        self.last_live = self.begin
        self.interval = DEFAULT_INTERVAL_SECONDS
        self.health_gaps = []
        self.health_at = None
        self.up_ms = None
        self.heap_int_min = None
        self.heap_int_min_lowest = None
        self.pending = []   # [verb, time] of each command no answer has closed
        self.last_command = None   # (time, text)
        self.own = []   # (leaf, payload, time) of what this tool sent, to tell its echo from another sender's line
        self.group = None
        self.latencies = []
        self.counts = {"commands": 0, "by_tool": 0, "answers": 0, "unmatched": 0, "health": 0, "reboots": 0, "logs": 0}
        self.silent = None   # {"since", "declared", "text"} once the board has gone quiet
        self.heard = False
        self.returned_at = None
        self.return_text = None
        self.fault_seen = None
        self.health_after = False
        self.halted = False
        self.deaf = False   # the listener's own connection is down: what it did not hear says nothing about the board
        self.stopping = threading.Event()
        self.thread = None
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.sink = open(self.path, "w")
        self.write("start", self.begin, board=board, window_s=self.window(), window_rule=f"max({WINDOW_FLOOR_SECONDS:g} s, {WINDOW_INTERVALS} health intervals)")

    # ------------------------------------------------------------------------------------------ the file

    def write(self, kind, now, **fields):
        with self.lock:
            self.sink.write(json.dumps({"t": stamp(now), "s": round(now - self.begin, 3), "ev": kind, **fields}, separators=(",", ":")) + "\n")
            self.sink.flush()

    def window(self):
        return max(WINDOW_FLOOR_SECONDS, WINDOW_INTERVALS * self.interval)

    # ------------------------------------------------------------------------------------------ what is heard

    def hear(self, now, leaf, payload, retained=False):
        """One message of the board's topic subtree (`leaf` is what follows disp/<id>/)."""
        with self.lock:
            if retained:
                self.write("retained", now, leaf=leaf, bytes=len(payload), **(self.health_fields(payload) if leaf == "up/health" else {}))
                return
            if not (leaf.startswith("dn/") and self.group and self.group["leaf"] == leaf):
                self.flush_group()
            if leaf.startswith("dn/"):
                self.hear_command(now, leaf, payload)
            elif leaf == "up/ctrl":
                self.hear_answer(now, payload)
            elif leaf == "up/health":
                self.hear_health(now, payload)
            elif leaf == "up/status":
                text = payload.decode(errors="replace").strip()[:40]
                self.write("status", now, state=text)
                if text.startswith("online"):
                    self.live(now, "status")
            elif leaf == "up/log":
                if b"fault:" in payload:
                    line = payload.decode(errors="replace")
                    self.fault_seen = line[line.index("fault:"):][:400]
                    self.write("fault", now, record=self.fault_seen)
                else:
                    self.counts["logs"] += 1

    def sent(self, now, leaf, payload):
        """This tool's own command, stamped at the moment it is published."""
        with self.lock:
            self.own.append((leaf, payload, now))
            self.record_command(now, leaf, payload, "tool")

    def hear_command(self, now, leaf, payload):
        self.own = [item for item in self.own if now - item[2] < OWN_STAMP_SECONDS]
        for item in self.own:
            if item[0] == leaf and item[1] == payload:
                self.own.remove(item)
                return
        if leaf == "dn/ctrl":
            self.record_command(now, leaf, payload, "other")
        elif self.group and self.group["leaf"] == leaf and now - self.group["last"] < GROUP_GAP_SECONDS:
            self.group.update(last=now, count=self.group["count"] + 1, bytes=self.group["bytes"] + len(payload))
        else:
            self.group = {"leaf": leaf, "first": now, "last": now, "count": 1, "bytes": len(payload)}

    def flush_group(self):
        group, self.group = self.group, None
        if group:
            self.counts["commands"] += group["count"]
            self.last_command = (group["last"], f"{group['leaf']} x{group['count']}")
            self.write("command", group["first"], src="other", leaf=group["leaf"], count=group["count"], bytes=group["bytes"], to_s=round(group["last"] - self.begin, 3))

    def record_command(self, now, leaf, payload, source):
        line = payload.decode(errors="replace") if leaf == "dn/ctrl" else ""
        verb = line.split(None, 1)[0].upper() if line.strip() else ""
        fields = {"src": source, "leaf": leaf, "bytes": len(payload), "sha": hashlib.sha256(payload).hexdigest()[:8]}
        if verb:
            fields["verb"] = verb
            if verb in HEAD_VERBS:
                fields["head"] = line[:80]
            self.pending.append([verb, now])
        self.counts["commands"] += 1
        self.counts["by_tool"] += source == "tool"
        self.last_command = (now, verb or leaf)
        self.write("command", now, **fields)

    def hear_answer(self, now, payload):
        line = payload.decode(errors="replace")
        self.live(now, "ctrl")
        if not self.pending:   # the rest of a many-line answer
            self.counts["unmatched"] += 1
            return
        verb, sent_at = self.pending.pop(0)   # a bench asks one thing at a time: the first line back answers the oldest command
        milliseconds = round((now - sent_at) * 1000.0, 1)
        self.latencies.append(milliseconds)
        self.counts["answers"] += 1
        self.write("answer", now, verb=verb, ms=milliseconds, head=line[:100])

    @staticmethod
    def health_fields(payload):
        try:
            report = json.loads(payload)
        except ValueError:
            report = None
        if not isinstance(report, dict):
            return {"unreadable": payload[:60].decode(errors="replace")}
        fields = {key: report[key] for key in HEALTH_KEYS if key in report}
        if "fault" in report:
            fields["fault"] = json.dumps(report["fault"], separators=(",", ":"))[:300]
        return fields

    def hear_health(self, now, payload):
        fields = self.health_fields(payload)
        up_ms = fields.get("up_ms")
        restarted = isinstance(up_ms, int) and self.up_ms is not None and up_ms + 1000 < self.up_ms
        self.learn_interval(now)
        if isinstance(up_ms, int):
            self.up_ms = up_ms
        self.counts["reboots"] += restarted
        self.counts["health"] += 1
        low = fields.get("heap_int_min")
        if isinstance(low, int):
            self.heap_int_min = low
            self.heap_int_min_lowest = low if self.heap_int_min_lowest is None else min(self.heap_int_min_lowest, low)
        if "fault" in fields:
            self.fault_seen = fields["fault"]
        self.write("health", now, **({"reset_name": reset_name(fields["reset"])} if "reset" in fields else {}), **fields, **({"restarted": True} if restarted else {}))
        self.live(now, "health")
        if self.returned_at is not None:
            self.health_after = True
            self.return_text = self.describe_return(fields, restarted)

    def learn_interval(self, now):
        """The health interval, as the median of the last three gaps between reports arriving: wall time, which is what a silence is counted in."""
        if self.health_at is not None:
            self.health_gaps = (self.health_gaps + [now - self.health_at])[-3:]
            self.interval = max(1.0, statistics.median(self.health_gaps))
        self.health_at = now

    def describe_return(self, fields, restarted):
        up_ms = fields.get("up_ms")
        fell = restarted or (isinstance(up_ms, int) and up_ms < (self.silent["up_ms"] or 0))
        return (f"board returned at {stamp(self.returned_at)} after {self.returned_at - self.silent['since']:.0f} s silent: reset {reset_name(fields.get('reset'))}"
                f" ({fields.get('reset')}), up_ms {up_ms}, version {fields.get('version')}, {'restarted' if fell else 'did not restart'}")

    def live(self, now, source):
        self.heard = True
        self.last_live = now
        if self.silent and self.returned_at is None:
            self.returned_at = now
            self.write("return", now, source=source, silent_for_s=round(now - self.silent["since"], 1))

    def tick(self, now):
        """Declare the silence when nothing live has arrived within the window; true on the call that does."""
        with self.lock:
            if self.group and now - self.group["last"] >= GROUP_GAP_SECONDS:
                self.flush_group()
            if self.silent or self.deaf or now - self.last_live <= self.window():
                return False
            since = self.last_live
            last = self.last_command
            where = f"last command {last[1]} at T{last[0] - since:+.1f} s" if last else "no command sent"
            low = f"last heap_int_min {self.heap_int_min} B" if self.heap_int_min is not None else "no heap_int_min seen"
            text = f"board silent since {stamp(since)} (nothing live for {now - since:.0f} s, window {self.window():.0f} s), {where}, {low}"
            self.silent = {"since": since, "declared": now, "text": text, "up_ms": self.up_ms}
            self.halted = True
            self.write("silent", now, since=stamp(since), text=text, window_s=self.window(), last_command=last[1] if last else None,
                       last_command_at_s=round(last[0] - since, 1) if last else None, heap_int_min=self.heap_int_min, up_ms=self.up_ms)
            return True

    # ------------------------------------------------------------------------------------------ the listener

    def start(self):
        self.deaf = True
        self.thread = threading.Thread(target=self.listen, daemon=True)
        self.thread.start()

    def listen(self):
        connection = None
        while not self.stopping.is_set():
            try:
                if connection is None:
                    connection = self.dial()
                    connection.subscribe(*(f"disp/{self.board}/{leaf}" for leaf in SUBSCRIBED))
                    now = time.time()
                    self.write("broker", now, state="connected")
                    with self.lock:
                        self.deaf = False
                        self.health_at = None
                        if not self.silent:
                            self.last_live = now   # the gap in our own hearing is not the board's
                for topic, payload, retained in connection.pump(0.2, flags=True):
                    self.hear(time.time(), topic.split("/", 2)[2], payload, bool(retained))
                self.tick(time.time())
            except (Exception, SystemExit) as why:   # otaflash.Conn exits when the broker closes it; a watch that died silently would read as a quiet board
                self.write("broker", time.time(), state="lost", why=f"{type(why).__name__} {why}"[:80])
                self.deaf = True
                connection = None
                self.stopping.wait(2.0)
        if connection:
            connection.close()

    # ------------------------------------------------------------------------------------------ the end

    def waiting(self, return_wait, fault_wait, now):
        if self.deaf or not self.heard:   # nothing to wait for from a board that was never there
            return False
        if self.silent is None:
            return bool(self.pending) and self.last_live < self.pending[0][1]   # a command nothing live followed: wait for an answer or the silence
        if self.returned_at is None:
            return now - self.silent["declared"] < return_wait
        return now - self.returned_at < fault_wait and not (self.fault_seen and self.health_after)

    def finish(self, return_wait=RETURN_WAIT_SECONDS, fault_wait=FAULT_WAIT_SECONDS):
        """Stop listening once an unanswered command is settled and, after a silence, the board has returned with its crash record or the wait is over."""
        try:
            while True:
                with self.lock:
                    if not self.waiting(return_wait, fault_wait, time.time()):
                        break
                time.sleep(0.1)
        finally:
            self.stopping.set()
            if self.thread:
                self.thread.join(2.0)   # the listener writes under the lock: it must be done before the file closes
            with self.lock:
                self.flush_group()
                lines = self.summary_lines(return_wait)
                self.write("summary", time.time(), silent=bool(self.silent), returned=self.returned_at is not None, lines=lines)
                self.sink.close()
        return lines

    def summary_lines(self, return_wait):
        counts = self.counts
        speed = (f"answer latency median {statistics.median(self.latencies):.1f} ms, max {max(self.latencies):.1f} ms" if self.latencies else "no answer timed")
        lines = [f"timeline {self.path}: {counts['commands']} commands ({counts['by_tool']} by this tool), {counts['answers']} answered, {len(self.pending)} unanswered; {speed}",
                 f"health: {counts['health']} reports, interval {self.interval:.0f} s, window {self.window():.0f} s, lowest heap_int_min {self.heap_int_min_lowest} B, "
                 f"last up_ms {self.up_ms}, restarts seen {counts['reboots']}"]
        if self.silent:
            lines.append(self.silent["text"])
            lines.append(self.return_text or (f"board returned at {stamp(self.returned_at)} (no health report yet)" if self.returned_at
                                              else f"board did not return within {return_wait:.0f} s of the silence being declared"))
            if self.returned_at:
                lines.append(f"crash record: {self.fault_seen or 'none seen'}")
        else:
            lines.append("the board never went silent" if not self.deaf else "the board never went silent where this tool could hear")
        if not self.heard:
            lines.append("no message from the board was heard during the run")
        if self.deaf:
            lines.append("this tool's own connection to the broker was down at the end: the timeline has a gap")
        return lines


def dial_broker(device, path):
    """A Timeline on the lab's broker (MQTT_HOST, MQTT_PORT, MQTT_USERNAME, MQTT_PASSWORD from the environment), listening."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import otaflash

    def dial():
        return otaflash.Conn(otaflash.env("MQTT_HOST"), int(os.environ.get("MQTT_PORT", "1883")), otaflash.env("MQTT_USERNAME"),
                             otaflash.env("MQTT_PASSWORD"), "benchtimeline-%d" % (os.getpid() % 100000))
    timeline = Timeline(path, device, dial)
    timeline.start()
    return timeline


def watch(arguments):
    timeline = dial_broker(arguments.board, arguments.out)
    end = time.time() + arguments.seconds if arguments.seconds else None
    try:
        while end is None or time.time() < end:
            time.sleep(0.5)
    except KeyboardInterrupt:
        pass
    print("\n".join(timeline.finish(arguments.return_wait)))
    return 1 if timeline.silent else 0


def summary(arguments):
    last = [json.loads(line) for line in Path(arguments.file).read_text().splitlines() if line.startswith("{")][-1]
    if last.get("ev") != "summary":
        print(f"{arguments.file}: the run did not end (no summary line)", file=sys.stderr)
        return 1
    print("\n".join(last["lines"]))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    verbs = parser.add_subparsers(dest="command", required=True)
    watcher = verbs.add_parser("watch", help="listen to one board and write its timeline")
    watcher.add_argument("board", help="the board's id on the broker (disp/<id>/...)")
    watcher.add_argument("--out", default="timeline.jsonl")
    watcher.add_argument("--seconds", type=float, default=0, help="stop after this long (0: until Ctrl-C)")
    watcher.add_argument("--return-wait", type=float, default=RETURN_WAIT_SECONDS, help="after a silence, how long to wait for the board")
    printer = verbs.add_parser("summary", help="print the summary a finished timeline ends with")
    printer.add_argument("file")
    arguments = parser.parse_args(argv)
    return {"watch": watch, "summary": summary}[arguments.command](arguments)


if __name__ == "__main__":
    sys.exit(main())
