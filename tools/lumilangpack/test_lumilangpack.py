#!/usr/bin/env python3
"""lumilangpack and lumibundle.py: what the compositor writes reads back, and what it must refuse it refuses, by name.
The C reader is held to the same bytes by panel/test/test_lumibundle.py. @req FMT-14"""
import base64
import hashlib
import json
import re
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(HERE))

import lumilangpack  # noqa: E402
import lumilangsplit  # noqa: E402
import packdocument  # noqa: E402
from lumibundle import MAX_ENTRIES, BundleError, Entry, decode, pack, parse, read  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import lumilangvalues as fv  # noqa: E402

PICTURE = bytes([0x19, 0x12, 0, 0, 8, 0, 8, 0]) + bytes(range(256)) * 4


def doc_with(*srcs):
    return {"lumilang": 1, "id": "t", "root": {"type": "col", "children": [
        {"type": "image", "alt": "a", "src": s} for s in srcs]}}


def inline(raw):
    return {"data": base64.b64encode(raw).decode()}


class Pack(unittest.TestCase):
    def test_round_trip_keeps_store_paths_and_bytes(self):
        bindings = {"format": 1, "ports": []}
        b = lumilangpack.build(doc_with("mdi:home"), {"default": {"t": 1}}, bindings)
        head, got = read(b)
        names = {e.name: (e.role, d) for e, d in got}
        self.assertEqual(set(names), {"main.lumi.json", "state/default.json", "bindings.json", "bundle.json"})
        self.assertEqual(json.loads(names["main.lumi.json"][1]), doc_with("mdi:home"))
        self.assertEqual(json.loads(names["bindings.json"][1]), bindings)
        self.assertEqual(head["entries"], 4)
        self.assertEqual(head["sha256"], hashlib.sha256(b[:int.from_bytes(b[28:32], "little")]).hexdigest())

    def test_inline_pictures_become_one_asset_each_by_hash(self):
        other = PICTURE[:-1] + b"\x01"
        b = lumilangpack.build(doc_with(inline(PICTURE), inline(PICTURE), inline(other)))
        _, got = read(b)
        doc = json.loads(next(d for e, d in got if e.role == "document"))
        srcs = [c["src"] for c in doc["root"]["children"]]
        self.assertEqual(srcs[0], f"sha256:{hashlib.sha256(PICTURE).hexdigest()}")
        self.assertEqual(srcs[0], srcs[1])
        assets = {e.name: d for e, d in got if e.role == "image"}
        self.assertEqual(len(assets), 2)
        self.assertEqual(assets[f"assets/{hashlib.sha256(PICTURE).hexdigest()}"], PICTURE)

    def test_a_picture_that_does_not_halve_is_stored_to_be_drawn_in_place(self):
        noise = bytes([0x19, 0x12, 0, 0]) + b"".join(hashlib.sha256(bytes([i])).digest() for i in range(64))
        _, got = parse(lumilangpack.build(doc_with(inline(noise), inline(PICTURE))))
        codecs = {e.name: e.codec for e in got if e.role == "image"}
        self.assertEqual(codecs[f"assets/{hashlib.sha256(noise).hexdigest()}"], "none")
        self.assertEqual(codecs[f"assets/{hashlib.sha256(PICTURE).hexdigest()}"], "deflate")

    def test_a_board_without_psram_gets_nothing_to_decode(self):
        _, got = parse(lumilangpack.build(doc_with(inline(PICTURE)), {"default": {"t": "x" * 400}}, device="internal"))
        self.assertEqual({e.codec for e in got}, {"none"})

    def test_the_class_budget_is_the_default_limit(self):
        big = doc_with(*[inline(bytes([0x19]) + bytes([i]) * 4000) for i in range(30)])
        lumilangpack.build(big)
        with self.assertRaises(BundleError) as cm:
            lumilangpack.build(big, device="internal")
        self.assertIn("internal class", str(cm.exception))

    def test_unpack_gives_the_store_files_back(self):
        with tempfile.TemporaryDirectory() as tmp:
            doc, out = Path(tmp, "d.json"), Path(tmp, "b.fbnd")
            doc.write_text(json.dumps(doc_with(inline(PICTURE))))
            self.assertEqual(lumilangpack.main(["pack", str(doc), "-o", str(out)]), 0)
            self.assertEqual(lumilangpack.main(["unpack", str(out), "-d", str(Path(tmp, "u"))]), 0)
            sha = hashlib.sha256(PICTURE).hexdigest()
            self.assertEqual(Path(tmp, "u", "assets", sha).read_bytes(), PICTURE)
            self.assertEqual(json.loads(Path(tmp, "u", "main.lumi.json").read_text())["root"]["children"][0]["src"],
                             f"sha256:{sha}")

    def test_identical_bytes_are_stored_once(self):
        one = pack([Entry("a", "notes", b"x" * 300), Entry("b", "notes", b"x" * 300)])
        two = pack([Entry("a", "notes", b"x" * 300)])
        self.assertLess(len(one) - len(two), 300)

    def test_refusals_name_the_reason(self):
        cases = {
            "bundle-use": lambda: lumilangpack.build({"lumilang": 1, "id": "t", "use": {"ha": "ha@4"}, "root": {}}),
            "bundle-image": lambda: lumilangpack.build(doc_with(inline(b"PNG"))),
            "bundle-image ": lambda: lumilangpack.build(doc_with({"data": "not base64!"})),
            "bundle-budget": lambda: lumilangpack.build(doc_with("mdi:home"), budget=64),
            "bundle-duplicate": lambda: pack([Entry("a", "notes", b"1"), Entry("a", "notes", b"2")]),
            "bundle-name": lambda: pack([Entry("../x", "notes", b"1")]),
            "bundle-role": lambda: pack([Entry("a", "plugin", b"1")]),
            "bundle-entries": lambda: pack([Entry(f"n{i:04}", "notes", b"") for i in range(MAX_ENTRIES + 1)]),
        }
        for code, fn in cases.items():
            with self.subTest(code), self.assertRaises(BundleError) as cm:
                fn()
            self.assertEqual(cm.exception.code, code.strip())

    def test_a_signature_is_carried_over_the_bundle_id(self):
        signed = pack([Entry("a", "notes", b"1")], (1, b"s" * 64))
        head, _ = parse(signed)
        self.assertTrue(head["signed"])
        self.assertEqual(signed[-32 - 4 - 64:-32 - 4], b"s" * 64)
        self.assertEqual(head["sha256"], hashlib.sha256(signed[:int.from_bytes(signed[28:32], "little")]).hexdigest())

    def test_examples_pack_smaller_than_their_text(self):
        for ex in ("thermostat/thermostat", "energy_house/energy_house"):
            path = ROOT / "lumilang" / "examples" / f"{ex}.lumi.json"
            with self.subTest(ex):
                self.assertLess(len(lumilangpack.build(json.loads(path.read_text()))), path.stat().st_size)


EXAMPLES = ROOT / "lumilang" / "examples"
SPLIT = ["torture_home", "pages", "pages_sonos"]


def example(name):
    return json.loads((EXAMPLES / name / f"{name}.lumi.json").read_text())


def no_empty_components(doc):
    return {k: v for k, v in doc.items() if not (k == "components" and not v)}


class Split(unittest.TestCase):
    """--screens (DESIGN.md E): a document's head and screens, each joined back alone or all together."""

    def test_all_screens_joined_is_the_document(self):
        for name in SPLIT:
            doc = example(name)
            pieces = lumilangsplit.fragments(doc)
            ids = [s["screen"] for s in json.loads(pieces["doc/index"])["screens"]]
            self.assertGreaterEqual(len(ids), 4, name)
            self.assertEqual(json.loads(lumilangsplit.join(pieces, ids)), doc, name)

    def test_each_screen_alone_is_the_head_with_that_screen(self):
        for name in SPLIT:
            doc = example(name)
            pieces = lumilangsplit.fragments(doc)
            head, screens, shared, needs = lumilangsplit.split(doc)
            for sid in screens:
                alone = json.loads(lumilangsplit.join(pieces, [sid]))
                self.assertEqual(no_empty_components(alone),
                                 no_empty_components(lumilangsplit.compose(head, screens, shared, needs, [sid])), (name, sid))
                holder, idx = lumilangsplit.find_screens(alone["root"])
                kept = [holder["children"][i]["id"] for i in idx if holder["children"][i].get("children")]
                self.assertEqual(kept, [sid], (name, sid))

    def test_a_document_without_a_screen_set_is_not_split(self):
        self.assertIsNone(lumilangsplit.fragments(example("energy_house")))
        b = lumilangpack.build(example("energy_house"), screens=True, budget=1 << 30)
        self.assertIn("main.lumi.json", {e.name for e, _ in read(b)[1]})

    def test_a_shared_component_is_an_entry_of_its_own(self):
        doc = {"lumilang": 1, "id": "t", "components": {
                   "dot": {"root": {"type": "box", "width": 4, "height": 4}},
                   "only1": {"root": {"type": "label", "text": "one"}}},
               "root": {"type": "col", "children": [
                   {"type": "col", "id": "a", "hidden": fv.calc("page != 1"),
                    "children": [{"type": "dot"}, {"type": "only1"}]},
                   {"type": "col", "id": "b", "hidden": fv.calc("page != 2"), "children": [{"type": "dot"}]}]}}
        pieces = lumilangsplit.fragments(doc)
        self.assertEqual(json.loads(b"{" + pieces["doc/component/dot"] + b"}"), {"dot": doc["components"]["dot"]})
        self.assertIn("doc/screen/a.components", pieces)
        self.assertNotIn("doc/screen/b.components", pieces)
        self.assertEqual(json.loads(lumilangsplit.join(pieces, ["a", "b"])), doc)
        self.assertEqual(set(json.loads(lumilangsplit.join(pieces, ["b"]))["components"]), {"dot"})

    def test_index_keys_are_none_of_the_schemas(self):
        """The engine reads doc/index by member name; a schema key would be classified, and its value with it."""
        ids = (ROOT / "lumilang/engine/generated/lumilang_ids.h").read_text()
        schema_keys = {m.lower() for m in re.findall(r"\bLUMIK_([A-Z0-9_]+)\b", ids)}
        index = json.loads(lumilangsplit.fragments(example("pages"))["doc/index"])
        keys = set(index) | {k for s in index["screens"] for k in s}
        self.assertEqual(keys & schema_keys, set())

    def test_packed_with_screens_roles(self):
        b = lumilangpack.build(example("pages"), screens=True)
        roles = {e.name: e.role for e, _ in read(b)[1]}
        self.assertEqual(roles["doc/head"], "document")
        self.assertEqual(roles["doc/index"], "index")
        self.assertEqual(roles["doc/screen/p4"], "fragment")
        self.assertNotIn("main.lumi.json", roles)
        manifest = json.loads(next(d for e, d in read(b)[1] if e.name == "bundle.json"))
        self.assertEqual((manifest["document"], manifest["split"]), ("doc/head", True))

    def test_a_packed_document_is_one_entry_a_small_window_reads(self):
        with tempfile.TemporaryDirectory() as tmp:
            document = doc_with({"text": "a line that comes back. " * 400})
            source = Path(tmp, "view.lumi.json")
            source.write_text(json.dumps(document, indent=1))
            _, got = parse(packdocument.packed(source))
            self.assertEqual([(e.role, json.loads(decode(e))) for e in got], [("document", document)])
            self.assertEqual(packdocument.main(["packdocument", str(source), str(Path(tmp, "out"))]), 0)
            stored = Path(tmp, "out").read_bytes()
            self.assertEqual(stored, packdocument.packed(source))
            source.write_text("{")
            self.assertEqual(packdocument.main(["packdocument", str(source), str(Path(tmp, "out"))]), 2)

    def test_a_component_names_the_documents_it_packs(self):
        cmake = '# plug_documents("no.json")\nplug_documents("a.json" "b.json")\nif(X)\n    plug_documents("c.json")\nendif()\n'
        self.assertEqual(packdocument.named(cmake), ["a.json", "b.json", "c.json"])


if __name__ == "__main__":
    unittest.main()
