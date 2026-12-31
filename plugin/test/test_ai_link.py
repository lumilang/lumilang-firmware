"""test_ai_link - the panel's side of vectors/mcp-session.json (SEC-45): test_ai_panel.py builds test_ai_link.c with link.c and calls check().

This file plays the service with lumilang-interfaces/tools/mcppanel.py, the contract's own arithmetic, so nothing of link.c judges itself.
"""
import importlib.util
import json
import subprocess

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
                self.asked = rest.split()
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
        do, rest, more = step[0], step[1:], step[-1] if isinstance(step[-1], dict) else {}
        if do == ">":
            if not self.up:
                self.connect()
            return self.sent(rest[0], rest[1], more)
        if do in ("ask", "end", "open", "back") or do in ("restart", "lost") and rest[0] == "service":   # these happen in the service alone
            return None
        if self.came:
            raise Wrong(f"it sent {len(self.came)} more than it should, before {step}: {self.came[0][:12].hex()}")
        if do == "<":
            parts, number = self.made(rest[0], rest[1] if len(rest) > 1 else None, more)
            for name in ("held", "name"):
                if name in more:
                    self.kept[more[name]] = parts, number
            if "held" not in more:
                for part in parts:
                    self.take(part)
        elif do == "start":
            self.connect()
        elif do == "wait":
            value = self.values[rest[0]]
            self.wait((value[0] if isinstance(value, list) else value) + 1)
        elif do in ("deliver", "forge", "cut") and rest[0] in self.kept:
            for at, part in enumerate(self.kept[rest[0]][0]):
                if do == "forge":
                    part = part[:-1] + bytes([part[-1] ^ 1])
                elif do == "cut":
                    part = part[:rest[1]]
                elif len(rest) > 1 and at != rest[1]:
                    continue
                self.take(part)
        elif do == "bytes" and rest[0] == "<":
            self.take(bytes.fromhex(rest[1]))
        elif do in ("restart", "lost") and rest[0] == "panel":
            self.tell("down")
            self.wait(self.values["reconnect_first_s"])
            self.connect()
        elif do == "number":
            if rest[0] == ">":
                self.tell("number", rest[2])
                self.sessions[rest[1]]["last"] = rest[2] - 1
            else:
                self.sessions[rest[1]]["next"] = rest[2]
        elif do == "press":
            for number in self.open:
                self.tell("say", f'answer {{"re":{number}}}')
            self.open.clear()
        elif do != "deliver":   # what the panel sent, and the service kept back
            raise Wrong(f"unknown step {do}")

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


OWN = {"a press on a question of the session before does nothing": question_replaced,
       "a call is answered also while the panel waits to try again": call_while_waiting,
       "messages of version 2 and of no version do nothing": old_versions,
       "no hello without network time": without_time, "a hello again after 5, 10, 20, 40 and then each 60 seconds": retries,
       "an open question keeps an old session one hour": busy, "half a message goes with its expiry": half,
       "told that its clock is wrong, it asks again after two minutes": told_clock, "calls bring one hello in ten seconds": false_calls}


def check(interfaces, binary):
    spec = importlib.util.spec_from_file_location("mcppanel", interfaces / "tools" / "mcppanel.py")
    tool = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tool)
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
