"""Public board pages (WEB-38): `boards/<id>/` for every board the install page lists, `boards/index.html` and `boards/index.json`, and
the page an expired support link lands on (`support/expired/`, SRV-42). A page says what the board is, its status, how to install it,
known issues and its sources with their licences; never a setup line or a pin (research/setup-sessions-2026-10/DESIGN.md section 5).
Imported by tools/mksite.py; no command of its own.

@req WEB-38
"""
import html
import json
import re
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
PIN_NUMBER = re.compile(r"\bGPIO ?\d+", re.I)
BOARD_ID = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]{0,127}$")
STATUS = {"verified": ("Verified", "Confirmed on a real screen. The install page installs it directly."),
          "experimental": ("Experimental", "Its pins come from the sources below and have not been confirmed on a real screen yet. "
                                           "The install page can install it; if the screen stays dark or its colours are wrong, "
                                           "the board service proposes the next configuration to try."),
          "unsupported": ("Not supported yet", "")}

STYLE = """<style>
:root{--ground:#0e1218;--surface:#161b23;--ink:#e7ecf3;--muted:#8b95a5;--line:#262e3a;--accent:#e2915a;--good:#4ea36a;--warn:#d1a24e}
@media (prefers-color-scheme: light){:root{--ground:#f6f7f9;--surface:#fff;--ink:#161b23;--muted:#667080;--line:#e2e6ec;--accent:#c5692f;--good:#2f8a4e;--warn:#a67618}}
body{margin:0;background:var(--ground);color:var(--ink);font:16px/1.55 system-ui,-apple-system,"Segoe UI",sans-serif}
main{max-width:680px;margin-inline:auto;padding:36px 20px 64px}a{color:var(--accent)}h1{font-size:1.8rem;line-height:1.2;margin:.2em 0 .3em}
section{background:var(--surface);border:1px solid var(--line);border-radius:12px;padding:16px 18px;margin:16px 0}h2{font-size:1.1rem;margin:0 0 8px}
.hint{color:var(--muted);font-size:.9rem}.badge{display:inline-block;border:1px solid var(--line);border-radius:6px;padding:0 8px;font-size:.85rem}
.badge.verified{border-color:var(--good);color:var(--good)}.badge.experimental{border-color:var(--warn);color:var(--warn)}
.btn{display:inline-block;background:var(--accent);color:var(--ground);border-radius:8px;padding:8px 16px;text-decoration:none;font-weight:600}
ul{padding-left:1.2em}li{margin:4px 0}
</style>"""

COUNTS_JS = """<script>
// The confirmation count is the board service's read model, asked live; the page says so when it cannot.
(() => {
  const out = document.getElementById('confirmations'), api = out && out.dataset.api;
  if (!api) return;
  fetch(api + '/v1/boards/' + encodeURIComponent(out.dataset.board), {credentials: 'omit', mode: 'cors'})
    .then(response => (response.ok ? response.json() : null)).then(answer => {
      const board = answer && answer.board;
      out.textContent = board ? 'Confirmed on a real screen in ' + Number(board.confirmations || 0) + ' setup' +
        (Number(board.confirmations) === 1 ? '' : 's') + ' reported to the board service.' : 'The board service does not know this board yet.';
    }).catch(() => { out.textContent = 'The board service could not be reached for its confirmation count.'; });
})();
</script>"""


def escape_html(value):
    return html.escape(str(value), quote=True)


def head(title, description, robots="index,follow"):
    return (f'<!doctype html>\n<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">'
            f'<meta name="robots" content="{robots}"><meta name="referrer" content="strict-origin-when-cross-origin">'
            f'<title>{escape_html(title)}</title><meta name="description" content="{escape_html(description)}">{STYLE}</head><body><main>\n')


def corpus_licences(root=ROOT):
    """repository URL -> (repository, commit, licence) of every source the reference corpus was built from."""
    sources = yaml.safe_load((root / "boards" / "reference" / "esp32-display-pinmaps.yaml").read_text()).get("sources", [])
    return {source["repository"].rstrip("/"): source for source in sources if source.get("repository")}


def catalogue_extras(root=ROOT):
    """board id -> its sources and the boards its sources disagree with, from the generated catalogue."""
    catalogue = json.loads((root / "boards" / "experimental" / "boards.json").read_text())
    return {item["id"]: item for item in catalogue["boards"] + catalogue["left_out"]}


def attribution(url, licences):
    """One source line: the link, and the repository, commit and licence when the corpus names them."""
    match = next((source for repository, source in licences.items() if url.startswith(repository + "/")), None)
    link = f'<a href="{escape_html(url)}" rel="nofollow noopener">{escape_html(url)}</a>' if url.startswith("https://") else escape_html(url)
    if not match:
        return f"<li>{link}</li>"
    return (f'<li>{link}<br><span class="hint">from {escape_html(match["repository"])} at {escape_html(str(match.get("commit", ""))[:12])}, '
            f'licence: {escape_html(match.get("licence", "not stated"))}</span></li>')


def size_of(entry):
    return f'{entry["w"]}×{entry["h"]}' if entry.get("w") and entry.get("h") else "size unknown"


def facts_line(entry):
    """Maker, chip, size, controller and bus, touch: one line under the name."""
    inch = f' · {entry["inch"]}″' if entry.get("inch") else ""
    facts = [entry.get("maker") or "", entry.get("chip") or "chip unknown", size_of(entry) + inch,
             f'{entry.get("controller") or "unknown"} on {entry.get("bus") or "unknown bus"}', "touch" if entry.get("touch") else "no touch"]
    return " · ".join(filter(None, facts))


def known_issues(entry, board_file, extra, status, listed_ids):
    """The board file's install note, why it is not supported (pin numbers cut), sources that disagree, and an experimental board's caveat."""
    issues = [escape_html(board_file["install_note"])] if board_file.get("install_note") else []
    if entry["status"] == "unsupported" and entry.get("why"):
        issues.append(escape_html(PIN_NUMBER.sub("a pin", entry["why"])))
    for other in extra.get("disagrees") or []:
        named = f'<a href="../{escape_html(other["id"])}/">{escape_html(other["id"])}</a>' if other["id"] in listed_ids else escape_html(other["id"])
        issues.append(f'Its sources disagree with {named} on the {escape_html(", ".join(other.get("roles", [])))} pins.')
    if status == "experimental":
        issues.append("Not yet confirmed on a real screen: the first setups decide whether its pins are right.")
    return issues


def install_html(entry):
    if entry["status"] == "unsupported":
        return ('<p>This board cannot be installed yet (see Known issues). If you have one, the bring-up probe on the '
                '<a href="../../install/">install page</a> (Detect my board) records what it finds, which is how a board gets supported.</p>')
    return (f'<p>Plug the board into a computer with a USB data cable and open the install page in Chrome or Edge. It installs the panel '
            f'software, joins Wi-Fi and connects to Home Assistant.</p><p><a class="btn" href="../../install/?board={escape_html(entry["id"])}">'
            f'Install on {escape_html(entry["name"])}</a></p>')


def listing(items, empty):
    return f'<ul>{"".join(f"<li>{item}</li>" for item in items)}</ul>' if items else f"<p>{empty}</p>"


def board_page(entry, board_file, extra, licences, api, listed_ids):
    """One board's page; `board_file` is its YAML (verified or experimental), `extra` its catalogue record, either may be empty."""
    status = entry["status"] if entry["status"] == "unsupported" else entry["tier"]
    label, meaning = STATUS[status]
    urls = list(dict.fromkeys(filter(None, [*(extra.get("sources") or []), board_file.get("source"), board_file.get("schematic"), entry.get("source")])))
    description = f'{entry["name"]} ({entry.get("maker") or "board"}): {entry.get("chip") or "ESP32"}, {size_of(entry)} {entry.get("controller") or ""} display. Status: {label}.'
    sources = "".join(attribution(url, licences) for url in urls)
    return (head(f'{entry["name"]} · LumiLang board', description) +
            f'<p class="hint"><a href="../">All boards</a></p><h1>{escape_html(entry["name"])}</h1><p>{escape_html(facts_line(entry))}</p>\n'
            f'<section><h2>Status</h2><p><span class="badge {status}">{escape_html(label)}</span> {escape_html(meaning)}</p>'
            f'<p class="hint" id="confirmations" data-board="{escape_html(entry["id"])}" data-api="{escape_html(api or "")}">'
            f'Confirmation count: from the board service, when this page can reach it.</p></section>\n'
            f'<section><h2>How to install</h2>{install_html(entry)}</section>\n'
            f'<section><h2>Known issues</h2>{listing(known_issues(entry, board_file, extra, status, listed_ids), "None known.")}</section>\n'
            f'<section><h2>Sources</h2>{f"<ul>{sources}</ul>" if sources else "<p>None recorded.</p>"}'
            '<p class="hint">What this page says about the board is drawn from these sources under their licences. The setup lines and pin maps '
            'the install page uses are not published here.</p></section>\n' + COUNTS_JS + "</main></body></html>\n")


def index_page(listed):
    groups = [("Verified", [entry for entry in listed if entry["status"] != "unsupported" and entry["tier"] == "verified"]),
              ("Experimental", [entry for entry in listed if entry["status"] != "unsupported" and entry["tier"] != "verified"]),
              ("Not supported yet", [entry for entry in listed if entry["status"] == "unsupported"])]
    body = "".join(f'<section><h2>{escape_html(name)} ({len(entries)})</h2><ul>' + "".join(
        f'<li><a href="{escape_html(entry["id"])}/">{escape_html(entry["name"])}</a> <span class="hint">{escape_html(entry.get("chip") or "")}</span></li>' for entry in entries)
        + "</ul></section>\n" for name, entries in groups if entries)
    return (head("Boards · LumiLang", "Every ESP32 display board LumiLang knows: verified, experimental and not yet supported.") +
            '<h1>Boards</h1><p>Every board the <a href="../install/">install page</a> lists, with its status, how to install it and where its data comes from.</p>\n'
            + body + "</main></body></html>\n")


EXPIRED = (head("Support link expired · LumiLang", "This support link has expired.", robots="noindex,nofollow") +
           "<h1>This support link has expired</h1><p>A support page stays up for 14 days; its photos and notes are deleted after that. "
           "The board it was about could not be named, so this is where the link leads now.</p>"
           '<section><h2>Set up a board</h2><p>The <a href="../../install/">install page</a> installs the panel software and finds an '
           'unknown board’s configuration. The <a href="../../boards/">board list</a> says which boards are supported.</p></section>'
           "</main></body></html>\n")


def write(out, listed, board_files, api, root=ROOT):
    """Every page into `out` (the site root); returns how many board pages. Refuses an id that is not a safe path segment."""
    bad = [entry["id"] for entry in listed if not BOARD_ID.match(entry["id"])]
    if bad:
        raise SystemExit(f"refused: board ids that are not a safe path segment: {', '.join(bad)}")
    licences, extras, files = corpus_licences(root), catalogue_extras(root), {board["id"]: board for board in board_files}
    listed_ids = {entry["id"] for entry in listed}
    boards = out / "boards"
    boards.mkdir(parents=True, exist_ok=True)
    for entry in listed:
        (boards / entry["id"]).mkdir(exist_ok=True)
        (boards / entry["id"] / "index.html").write_text(board_page(entry, files.get(entry["id"], {}), extras.get(entry["id"], {}), licences, api, listed_ids))
    (boards / "index.html").write_text(index_page(listed))
    (boards / "index.json").write_text(json.dumps(sorted(entry["id"] for entry in listed), indent=0) + "\n")
    (out / "support" / "expired").mkdir(parents=True, exist_ok=True)
    (out / "support" / "expired" / "index.html").write_text(EXPIRED)
    return len(listed)
