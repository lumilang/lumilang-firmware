#!/usr/bin/env python3
"""idfcheck passes on the recorded ESP-IDF, and refuses another commit, a record by tag, and an image it cannot read."""
import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import idfcheck  # noqa: E402


class Check(unittest.TestCase):
    def verdict(self, record=None, **changed):
        """check's exit code and output, with the running image's facts taken from the record except those changed."""
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory, "idf-image.yml")
            path.write_text(record or idfcheck.RECORD.read_text())
            said = io.StringIO()
            with mock.patch.multiple(idfcheck, ROOT=Path(directory), RECORD=path), \
                    contextlib.redirect_stdout(said), contextlib.redirect_stderr(said):
                found = {**{key: idfcheck.read_record().get(key) for key in idfcheck.DERIVED}, **changed}
                with mock.patch.object(idfcheck, "derive", lambda: found):
                    try:
                        code = idfcheck.cmd_check(None)
                    except SystemExit as stop:
                        code = stop.code
            return code, said.getvalue()

    def test_the_recorded_toolchain_passes(self):
        self.assertEqual(self.verdict()[0], 0)

    def test_another_esp_idf_or_mbedtls_commit_fails_and_is_named(self):
        for field in idfcheck.COMPARED:
            code, said = self.verdict(**{field: "0" * 40})
            self.assertEqual(code, 1)
            self.assertIn(field, said)

    def test_a_record_by_tag_is_refused(self):
        text = idfcheck.RECORD.read_text()
        tagged = text.replace(idfcheck.read_record()["image_ref"], "espressif/idf:v6.1.1")
        self.assertNotEqual(tagged, text)
        self.assertEqual(self.verdict(tagged)[0], 1)

    def test_no_esp_idf_is_a_question_not_asked(self):
        with mock.patch.object(idfcheck, "idf_path", lambda: None), contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as stop:
                idfcheck.cmd_check(None)
        self.assertEqual(stop.exception.code, 2)

    def test_the_host_builds_the_recorded_mbedtls(self):   # @req LAB-30
        pin = idfcheck.ROOT / "panel" / "test" / "deps" / "mbedtls.json"
        self.assertEqual(json.loads(pin.read_text())["commit"], idfcheck.read_record()["mbedtls_commit"])


if __name__ == "__main__":
    unittest.main()
