#!/usr/bin/env python3
"""test_mcp_link - the panel's side of an AI agent's access (mcp-link), against the service's side of the shared contract.

Builds mcp-link's core as a host program with ASan and UBSan over the real PSA and X.509 code (mcp_panel_build.py), holds it to
lumilang-interfaces/vectors/mcp-panel.json, and plays the service of mcp-panel/CONTRACT.md against it with that contract's own reference
functions: pairing, refusals, a hostile broker, replays, expiry, power cuts, Unpair, permissions. No network and no board.

    python3 plugin/test/test_mcp_link.py [name of a check ...]
"""
# @req SEC-29
import datetime
import json
import re
import secrets
import subprocess
import sys
import tempfile
from pathlib import Path

import mcp_panel_build
import mcppanel as contract  # lumilang-interfaces/tools, on the path since mcp_panel_build

HERE = Path(__file__).resolve().parent
PLUGIN = HERE.parent / "plugins" / "mcp-link"
NOW = 1798300000
SERVICE, ACCOUNT, OTHER_ACCOUNT = "mcp.example.org", "a1b2c3d4e5f60718", "0011223344556677"
PAIR, LEAVE, ALLOW, REFUSE, RENEW, DECLINE, GRANT, WITHDRAW, UNPAIR = range(9)
CLOSED, ABSENT, NO_TIME, REACHING, SERVICE_BUSY, CODE, CHECKING, ASKING, FINISHING, PAIRED, REFUSED, TIMED_OUT, FAILED, TOO_MANY = range(14)
LOGS, DISCOVERY, SCRIPTS = 1, 2, list(contract.VALUES["permissions"]).index("scripts")
CHECKS = []


def check(function):
    CHECKS.append(function)
    return function


def certificate(public, name, days=90, client=True, since=1):
    from cryptography import x509
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID
    authority = contract.private_key(contract.scalar("authority"))
    day, now = datetime.timedelta(days=1), datetime.datetime.fromtimestamp(NOW, datetime.timezone.utc)
    named = lambda text: x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, text)])  # noqa: E731
    use = ExtendedKeyUsageOID.CLIENT_AUTH if client else ExtendedKeyUsageOID.SERVER_AUTH
    made = (x509.CertificateBuilder().subject_name(named(name)).issuer_name(named("made-up authority")).public_key(contract.public_key(public))
            .serial_number(x509.random_serial_number()).not_valid_before(now - since * day).not_valid_after(now + days * day)
            .add_extension(x509.ExtendedKeyUsage([use]), False).sign(authority, hashes.SHA256()))
    return made.public_bytes(serialization.Encoding.DER)


class Rig:
    """The panel program, the broker's part and the service's, with every message the panel sent."""

    def __init__(self, binary):
        self.panel = mcp_panel_build.Panel(binary)
        self.view, self.sent, self.rows = {}, [], []
        self.now, self.sequence, self.taken = NOW, 0, 0
        self.mcp_key = contract.scalar("mcp key of the test")
        self.session = self.up_key = None
        self.do("start")

    def do(self, *fields):
        self.rows = self.panel.ask(*fields)
        assert not any(row.startswith("unknown") for row in self.rows), self.rows
        for row in self.rows:
            kind, _, rest = row.partition("\t")
            if kind == "view":
                self.view = json.loads(rest)
            elif kind == "send":
                topic, quality, body = rest.split("\t")
                self.sent.append((topic, int(quality), bytes.fromhex(body)))
        return self.rows

    def said(self, word):
        return [row.split("\t") for row in self.rows if row.split("\t")[0] == word]

    def pass_time(self, seconds, step=None):
        while seconds > 0:
            hop = min(seconds, step or seconds)
            self.do("pass", hop)
            self.now += hop
            seconds -= hop

    # --- pairing

    def pair_send(self, **message):
        self.do("message", json.dumps(message, separators=(",", ":")).encode().hex())

    def pair_last(self, kind):
        for topic, _, body in reversed(self.sent):
            if topic.startswith("pair/") and (message := json.loads(body))["t"] == kind:
                return message
        raise AssertionError(f"the panel sent no {kind}")

    def open_page(self, name="7K2"):
        self.do("person", PAIR, 1)
        self.do("pass-ms", 100)
        self.do("up")
        self.name_window(name)

    def name_window(self, name):
        self.window, self.window_name = self.pair_last("open")["n"], name
        self.pair_send(t="window", n=self.window, name=name)
        self.settle()

    def settle(self):
        self.do("pass-ms", 1)

    def begin(self, code=None, account=ACCOUNT):
        """The service's half of the exchange up to the panel's share; whether the code matched."""
        self.code, self.account, self.nonce = code or self.view["code"], account, secrets.token_hex(16)
        number, text = secrets.token_bytes(32), contract.server_text(SERVICE, self.window_name, account)
        # the panel's text is its nonce, not its id: the id is unknown until its share, which answers this message
        session = bytes.fromhex(self.window) + bytes.fromhex(self.nonce)
        point = contract.generator(self.code.encode(), contract.framed(b"lumilang-pair-2", self.window.encode(), text.encode()), session)
        mine = contract.multiply(number, point)
        self.pair_send(t="begin", n=self.window, s=self.nonce, y=mine.hex(), service=SERVICE, account=account)
        share = self.pair_last("share")
        assert share["s"] == self.nonce
        theirs = bytes.fromhex(share["y"])
        self.secret = contract.hashlib.sha512(contract.framed(b"CPace255_ISK", session, contract.multiply(number, theirs), mine, text.encode(),
                                                              theirs, self.window.encode())).hexdigest()
        self.public = self.request_key(share)
        self.id = contract.panel_id(self.public)
        self.pairing = contract.pairing_id(self.secret)
        return share["tag"] == contract.tag(self.secret, "mcp-share", f"{share['csr']}.{share['sig']}".encode())

    def request_key(self, share):
        """The request verifies with the key it asks for, and that key signed this exchange."""
        from cryptography import x509
        from cryptography.hazmat.primitives import serialization
        request = x509.load_der_x509_csr(contract.unb64(share["csr"]))
        assert request.is_signature_valid and not list(request.subject)
        public = contract.b64(request.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint))
        assert contract.verify(public, contract.bind_text(self.window, self.nonce, public), share["sig"])
        return public

    def offer(self, **changed):
        body = {"v": 1, "pairing": self.pairing, "panel": self.id, "mcp": contract.public_text(contract.private_key(self.mcp_key)),
                "broker": "mqtts://panels.example.org:8883", "renew": "https://api.example.org/renew", "label": "k***@example.org", "trust": 604800}
        self.pair_send(t="offer", n=self.window, s=self.nonce, offer=contract.offer_seal(self.secret, json.dumps(body | changed)))

    def answered(self):
        answer = self.pair_last("answer")
        assert answer["tag"] == contract.tag(self.secret, "mcp-answer", f"{answer['a']}.{answer['until']}".encode())
        return answer

    def certify(self, der=None, tag=None):
        text = contract.b64(der or certificate(self.public, self.id))
        self.pair_send(t="cert", n=self.window, s=self.nonce, der=text, tag=tag or contract.tag(self.secret, "mcp-cert", text.encode()))

    def pair(self, account=ACCOUNT, leave=True):
        self.open_page()
        assert self.begin(account=account)
        self.offer()
        assert self.view["page"] == ASKING
        self.do("person", ALLOW, 0)
        assert self.answered()["a"] == "allow"
        self.certify()
        assert self.view["page"] == PAIRED and self.view["live"], self.view
        assert self.pair_last("done")["tag"] == contract.tag(self.secret, "mcp-done", b"ok")
        if leave:
            self.do("person", LEAVE, 0)

    # --- the connection

    def connect(self):
        """Dials, takes the hello and answers it; the session both sides then have."""
        self.pass_time(200)
        self.do("up")
        self.welcome()

    def up_frame(self, session=""):
        topic, _, body = self.sent[-1]
        assert topic == f"mcp/{self.id}/up"
        taken = contract.frame_take(self.public, "up", self.id, self.pairing, session, 0, self.now, body)
        assert taken, body
        return taken, body

    def welcome(self, sealed=True):
        taken, hello = self.up_frame()
        assert taken["kind"] == "hello"
        offered, once = json.loads(taken["payload"]), contract.scalar(secrets.token_hex(4))
        body = {"v": 1, "hello": contract.hashlib.sha256(hello).hexdigest(), "r": secrets.token_hex(16)}
        if sealed:
            body["e"] = contract.public_text(contract.private_key(once))
        frame = self.down("welcome", body, session="", sequence=0, send=False)
        self.session, self.sequence, self.taken = contract.session_id(hello, frame), 0, 0
        self.up_key = contract.up_key(once, offered["e"], self.session) if sealed else None
        self.deliver(frame)

    def down(self, kind, payload, session=None, sequence=None, expiry=None, key=None, panel=None, send=True):
        if sequence is None:
            self.sequence += 1
            sequence = self.sequence
        text = payload if isinstance(payload, str) else json.dumps(payload, separators=(",", ":"))
        frame = contract.frame_make(key or self.mcp_key, "dn", panel or self.id, self.pairing, self.session if session is None else session,
                                    sequence, expiry or self.now + 60, kind, text)
        if send:
            self.deliver(frame)
        return frame

    def deliver(self, frame, *flags):
        self.do("message", frame.hex(), *flags)

    def answers(self):
        """Every frame the panel sent in this session since the last call, opened and verified as the service does."""
        out = []
        for topic, _, body in self.sent:
            if not topic.startswith("mcp/"):
                continue
            if self.up_key:
                body = contract.up_open(self.up_key, self.id, self.pairing, self.session, self.taken, body)
            taken = body and contract.frame_take(self.public, "up", self.id, self.pairing, self.session, self.taken, self.now, body)
            if taken:
                self.taken = taken["sequence"]
                out.append((taken["kind"], json.loads(taken["payload"])))
        self.sent = [row for row in self.sent if not row[0].startswith("mcp/")]
        return out

    def ask(self, kind, payload):
        """One request and the panel's answer to it."""
        self.down(kind, payload)
        given = [body for name, body in self.answers() if name == "answer"]
        assert len(given) == 1 and given[0]["re"] == self.sequence, given
        return given[0]

    def silent(self, what):
        """Nothing came back and nothing happened: neither an answer, nor a line run, nor a screen."""
        assert not self.answers() and not self.said("run") and not self.said("show") and not self.said("clear"), (what, self.rows)


def paired(binary, connect=True):
    rig = Rig(binary)
    rig.pair()
    if connect:
        rig.connect()
        given = rig.answers()
        assert given[0][0] == "status" and given[0][1]["until"] == NOW + 604800 and given[0][1]["permissions"] == ["screens"], given
        assert rig.view["connected"]
    return rig


# --- pairing

@check
def the_contract_vectors_hold(binary):
    panel = mcp_panel_build.Panel(binary)
    rows = json.loads(contract.VECTORS.read_text())["cases"]
    wrong = [row["shows"] for row in rows if not contract.right(row, mcp_panel_build.answer(panel, row))]
    assert len(rows) >= 57 and not wrong, wrong
    assert panel.close() == 0


@check
def the_numbers_and_permissions_are_the_contracts(_):
    header = (PLUGIN / "mcp_values.h").read_text()
    ours = dict(re.findall(r"#define MCP_([A-Z0-9_]+) ([0-9]+)", header))
    # kept by the service or the broker, or not a number of this file
    services = {"wrong_codes_per_account", "wrong_codes_per_address", "wrong_codes_window_s", "wrong_codes_total_per_minute", "answer_wait_s",
                "failed_exchanges_per_account_and_window", "waiting_panels_per_address", "waiting_panels_per_network",
                "ended_kept_s", "certificate_life_s", "certificate_grace_s", "code_alphabet", "hello_retry_s",
                "share_wait_s", "guest_max_s"}
    for name, value in (contract.VALUES["proposed"] | contract.VALUES["fixed"]).items():
        if name not in services:
            given = ours.get({"ask_on_panel": "ASK_ON_PANEL", "encrypt_up": "ENCRYPT_UP"}.get(name, name.upper()))
            assert given is not None and int(given) == int(value), (name, value, given)
    retry = ", ".join(map(str, contract.VALUES["fixed"]["hello_retry_s"]))
    assert f"MCP_HELLO_RETRY_S {{{retry}}}" in header and f'"{contract.VALUES["fixed"]["code_alphabet"]}"' in header
    table = (PLUGIN / "mcp_permission.c").read_text()
    rows = {name: (tools.split(), verbs.split()) for name, tools, verbs in re.findall(r'\{"([a-z-]+)",\s*"([^"]*)",\s*"([^"]*)"\}', table)}
    wanted = contract.VALUES["permissions"]
    assert list(rows) == list(wanted)
    for name, given in wanted.items():
        assert rows[name] == (given.get("tools", []), given.get("verbs", [])), name
    assert re.search(r'SCREEN_VERBS\[\] = "([^"]*)"', table)[1].split() == wanted["screens"]["verbs_while_agent_screen_shown"]
    assert set(re.search(r'FREE_TOOLS\[\] = "([^"]*)"', table)[1].split()) == {*contract.VALUES["tools_without_permission"], "panel_ctrl"}


@check
def a_code_pairs_after_allow(binary):
    rig = Rig(binary)
    rig.open_page()
    code = rig.view["code"]
    assert rig.view["page"] == CODE and re.fullmatch(f"7K2[{contract.VALUES['fixed']['code_alphabet']}]{{5}}", code), rig.view
    assert not any(code[3:].encode() in body for _, _, body in rig.sent), "the secret characters were sent"
    assert rig.begin() and rig.view["page"] == CHECKING and rig.view["number"] == f"{rig.id[:4]} {rig.id[4:8]}", rig.view
    rig.offer()
    assert rig.view["page"] == ASKING and rig.view["asking"] == "k***@example.org" and not rig.view["live"]
    assert not any(json.loads(body)["t"] == "answer" for _, _, body in rig.sent), "answered before a person did"
    rig.do("person", ALLOW, 0)
    assert rig.answered()["until"] == NOW + 604800 and rig.view["page"] == FINISHING and not rig.view["live"]
    rig.certify()
    assert rig.view["page"] == PAIRED and rig.view["live"] and rig.view["permissions"] == 1 and rig.view["until"] == NOW + 604800
    rig.pass_time(200)
    kind, address, client, der = rig.said("dial")[-1][1:]
    assert (kind, address, client) == ("2", "mqtts://panels.example.org:8883", rig.id) and len(der) > 400
    assert rig.panel.close() == 0


@check
def plain_build_pairs_without_asking(binary):
    rig = Rig(binary)
    rig.open_page()
    assert rig.begin()
    rig.offer()
    assert rig.view["page"] == FINISHING and rig.answered()["a"] == "allow"
    rig.certify()
    assert rig.view["live"]
    rig.do("person", LEAVE, 0)
    rig.pass_time(200)
    rig.do("up")
    assert "e" not in json.loads(rig.up_frame()[0]["payload"])
    rig.welcome(sealed=False)
    assert rig.answers()[0][0] == "status"
    assert rig.panel.close() == 0


@check
def refuse_leave_and_no_answer_end_it(binary):
    for how, word, page in (("refuse", "refuse", REFUSED), ("leave", "refuse", CLOSED), ("wait", "timeout", TIMED_OUT)):
        rig = Rig(binary)
        rig.open_page()
        assert rig.begin()
        rig.offer()
        if how == "wait":
            rig.pass_time(59)
            assert rig.view["page"] == ASKING
            rig.pass_time(1)
        else:
            rig.do("person", REFUSE if how == "refuse" else LEAVE, 0)
        given = rig.answered()
        assert (given["a"], given["until"], rig.view["page"]) == (word, 0, page), (how, given, rig.view)
        sent = len(rig.sent)
        rig.do("person", ALLOW, 0)   # too late
        rig.certify()
        assert len(rig.sent) == sent and not rig.view["live"]


@check
def a_wrong_code_pairs_nothing_and_is_counted(binary):
    rig = Rig(binary)
    rig.open_page()
    right = rig.view["code"]
    wrong = right[:-1] + ("0" if right[-1] != "0" else "1")
    limit = contract.VALUES["proposed"]["failed_exchanges_per_code_on_panel"]
    for turn in range(limit):
        assert not rig.begin(wrong), "a wrong code matched"
        if turn % 2:
            rig.offer()
        else:
            rig.pair_send(t="end", n=rig.window, why="code")
        rig.settle()
        assert rig.view["page"] == (CODE if turn < limit - 1 else TOO_MANY), (turn, rig.view)
    shares = sum(b'"t":"share"' in body for _, _, body in rig.sent)
    rig.pair_send(t="begin", n=rig.window, s="0" * 32, y=contract.multiply(b"\7" * 32, b"\11" + bytes(31)).hex(), service=SERVICE, account=ACCOUNT)
    assert sum(b'"t":"share"' in body for _, _, body in rig.sent) == shares, "a used up code still answers"


@check
def wrong_codes_are_counted_over_the_whole_page(binary):
    """A new code every five minutes gives a stranger no new tries; a hand on the panel gives them back at once."""
    rig = Rig(binary)
    rig.open_page("7K2")
    limit, guessed = contract.VALUES["proposed"]["failed_exchanges_per_code_on_panel"], 0
    for name in ("8M3", "9N4", "AP5", "BQ6", "CR7", "DS8", "ET9"):
        for _ in range(12):
            if rig.view["page"] != CODE:
                break
            guessed += not rig.begin("00000000")
            rig.pair_send(t="end", n=rig.window, why="code")
            rig.settle()
        if rig.view["page"] != CODE:
            break
        rig.pass_time(300, 10)
        rig.name_window(name)
    assert guessed == limit and rig.view["page"] == TOO_MANY, (guessed, rig.view)
    for _ in range(3):
        rig.pass_time(400, 10)
        rig.do("person", PAIR, 0)   # the app opened by nobody's hand
        assert rig.view["page"] == TOO_MANY, "guessing went on without a hand"
    rig.open_page("FV2")
    assert rig.view["page"] == CODE and rig.begin(rig.view["code"]), "a stranger locked the person out"


@check
def two_codes_work_at_a_time_and_old_ones_do_not(binary):
    rig = Rig(binary)
    rig.open_page("7K2")
    first = (rig.window, rig.view["code"])
    rig.pass_time(300, 10)
    rig.name_window("8M3")
    assert rig.view["code"].startswith("8M3") and rig.view["valid"] == 600
    second, second_code = rig.window, rig.view["code"]
    rig.window, rig.window_name = first[0], "7K2"
    assert rig.begin(first[1]), "the code before it no longer works"
    rig.pair_send(t="end", n=rig.window, why="code")
    rig.pass_time(300, 10)
    shares = sum(b'"t":"share"' in body for _, _, body in rig.sent)
    rig.pair_send(t="begin", n=first[0], s="1" * 32, y="09" + "00" * 31, service=SERVICE, account=ACCOUNT)
    assert sum(b'"t":"share"' in body for _, _, body in rig.sent) == shares, "a code of ten minutes still answers"
    rig.window, rig.window_name = second, "8M3"
    assert rig.begin(second_code)


@check
def a_hostile_broker_gets_nothing(binary):
    """Messages changed, invented, retained or cut on the way: no trust and no crash."""
    rig = Rig(binary)
    rig.open_page()
    for text in ("", "{", "[]", "null", '{"t":"begin"}', '{"t":"window","n":7}', '{"t":"offer","n":"' + rig.window + '","offer":"."}', "x" * 3000):
        rig.do("message", text.encode().hex())
    for share in ("00" * 32, "01" + "00" * 31, "zz", "00" * 200, ""):   # of low order, or none at all
        rig.pair_send(t="begin", n=rig.window, s="2" * 32, y=share, service=SERVICE, account=ACCOUNT)
        assert not any(b'"t":"share"' in body for _, _, body in rig.sent), share
    for service, account in (("a\nb", ACCOUNT), ("x" * 200, ACCOUNT), (SERVICE, "A" * 16), (SERVICE, "0" * 15)):
        rig.pair_send(t="begin", n=rig.window, s="2" * 32, y="09" + "00" * 31, service=service, account=account)
        assert not any(b'"t":"share"' in body for _, _, body in rig.sent), (service, account)
    assert rig.begin()
    sealed = contract.offer_seal(rig.secret, "{}")
    rig.pair_send(t="offer", n=rig.window, s=rig.nonce, offer=sealed[:-2] + "00")
    assert rig.view["page"] == CODE
    for changed in ({"panel": "0" * 32}, {"pairing": "0" * 32}, {"mcp": "AAAA"}, {"broker": "mqtt://panels.example.org"}, {"broker": "mqtts://a@b"},
                    {"label": "a\nb"}, {"label": ""}, {"label": "{x}"}, {"trust": 0}, {"trust": -5}, {"v": 2}, {"mcp": contract.b64(b"\4" + b"\7" * 64)}):
        assert rig.begin()
        rig.offer(**changed)
        assert rig.view["page"] == CODE, changed
    assert rig.begin()
    rig.offer(trust=99999999)
    rig.do("person", ALLOW, 0)
    assert rig.answered()["until"] == NOW + 604800, "the service can only shorten the trust"
    other = contract.public_text(contract.private_key(contract.scalar("another panel")))
    for der in (certificate(other, contract.panel_id(other)), certificate(rig.public, "0" * 32), certificate(rig.public, rig.id, client=False),
                b"\x30\x03\x02\x01\x00", certificate(rig.public, rig.id) + b"\0"):
        rig.certify(der)
        assert not rig.view["live"], "a certificate for something else was kept"
    rig.certify(tag="0" * 64)
    assert not rig.view["live"]
    rig.certify()
    assert rig.view["live"]
    assert rig.panel.close() == 0


@check
def no_time_no_network_no_service(binary):
    rig = Rig(binary)
    rig.do("now", "none")
    rig.do("person", PAIR, 0)
    rig.do("pass-ms", 100)
    assert rig.view["page"] == NO_TIME and not rig.said("dial")
    rig.do("now", NOW)
    rig.do("pass-ms", 100)
    assert rig.view["page"] == REACHING and rig.said("dial")
    rig.do("up")
    rig.window = rig.pair_last("open")["n"]
    rig.pair_send(t="end", n=rig.window, why="busy")
    assert rig.view["page"] == SERVICE_BUSY
    opens = len(rig.sent)
    rig.pass_time(29)
    assert len(rig.sent) == opens
    rig.pass_time(2)
    assert len(rig.sent) == opens + 1
    rig.pass_time(900)
    assert rig.view["page"] == CLOSED and rig.said("hangup") and not rig.view["busy"], "the page never closes itself"
    rig.do("no-service")
    rig.do("person", PAIR, 0)
    rig.do("pass-ms", 100)
    assert rig.view["page"] == ABSENT and not rig.said("dial")


@check
def a_broken_line_ends_the_question(binary):
    rig = Rig(binary)
    rig.open_page()
    assert rig.begin()
    rig.offer()
    rig.do("down")
    assert rig.view["page"] == FAILED
    rig.do("person", ALLOW, 0)
    assert not rig.view["live"] and not any(b'"allow"' in body for _, _, body in rig.sent)


# --- the trust

@check
def a_power_cut_leaves_trust_or_none(binary):
    for saves in range(4):   # the flash gives up after so many writes of the pairing
        rig = Rig(binary)
        rig.open_page()
        assert rig.begin()
        rig.offer()
        rig.do("person", ALLOW, 0)
        rig.do("saves", saves)
        rig.certify()
        assert rig.view["live"] == (saves == 3), (saves, rig.view)
        done = any(b'"t":"done"' in body for _, _, body in rig.sent)
        rig.do("power-cut")
        assert rig.view["live"] == (saves == 3) == done, (saves, rig.view)
        assert saves == 3 or not rig.view["busy"]
    rig = paired(binary)
    rig.do("saves", 0)
    rig.do("person", UNPAIR, 0)
    rig.do("power-cut")
    assert not rig.view["live"], "an Unpair that could not be written came back"


@check
def the_certificate_is_renewed_by_the_panel_alone(binary):
    def renewing(since):
        """Paired with a certificate that began `since` days ago, and what the panel asks once the page is left."""
        rig = Rig(binary)
        rig.open_page()
        assert rig.begin()
        rig.offer()
        rig.do("person", ALLOW, 0)
        rig.certify(certificate(rig.public, rig.id, since=since))
        rig.do("person", LEAVE, 0)
        rig.pass_time(1)
        return rig, rig.said("post")

    def answer(rig, status, body):
        rig.do("post-answer", status, json.dumps(body).encode().hex())

    def issued(rig, public=None):
        from cryptography import x509
        from cryptography.hazmat.primitives import serialization
        der = certificate(public or rig.public, rig.id)
        pem = x509.load_der_x509_certificate(der).public_bytes(serialization.Encoding.PEM).decode()
        return der, {"status": "approved", "id": rig.id, "credential": {"type": "x509", "leaf_pem": pem, "not_after": 1}}

    rig, asked = renewing(14)
    assert not asked, "asked before its time"
    rig.pass_time(86400)
    assert len(rig.said("post")) == 1, "not asked at 15 days"

    rig, asked = renewing(16)
    end = rig.view["until"]
    address, body = asked[0][1], json.loads(asked[0][2])
    assert address == "https://api.example.org/renew" and set(body) == {"id", "ts", "signature"} and body["id"] == rig.id, asked
    assert abs(body["ts"] - rig.now) <= 1 and contract.verify(rig.public, f"renew\n{rig.id}\n{body['ts']}\n".encode(), body["signature"])
    rig.pass_time(500, step=100)
    assert not rig.said("post"), "asked again at once"
    answer(rig, 200, issued(rig, contract.public_text(contract.private_key(contract.scalar("a stranger"))))[1])
    rig.pass_time(110)
    assert rig.said("post"), "a lost answer is not asked for again"
    answer(rig, 503, {"error": "temporarily_unavailable"})
    rig.pass_time(610)
    assert rig.said("post"), "a stranger's certificate was taken"
    der, body = issued(rig)
    answer(rig, 200, body)
    rig.pass_time(610)
    assert rig.said("post") and rig.view["until"] == end and rig.view["live"]
    for way in ("down", "power-cut"):
        rig.do(way)
        rig.pass_time(200)
        assert bytes.fromhex(rig.said("dial")[-1][4]) == der, "not dialed with the new certificate"
        assert not rig.said("post")
    rig.pass_time(3600, step=600)
    assert not rig.said("post"), "asked although it is new"

    for why, final in (("revoked", True), ("past_grace", True), ("not_found", True), ("bad_proof", False), ("rate_limited", False)):
        rig, _ = renewing(16)
        answer(rig, 409, {"error": why, "message": "."})
        rig.pass_time(610)
        rig.pass_time(610)
        assert bool(rig.said("post")) is not final, why
    rig, _ = renewing(16)
    rig.do("person", UNPAIR, 0)
    rig.pass_time(700)
    assert not rig.said("post"), "asked for a trust that is over"
    assert rig.panel.close() == 0


@check
def the_trust_ends_by_the_clock_and_by_the_hours(binary):
    rig = paired(binary)
    rig.pass_time(NOW + 604799 - rig.now, 3000)
    assert rig.view["live"] and rig.view["renew"]
    rig.do("pass", 1)
    rig.now += 1
    assert not rig.view["live"] and rig.view["ended"] and rig.said("clear") and rig.said("stop") and rig.said("hangup"), (rig.view, rig.rows)
    stored = " ".join(rig.do("stored"))
    assert contract.unb64(contract.public_text(contract.private_key(rig.mcp_key))).hex() not in stored, "the MCP key is still kept"
    rig.do("start")
    rig.pass_time(200)
    assert not rig.view["live"] and not rig.said("dial")
    rig = Rig(binary)
    rig.pair(leave=False)   # nobody pressed Done; an agent's screen came over the page
    rig.pass_time(604800, 3000)
    assert not rig.view["live"] and rig.view["page"] == CLOSED, "the pairing page still says Connected"
    rig = paired(binary, connect=False)
    for hour in range(167):   # a clock somebody holds still
        rig.do("pass-unknown", 3600)
        assert rig.view["live"], hour
    rig.do("pass-unknown", 3600)
    assert not rig.view["live"]
    rig = paired(binary, connect=False)
    for start in range(167):   # the power goes before an hour is counted
        rig.do("power-cut")
        rig.do("pass-unknown", 1)
        assert rig.view["live"], start
    rig.do("power-cut")
    rig.do("pass-unknown", 1)
    assert not rig.view["live"], "short powered spells never ran out"


@check
def renewal_moves_the_end_and_only_a_person_does(binary):
    rig = paired(binary)
    assert rig.ask("ask-renew", {})["why"] == "busy", "asked before the last day"
    rig.pass_time(604800 - 86400, 3000)
    assert rig.view["renew"]
    until = rig.view["until"]
    assert rig.ask("ask-renew", {})["ok"] and rig.view["until"] == until
    assert rig.ask("ask-renew", {})["why"] == "busy", "asked twice a day"
    rig.do("person", RENEW, 0)
    assert rig.view["until"] == rig.now + 604800 and not rig.view["renew"]
    assert ("status", rig.view["until"]) in [(kind, body.get("until")) for kind, body in rig.answers()]
    rig.pass_time(604800 - 86400, 3000)
    rig.do("person", DECLINE, 0)
    assert not rig.view["renew"] and rig.ask("ask-renew", {})["why"] == "busy", "asked again after a no"


@check
def unpair_works_offline_and_tells_the_service_later(binary):
    rig = paired(binary)
    rig.do("down")
    rig.do("person", UNPAIR, 0)
    assert not rig.view["live"] and rig.view["account"] == "" and rig.said("clear") and rig.said("stop")
    rig.do("start")
    rig.pass_time(86400, 3000)
    rig.sent = []
    rig.pass_time(200)
    rig.do("up")
    topic, quality, body = rig.sent[-1]
    taken = contract.frame_take(rig.public, "up", rig.id, rig.pairing, "", 0, rig.now, body)
    assert quality == 1 and taken["kind"] == "release"
    rig.do("delivered")
    assert rig.said("hangup") and not rig.view["busy"] and not [row for row in rig.do("stored") if row.startswith("stored")]
    for how in ("refused", "month"):
        rig = paired(binary)
        rig.do("person", UNPAIR, 0)
        if how == "refused":
            rig.pass_time(200)
            rig.do("down", "refused")
        else:
            rig.pass_time(2592001, 100000)
        assert not [row for row in rig.do("stored") if row.startswith("stored")], how


@check
def removal_takes_everything_along(binary):
    rig = paired(binary)
    rig.down("remove", {})
    assert [body["ok"] for kind, body in rig.answers() if kind == "answer"] == [True]
    assert not rig.view["live"] and rig.said("clear") and rig.said("stop") == [["stop", "255"]] and not rig.view["busy"]
    assert rig.view["ended"], "the app does not say that the access ended"
    assert not [row for row in rig.do("stored") if row.startswith("stored")]
    rig.pair()
    assert not rig.view["ended"]


@check
def another_account_replaces_the_first_by_a_yes(binary):
    rig = paired(binary)
    old = (rig.public, rig.id, rig.pairing)
    rig.open_page("9P4")
    assert rig.begin(account=OTHER_ACCOUNT) and rig.public != old[0], "the key went along to another account"
    rig.offer(label="other@example.org")
    assert rig.view["page"] == ASKING and rig.view["replaced"] and rig.view["account"] == "k***@example.org" and rig.view["live"]
    rig.do("person", ALLOW, 0)
    given = rig.answered()
    assert given["released"] == old[1] and not rig.view["live"]
    taken = contract.frame_take(old[0], "up", old[1], old[2], "", 0, rig.now, given["release"].encode())
    assert taken["kind"] == "release"
    rig.certify()
    assert rig.view["live"] and rig.view["account"] == "other@example.org"
    # the same account keeps its key, unless the service says that key cannot be bound again
    rig.do("person", LEAVE, 0)
    kept = rig.public
    rig.open_page("9P5")
    assert rig.begin(account=OTHER_ACCOUNT) and rig.public == kept and not rig.view["replaced"]
    rig.pair_send(t="end", n=rig.window, s=rig.nonce, why="account")
    assert rig.view["live"], "a word nobody signed ended the trust"
    rig.pass_time(6)
    rig.name_window("9P6")
    assert rig.begin(account=OTHER_ACCOUNT) and rig.public != kept


# --- the connection

@check
def only_the_service_is_heard_and_only_once(binary):
    rig = paired(binary)
    line = {"tool": "panel_ctrl", "args": {"verb": "ALIVE"}}
    good = rig.down("tool", line)
    assert rig.said("run") == [["run", "ALIVE"]]
    rig.do("replied", b"alive".hex())
    assert rig.answers() == [("answer", {"re": 1, "ok": True, "data": {"text": "alive"}})]
    rig.deliver(good)
    rig.silent("a repeated frame")
    rig.down("tool", line, key=contract.scalar("a thief"))
    rig.silent("another key")
    rig.down("tool", line, panel="0" * 32)
    rig.silent("a frame for another panel")
    rig.down("tool", line, session="0" * 64)
    rig.silent("a frame of another connection")
    rig.down("tool", line, session="", sequence=0)
    rig.silent("a request outside a connection")
    rig.down("tool", line, expiry=rig.now - 1)
    rig.silent("a late frame")
    rig.down("tool", line, expiry=rig.now + 331)
    rig.silent("a frame good for too long")
    rig.down("tool", line, sequence=1)
    rig.silent("an old sequence")
    frame = rig.down("tool", line, send=False)
    for at in (0, 40, 86, 88, 95, len(frame) - 1):
        rig.deliver(contract.flip(frame, at))
        rig.silent(f"byte {at} changed")
    for length in range(0, len(frame), 7):
        rig.deliver(frame[:length])
        rig.silent(f"cut to {length}")
    rig.deliver(frame, "retained")
    rig.silent("a retained frame")
    rig.do("now", "none")
    rig.deliver(frame)
    rig.silent("no time to judge it by")
    rig.do("now", rig.now)
    rig.deliver(frame)
    assert rig.said("run")
    rig.do("replied", b"".hex())
    rig.answers()
    rig.do("down")
    rig.connect()
    rig.answers()
    rig.deliver(good)
    rig.silent("a frame of the connection before")
    assert rig.panel.close() == 0


@check
def a_connection_opens_only_by_its_own_welcome(binary):
    rig = paired(binary, connect=False)
    rig.pass_time(200)
    rig.do("up")
    first = rig.sent[-1][2]
    e = contract.public_text(contract.private_key(contract.scalar("once")))
    named = lambda hello: {"v": 1, "hello": contract.hashlib.sha256(hello).hexdigest(), "r": "0" * 32, "e": e}  # noqa: E731
    for body in (named(b"another hello"), {**named(first), "v": 2}, {**named(first), "e": "AAAA"}, {"v": 1}):
        rig.down("welcome", body, session="", sequence=0)
        assert not rig.view["connected"], body
    waits = []
    for wait in (5, 10, 20, 40, 60, 60):
        count = len(rig.sent)
        rig.pass_time(wait - 1)
        assert len(rig.sent) == count, wait
        rig.pass_time(1)
        assert len(rig.sent) == count + 1, wait
        waits.append(wait)
    rig.down("welcome", named(first), session="", sequence=0)
    assert not rig.view["connected"], "an old hello was welcomed"
    rig.welcome()
    assert rig.view["connected"] and rig.answers()[0][0] == "status"
    rig.pass_time(1)
    rig.down("call", {"r": "0" * 32}, session="", sequence=0)
    assert not rig.view["connected"]
    count = len(rig.sent)
    rig.down("call", {"r": "1" * 32}, session="", sequence=0)
    assert len(rig.sent) == count, "every call is answered"
    rig.welcome()
    rig.do("down")
    rig.pass_time(200)
    rig.do("up")
    hello = rig.sent[-1][2]
    rig.down("no", {"hello": contract.hashlib.sha256(hello).hexdigest(), "why": "trust_ended"}, session="", sequence=0)
    assert rig.view["refused"] == "trust_ended" and rig.view["live"] and rig.said("hangup")
    rig.pass_time(200)
    assert not rig.said("dial")


@check
def permissions_hold_on_the_panel(binary):
    rig = paired(binary)
    values = contract.VALUES["permissions"]
    verb = lambda line: rig.ask("tool", {"tool": "panel_ctrl", "args": {"verb": line}})  # noqa: E731
    for name, given in values.items():
        for word in given.get("verbs", []) if name != "screens" else []:
            for line in (word, word + " 1 2"):
                assert verb(line) == {"re": rig.sequence, "ok": False, "why": "permission", "permission": name}, line
        for tool in given.get("tools", []):
            assert rig.ask("tool", {"tool": tool, "args": {}}).get("permission") == name, tool
    for line in ("REBOOT", "alive", "ALIVEX", "FOLLOW HOLD", "NEXTAPP", " ALIVE", "#1 ALIVE", "!DEBUG"):
        assert verb(line)["why"] == "unknown_tool" and not rig.said("run"), line
    for line in ("", "ALIVE\nREBOOT", "ALIVE\r", "ALIVE \u0007", "ALIVE " + "x" * 300, 7):
        assert verb(line)["why"] == "bad_request" and not rig.said("run"), line
    for line in values["screens"]["verbs_while_agent_screen_shown"]:
        assert verb(line + " 1 1")["why"] == "no_screen", line
    for tool in ("panel_reboot", "", "panel_list", "panel_ctrl2"):
        assert rig.ask("tool", {"tool": tool, "args": {"verb": "ALIVE"}})["why"] == "unknown_tool" and not rig.said("run"), tool
    for payload in ("", "[]", '{"args":{}}', '{"tool":7}', "{"):
        assert rig.ask("tool", payload)["why"] == "bad_request", payload
    assert rig.ask("reboot", {})["why"] == "unknown_kind"


@check
def permissions_change_by_a_person_alone(binary):
    rig = paired(binary)
    verb = lambda line: rig.ask("tool", {"tool": "panel_ctrl", "args": {"verb": line}})  # noqa: E731
    # a tool that carries a verb needs the permission of both
    rig.do("person", GRANT, DISCOVERY)
    assert rig.answers()[-1][1]["permissions"] == ["screens", "network-discovery"]
    assert rig.ask("tool", {"tool": "panel_net_ping", "args": {"verb": "DEBUG"}})["permission"] == "logs"
    rig.down("tool", {"tool": "panel_net_ping", "args": {"verb": "PING 192.0.2.1"}})
    assert rig.said("run") == [["run", "PING 192.0.2.1"]]
    assert verb("ALIVE")["why"] == "busy"
    rig.do("replied", 'a "b"\\ \n\x01'.encode().hex())
    assert rig.answers()[-1][1]["data"]["text"] == 'a "b"\\ \n?'
    rig.do("person", WITHDRAW, DISCOVERY)
    assert rig.said("stop") == [["stop", str(1 << DISCOVERY)]] and rig.answers()[-1][1]["permissions"] == ["screens"]
    assert verb("PING 192.0.2.1")["why"] == "permission"
    for permission in (0, 6, 7, -1, 31):   # screens is the pairing's own; the rest is nothing
        rig.do("person", WITHDRAW, permission)
        rig.do("person", GRANT, permission)
        assert rig.view["permissions"] == 1, permission
    assert rig.ask("tool", {"tool": "panel_py_stop", "args": {}})["ok"] and rig.said("stop") == [["stop", str(1 << SCRIPTS)]]
    rig.do("person", GRANT, LOGS)
    rig.do("start")
    assert rig.view["permissions"] == 3, "a permission does not outlive a restart"


@check
def a_withdrawal_holds_though_it_was_not_stored(binary):
    rig = paired(binary)
    rig.do("person", GRANT, LOGS)
    rig.answers()
    rig.do("saves", 0)
    rig.do("person", WITHDRAW, LOGS)
    assert rig.view["permissions"] == 1 and rig.view["unsaved"] and rig.said("stop"), rig.view
    assert rig.answers()[-1][1]["permissions"] == ["screens"], "the service was not told"
    assert rig.ask("tool", {"tool": "panel_ctrl", "args": {"verb": "DEBUG 4"}})["why"] == "permission"
    rig.pass_time(3000, 60)
    assert rig.view["permissions"] == 1 and rig.view["unsaved"], "it came back without a restart"
    rig.do("person", GRANT, DISCOVERY)
    assert rig.view["permissions"] == 1 and rig.view["unsaved"], "a permission was given that is not stored"
    rig.do("saves", -1)
    rig.pass_time(60, 10)
    assert rig.view["permissions"] == 1 and not rig.view["unsaved"]
    rig.do("power-cut")
    assert rig.view["permissions"] == 1, "stored late, it was not stored"


@check
def what_the_channel_refuses_is_no_success(binary):
    rig = paired(binary)

    def answered(text):
        rig.down("tool", {"tool": "panel_ctrl", "args": {"verb": "ALIVE"}})
        rig.do("replied", text.encode().hex())
        return rig.answers()[-1][1]
    assert answered("@@OK\n@@HERE x\n") ["ok"] and answered("")["ok"]
    assert answered("@@ERR unknown command\n") == {"re": rig.sequence, "ok": False, "why": "unknown_tool"}
    assert answered("@@ERR no_screen\n") == {"re": rig.sequence, "ok": False, "why": "no_screen"}
    given = answered('@@OK first\n@@ERR TAP takes "x" and \\y' + "z" * 400 + "\n@@OK\n")
    assert given["why"] == "failed" and given["text"].startswith('TAP takes "x" and \\y') and not given["ok"], given


@check
def a_screen_that_will_not_come_frees_its_request(binary):
    """Cleared, ended, or never heard of again: the request is answered and the next screen is taken; a late outcome is nobody's."""
    for how in ("clear", "end", "silence", "hello"):
        rig = paired(binary)
        rig.down("screen", {"doc": 1})
        first, ticket = rig.sequence, int(rig.said("show")[0][1])
        assert rig.ask("screen", {"doc": 2})["why"] == "busy"
        if how == "clear":
            rig.down("clear", {})
            assert [(body["re"], body["ok"]) for kind, body in rig.answers()] == [(first, False), (rig.sequence, True)]
        elif how == "silence":
            for _ in range(20):
                rig.do("pass-ms", 1000)
            assert [(body["re"], body["ok"], body["why"]) for kind, body in rig.answers()] == [(first, False, "failed")]
        elif how == "hello":
            rig.do("down")
            rig.connect()
            rig.answers()
        else:
            rig.down("remove", {})
            assert (first, False) in [(body["re"], body["ok"]) for kind, body in rig.answers() if kind == "answer"]
            continue
        rig.down("screen", {"doc": 3})
        later = rig.said("show")
        assert later and int(later[0][1]) != ticket, (how, rig.rows)
        rig.do("shown", ticket, "document")
        assert not rig.answers(), "the outcome of the screen before answered this one"
        rig.do("shown", later[0][1], "")
        assert rig.answers() == [("answer", {"re": rig.sequence, "ok": True})], how


@check
def a_late_answer_reaches_nobody(_):
    """mcp_reply.c over the real cap_control.c, a UI thread slower than its wait, and AddressSanitizer."""
    control = mcp_panel_build.ROOT / "plugin" / "caps" / "cap_control"
    with tempfile.TemporaryDirectory(prefix="mcp-reply-") as scratch:
        subprocess.run([mcp_panel_build.test_plug_verify.harness.CC, "-D_GNU_SOURCE", "-Wall", "-Wextra", *mcp_panel_build.SANITIZE, "-g", "-pthread", "-DMCP_REPLY_WAIT_MS=700",
                        f"-I{control / 'include'}", f"-I{mcp_panel_build.LINK}", f"-I{mcp_panel_build.ROOT / 'plugin' / 'host' / 'shim'}", "-o", f"{scratch}/reply",
                        str(mcp_panel_build.HERE / "mcp_reply_host.c"), str(mcp_panel_build.LINK / "mcp_reply.c"), str(control / "cap_control.c")], check=True)
        subprocess.run([f"{scratch}/reply"], check=True, stdout=subprocess.DEVNULL)


@check
def screens_are_shown_changed_and_cleared(binary):
    rig = paired(binary)
    assert rig.ask("state", {"a": 1})["why"] == "no_screen"
    rig.down("screen", {"doc": 1})
    assert rig.said("show") == [["show", "1", "0", '{"doc":1}']] and not rig.answers(), "answered before it was drawn"
    first = rig.sequence
    assert rig.ask("screen", {"doc": 2})["why"] == "busy"
    rig.do("shown", 1, "")
    assert rig.answers() == [("answer", {"re": first, "ok": True})]
    rig.down("state", {"a": 1})
    rig.do("shown", 2, "document")
    assert rig.answers()[-1][1]["why"] == "document"
    rig.do("show-why", "too_big")
    assert rig.ask("screen", {"doc": 3})["why"] == "too_big"
    assert rig.ask("clear", {})["ok"]


@check
def the_mark_is_over_every_agent_screen(binary):
    panel = mcp_panel_build.Panel(binary)
    wrap = lambda text: panel.ask("?wrap", text.encode().hex())[0]  # noqa: E731
    root = {"type": "col", "children": [{"type": "label", "text": 'a "root": {} \\ }]'}]}
    for document in ({"lumilang": 1, "root": root}, {"root": root, "id": "x", "classes": {"root": {"a": [1, {"b": "}"}]}}},
                     {"a": [], "b": 1.5, "c": None, "d": '"', "root": root, "e": {}}):
        for text in (json.dumps(document), json.dumps(document, indent=2), json.dumps(document, separators=(",", ":"))):
            given = json.loads(bytes.fromhex(wrap(text)))
            box = given["root"]["children"]
            assert box[0] == root and box[1]["on"]["tap"]["emit"] == "mcp.open" and len(box) == 2
            assert {**given, "root": root} == document
    for text in ('{"root":{},"script":"x=1"}', '{"script":"x=1","root":{}}', '{"root":{},"\\u0073cript":"x=1"}',
                 '{"lumilang":1}', '{"root":{},"root":{}}', '{"\\u0072oot":{},"root":{}}', '{"root":[]}', '{"root":"x"}', "[]", "", "{", '{"root"', '{"root":',
                 '{"root":{}', '{"root":{}} {"root":{}}', '{"a":{"root":{}}}', "PK\x03\x04"):
        assert wrap(text).endswith("null"), text


@check
def inputs_are_few_and_the_last_one_counts(binary):
    rig = paired(binary)
    rig.do("input", "ok", "", "")
    assert rig.answers() == [("input", {"id": "ok", "event": "tap"})]
    seen = []
    for value in range(40):   # a drag of two seconds
        rig.do("input", "slider", "", value)
        rig.do("pass-ms", 50)
        seen += [body["value"] for kind, body in rig.answers()]
    rig.do("pass-ms", 500)
    seen += [body["value"] for kind, body in rig.answers()]
    assert len(seen) <= 6 and seen[-1] == 39, seen
    for node in range(9):
        rig.do("input", f"n{node}", "", "")
    assert len(rig.answers()) == 9
    rig.do("down")
    rig.do("input", "ok", "", "")
    assert not [row for row in rig.sent if row[0].startswith("mcp/")]
    assert rig.panel.close() == 0


@check
def random_frames_never_crash_it(binary):
    rig = paired(binary)
    noise = secrets.SystemRandom()
    for _ in range(400):
        payload = bytes(noise.choice(b'{}[]",:0eE+-.\\u nultrefas\xff\x00') for _ in range(noise.randrange(60)))
        kind = noise.choice(["screen", "state", "tool", "ask-renew", "clear"])
        rig.sequence += 1
        rest = f"{rig.sequence}.{rig.now + 60}.{kind}.".encode() + payload
        text = contract.signed_text("dn", rig.id, rig.pairing, rig.session, rest)
        rig.deliver(contract.sign(rig.mcp_key, text).encode() + b"." + rest)
        for row in rig.said("show"):
            rig.do("shown", row[1], "")
    assert rig.view["live"] and rig.panel.close() == 0


def main():
    names = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix="mcp-link-") as scratch:
        binary = mcp_panel_build.build(scratch)
        plain = mcp_panel_build.build(scratch, "MCP_ASK_ON_PANEL=0", "MCP_ENCRYPT_UP=0")
        for function in CHECKS:
            if not names or function.__name__ in names:
                function(plain if function.__name__.startswith("plain_") else binary)
                print(f"ok {function.__name__}")
    print(f"test_mcp_link: {len(CHECKS)} checks hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
