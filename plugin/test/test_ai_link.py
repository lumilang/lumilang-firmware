"""test_ai_link - the panel's side of vectors/mcp-session.json (SEC-45): test_ai_panel.py builds test_ai_link.c with link.c and calls check().

This file plays the service with lumilang-interfaces/tools/mcppanel.py, the contract's own steps, so nothing of link.c judges itself.
"""
import importlib.util
import json
import subprocess

import host_crypto

START = 1799000000


class Wrong(Exception):
    pass


class Panel:
    """link.c in a process of its own, and the service it talks to."""

    def __init__(self, tool, values, binary):
        self.tool, self.values = tool, values
        self.link, self.mcp = bytes.fromhex(tool.scalar("link")), bytes.fromhex(tool.scalar("mcp"))
        self.prologue = tool.prologue_text("service", "panel", "pairing")
        self.now, self.up, self.came, self.kept, self.sessions, self.open = START, False, [], {}, {}, []
        self.process = subprocess.Popen([str(binary)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.tell("link", self.link.hex())
        self.tell("mcp", tool.x25519_public(self.mcp).hex())
        self.tell("prologue", self.prologue.hex())
        self.tell("now", self.now)

    def tell(self, word, value=""):
        self.process.stdin.write(f"{word} {value}\n")
        self.process.stdin.flush()
        while not (line := self.process.stdout.readline()).startswith("ready"):
            if not line:
                raise Wrong(f"it ended at {word}")
            what, _, rest = line.strip().partition(" ")
            if what == "over":
                self.open.clear()
            elif what == "asked":
                self.asked = rest.split()[:2]
            elif what == "proved":
                self.proved = int(rest)
            elif what == "said":
                self.said = rest
            else:
                self.came.append(bytes.fromhex(rest))
        self.step, self.holds, self.clock_wrong = map(int, line.split()[1:])

    def connect(self):
        self.up = True
        self.tell("up")

    def take(self, message):
        self.asked = None
        self.tell("take", message.hex())
        if self.asked:
            kind, number = self.asked
            if kind == "screen":
                self.open.append(number)
            self.tell("say", f'{"asking" if kind == "screen" else "answer"} {{"re":{number}}}')

    def wait(self, seconds):
        self.now += seconds
        self.tell("wait", seconds)

    def sent(self, kind, name, more):
        """The next thing the panel sent is this."""
        if not self.came:
            raise Wrong(f"no {kind}")
        message = self.came.pop(0)
        if kind == "hello":
            if message[:2] != self.tool.HELLO:
                raise Wrong("not a hello")
            payload, _ = self.tool.hello_take(self.prologue, self.mcp, self.tool.x25519_public(self.link), message[2:])
            said = json.loads(payload)
            if said != {"at": said["at"], "max": 100000} or not 0 <= self.now - said["at"] <= 2 or any(   # each wait is a second longer than its value
                    one["hello"] == message for one in self.sessions.values()):
                raise Wrong(f"hello says {payload}, or was sent before")
            self.sessions[name] = {"hello": message, "next": 0, "last": -1}
            return
        session = self.sessions[name]
        got = self.tool.parts_take(bytes.fromhex(session["up"]), 8192, [(self.now, message)])
        if len(got) != 1 or got[0]["kind"] != kind or got[0]["number"] <= session["last"]:
            raise Wrong(f"{got} for {kind} in {name}")
        session["last"] = got[0]["number"]
        if "re" in more and json.loads(bytes.fromhex(got[0]["payload"])) != {"re": self.kept[more["re"]][1]}:
            raise Wrong(f"{kind} answers another message")

    def made(self, kind, name, more):
        """What the service sends, in parts, and its number."""
        if kind == "call":
            return [b"\x03\x04"], None
        session = self.sessions[name]
        if kind == "welcome":
            payload = json.dumps({"no": more["no"]} if "no" in more else {}).encode()
            made = self.tool.welcome_make(self.prologue, self.mcp, self.tool.x25519_public(self.link), bytes.fromhex(self.tool.scalar(f"service {name}")), session["hello"][2:], payload)
            session.update(up=made["up"], down=made["down"])
            return [self.tool.WELCOME + bytes.fromhex(made["noise"])], None
        number, payload = session["next"], "x" * 5000 if more.get("parts") else "{}"
        parts = self.tool.message_parts(bytes.fromhex(session["down"]), number, 4096, self.now + 60, kind, payload)
        session["next"] += len(parts)
        return parts, number

    def step_do(self, step):
        do, *rest = step
        if do == ">":
            if not self.up:
                self.connect()
            self.sent(rest[0], rest[1], rest[-1] if isinstance(rest[-1], dict) else {})
            return
        if do in ("ask", "end", "open", "back") or do in ("restart", "lost") and rest[0] == "service":   # these happen in the service alone
            return
        if self.came:
            raise Wrong(f"it sent {len(self.came)} more than it should, before {step}: {self.came[0][:12].hex()}")
        does = {"<": self.receive, "start": self.connect, "wait": self.wait_named, "deliver": self.deliver, "forge": self.forge, "cut": self.cut,
                "bytes": self.receive_bytes, "restart": self.restart, "lost": self.restart, "number": self.number, "press": self.press}
        if do not in does:
            raise Wrong(f"unknown step {do}")
        does[do](*rest)

    def receive(self, kind, *rest):
        more = rest[-1] if rest and isinstance(rest[-1], dict) else {}
        parts, number = self.made(kind, rest[0] if rest else None, more)
        for name in ("held", "name"):
            if name in more:
                self.kept[more[name]] = parts, number
        if "held" not in more:
            for part in parts:
                self.take(part)

    def wait_named(self, name):
        value = self.values[name]
        self.wait((value[0] if isinstance(value, list) else value) + 1)

    def deliver(self, name, only=None):
        for at, part in enumerate(self.kept[name][0] if name in self.kept else []):   # else the panel sent it, and the service kept it back
            if only in (None, at):
                self.take(part)

    def forge(self, name):
        for part in self.kept[name][0]:
            self.take(part[:-1] + bytes([part[-1] ^ 1]))

    def cut(self, name, count):
        for part in self.kept[name][0]:
            self.take(part[:count])

    def receive_bytes(self, _, text):
        self.take(bytes.fromhex(text))

    def restart(self, _):
        self.tell("down")
        self.wait(self.values["reconnect_first_s"])
        self.connect()

    def number(self, end, name, value):
        if end == ">":
            self.tell("number", value)
            self.sessions[name]["last"] = value - 1
        else:
            self.sessions[name]["next"] = value

    def press(self):
        for number in self.open:
            self.tell("say", f'answer {{"re":{number}}}')
        self.open.clear()

    def end(self):
        if self.came:
            raise Wrong(f"it sent {len(self.came)} more than it should")
        if self.holds:
            raise Wrong("it holds memory while nothing comes")
        self.process.stdin.close()
        if self.process.wait():
            raise Wrong("it ended badly")


OPEN = [[">", "hello", "A"], ["<", "welcome", "A"], [">", "status", "A"], ["<", "heard", "A"]]


def steps(panel, rows):
    for row in rows:
        panel.step_do(row)


def without_time(panel):
    panel.tell("now", 0)
    panel.connect()
    panel.wait(500)
    if panel.came:
        raise Wrong("a hello without network time")
    panel.now = START
    panel.tell("now", START)
    panel.wait(1)
    steps(panel, OPEN)


def retries(panel):
    steps(panel, [["start"], [">", "hello", "0"]])
    for at, seconds in enumerate([5, 10, 20, 40, 60, 60]):
        panel.wait(seconds - 1)
        if panel.came:
            raise Wrong(f"a hello before {seconds} seconds")
        panel.wait(1)
        panel.sent("hello", f"{at + 1}", {})


def busy(panel):
    """An open question keeps the session past its age, and nothing keeps it past the hour after."""
    steps(panel, OPEN)
    panel.tell("busy", 1)
    panel.wait(82800 + 3600)
    steps(panel, [["<", "screen", "A", {"name": "q"}], [">", "asking", "A", {"re": "q"}]])
    panel.wait(1)
    if panel.open:
        raise Wrong("the question outlived its session")
    steps(panel, [[">", "hello", "B"], ["<", "clear", "A"]])


def half(panel):
    steps(panel, [*OPEN, ["<", "screen", "A", {"held": "h", "parts": 2}], ["deliver", "h", 0]])
    if not panel.holds:
        raise Wrong("nothing gathered")
    panel.wait(91)
    if panel.holds:
        raise Wrong("half a message is kept past its expiry")
    steps(panel, [["deliver", "h", 1]])


def told_clock(panel):
    steps(panel, [[">", "hello", "A"], ["<", "welcome", "A", {"no": "clock"}]])
    if not panel.clock_wrong:
        raise Wrong("it does not ask for network time")
    panel.wait(119)
    if panel.came:
        raise Wrong("a hello too early")
    panel.wait(1)
    steps(panel, [[">", "hello", "B"], ["<", "welcome", "B"], [">", "status", "B"], ["<", "heard", "B"]])


def false_calls(panel):
    steps(panel, [*OPEN, ["<", "call"], [">", "hello", "B"], ["<", "welcome", "B"], [">", "status", "B"], ["<", "heard", "B"], ["<", "call"], ["<", "call"]])
    panel.wait(10)
    steps(panel, [["<", "call"], [">", "hello", "C"]])


def call_while_waiting(panel):
    """A service that comes back need not wait for the panel's next try, up to a minute away."""
    steps(panel, [["start"], *[[">", "hello", "0"]]])
    for seconds in (5, 10, 20, 40):
        panel.wait(seconds)
        panel.sent("hello", "0", {})
    steps(panel, [["<", "call"], [">", "hello", "A"], ["<", "welcome", "A"], [">", "status", "A"], ["<", "heard", "A"]])


def old_versions(panel):
    steps(panel, [*OPEN, *(["bytes", "<", message] for message in ("02010000", "02020000", "0203", "6533302e", "", "03", "0300", "0306", "030400")),
                  ["<", "clear", "A", {"name": "q"}], [">", "answer", "A", {"re": "q"}]])


def question_replaced(panel):
    steps(panel, [*OPEN, ["<", "screen", "A", {"name": "q"}], [">", "asking", "A", {"re": "q"}], ["<", "call"], [">", "hello", "B"], ["<", "welcome", "B"], [">", "status", "B"],
                  ["<", "heard", "B"], ["press"], ["<", "clear", "B", {"name": "r"}], [">", "answer", "B", {"re": "r"}]])


def ends_inside(panel):
    """AI switched off while a callback runs: nothing is sent later, and the message stays readable until the callback returns."""
    for number, where in enumerate(["proved", "asked", "over", "status", "send"]):
        panel.now += 100
        panel.tell("now", panel.now)
        panel.connect()
        steps(panel, [[">", "hello", f"A{number}"], ["<", "welcome", f"A{number}"], [">", "status", f"A{number}"], ["<", "heard", f"A{number}"]])
        if where in ("over", "status", "send"):
            panel.wait(11)
            steps(panel, [["<", "call"], [">", "hello", f"B{number}"]])
        panel.tell("in", f"{where} down")
        parts, _ = panel.made("welcome", f"B{number}", {}) if where in ("over", "status", "send") else panel.made("clear", f"A{number}", {})
        panel.tell("take", parts[0].hex())
        if len(panel.came) != (where == "send"):   # the status itself is what was being sent
            raise Wrong(f"{where}: {len(panel.came)} left in that call")
        panel.came.clear()
        if panel.step:
            raise Wrong(f"{where}: it is not down")
        panel.wait(200)
        if panel.came:
            raise Wrong(f"{where}: it sent something after it was switched off")


def ends_in_parts(panel):
    """Switched off while the first part of a long message leaves: the other parts stay."""
    steps(panel, OPEN)
    panel.tell("in", "send down")
    panel.tell("say", "input " + "x" * 5000)
    if len(panel.came) != 1 or panel.step:
        raise Wrong(f"{len(panel.came)} parts left")
    panel.came.clear()


def ends_with_age(panel):
    """Switched off by what the end of an old session calls: no hello follows."""
    steps(panel, OPEN)
    panel.tell("busy", 1)
    panel.tell("in", "over down")
    panel.wait(82800 + 3601)
    if panel.came or panel.step:
        raise Wrong("it goes on")


def says_inside(panel):
    steps(panel, [*OPEN, ["<", "call"], [">", "hello", "B"]])
    panel.tell("in", "over say")
    panel.said = None
    steps(panel, [["<", "welcome", "B"], [">", "status", "B"], ["<", "heard", "B"]])
    if panel.said != "0":
        raise Wrong("something was said while the old session ended")


def told_good(panel):
    steps(panel, [*OPEN])
    panel.wait(50)
    steps(panel, [["<", "clear", "A", {"name": "q"}], [">", "answer", "A", {"re": "q"}]])
    if panel.proved != panel.now:
        raise Wrong("the caller did not hear of a good message")


def false_welcomes(panel):
    """Each costs the panel as much as a true one: eight for one hello."""
    steps(panel, [["start"], [">", "hello", "A"], ["<", "welcome", "A", {"held": "w"}], *[["forge", "w"]] * 8, ["deliver", "w"]])
    panel.wait(5)
    steps(panel, [[">", "hello", "B"], ["<", "welcome", "B", {"held": "v"}], *[["forge", "v"]] * 7, ["deliver", "v"], [">", "status", "B"], ["<", "heard", "B"]])


def full_status(panel):
    steps(panel, [[">", "hello", "A"]])
    panel.tell("full", 1)
    steps(panel, [["<", "welcome", "A"]])
    got = panel.tool.parts_take(bytes.fromhex(panel.sessions["A"]["up"]), 8192, [(panel.now, part) for part in panel.came])
    panel.came.clear()
    if len(got) != 1 or bytes.fromhex(got[0]["payload"]) != b" " * 1023:
        raise Wrong("a status as long as it may be did not arrive")


def deaf(panel):
    """What could not leave is said again by the clock, as if it got lost."""
    steps(panel, [["start"], [">", "hello", "A"]])
    panel.tell("deaf", 1)
    steps(panel, [["<", "welcome", "A"]])
    panel.wait(19)
    panel.tell("deaf", 0)
    panel.wait(1)
    steps(panel, [[">", "status", "A"], ["<", "heard", "A"]])


def clock_set(panel):
    """Set by more than the service lets pass, a session that stands drops every message: only a hello tells which side is wrong."""
    def by(seconds):
        panel.now += seconds
        panel.tell("now", panel.now)
        panel.wait(1)

    steps(panel, OPEN)
    by(30)
    by(-60)
    if panel.came:
        raise Wrong("a hello though the messages are still good")
    for at, seconds in enumerate((-1, 31, -31, 90000)):
        by(seconds)
        if at:
            if panel.came:
                raise Wrong("two hellos within ten seconds")
            panel.wait(9)
        steps(panel, [[">", "hello", f"B{at}"], ["<", "welcome", f"B{at}"], [">", "status", f"B{at}"], ["<", "heard", f"B{at}"]])
    panel.tell("busy", 1)
    by(31)
    panel.wait(20)
    if panel.came:
        raise Wrong("an open question was ended")
    panel.tell("busy", 0)
    panel.wait(1)
    steps(panel, [[">", "hello", "Q"], ["<", "welcome", "Q"], [">", "status", "Q"], ["<", "heard", "Q"]])
    panel.wait(10)
    by(5000)
    steps(panel, [[">", "hello", "C"], ["<", "welcome", "C", {"no": "clock"}]])
    panel.wait(10)
    by(-5000)
    steps(panel, [[">", "hello", "D"], ["<", "welcome", "D"], [">", "status", "D"], ["<", "heard", "D"]])
    if panel.clock_wrong:
        raise Wrong("it still asks for network time")


OWN = {"a clock that is set brings a hello at once": clock_set, "switched off inside a callback": ends_inside, "switched off between two parts": ends_in_parts,
       "switched off as an old session ends": ends_with_age, "nothing is said inside a callback": says_inside, "every good message is told": told_good,
       "a status as long as it may be": full_status, "false welcomes cost little": false_welcomes, "what could not leave is said again": deaf,
       "a press on a question of the session before does nothing": question_replaced,
       "a call is answered also while the panel waits to try again": call_while_waiting,
       "messages of version 2 and of no version do nothing": old_versions,
       "no hello without network time": without_time, "a hello again after 5, 10, 20, 40 and then each 60 seconds": retries,
       "an open question keeps an old session one hour": busy, "half a message goes with its expiry": half,
       "told that its clock is wrong, it asks again after two minutes": told_clock, "calls bring one hello in ten seconds": false_calls}


def check(interfaces, binary):
    spec = importlib.util.spec_from_file_location("mcppanel", interfaces / "tools" / "mcppanel.py")
    tool = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tool)
    host_crypto.lend(tool)
    said = json.loads((interfaces / "mcp-panel" / "values.json").read_text())
    cases = json.loads((interfaces / "vectors" / "mcp-session.json").read_text())["cases"]
    runs = {case["shows"]: lambda panel, case=case: steps(panel, case["steps"]) for case in cases if case.get("side") != "service"}
    runs.update(OWN)
    wrong = []
    for shows, run in runs.items():
        panel = Panel(tool, {**said["proposed"], **said["fixed"]}, binary)
        try:
            run(panel)
            panel.end()
        except Wrong as fault:
            panel.process.kill()
            wrong.append(f"{shows}: {fault}")
    print(f"test_ai_link: {len(runs)} cases, wrong: {len(wrong)}", *wrong, sep="\n  ")
    return bool(wrong)
