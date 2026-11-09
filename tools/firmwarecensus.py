#!/usr/bin/env python3
"""firmwarecensus - the firmware and plugin flash each shipped image links beside LumiLang, per part, held to a baseline that every change to it records.

    firmwarecensus.py measure BUILD_DIR... [--format human|json]  firmware flash per part (tools/sizerecords.py)
    firmwarecensus.py check --built FILE [--base REV --pull N | --body FILE]
                                                  hold the images CI built to benchmarks/firmware-usage.json
    firmwarecensus.py record --why "ID: cause" | unknown [--at SHA] TARGET/PART=BYTES...
                                                  write figures into the baseline (a raise, a saving, a new part;
                                                  0 removes a part no longer linked)
    firmwarecensus.py lower --built FILE                write only the savings into the baseline, never a raise
    firmwarecensus.py selftest                          break each rule on a made-up image and expect a refusal

The other half of lumilangcensus.py, which has the method, the rules and the classification (FIRMWARE_OBJECT there): what
the panel firmware and its plugins link beside the LumiLang engine, the lumilang-remote plugin with the documents it embeds,
main's plug_view.c and plug_doc.c, and luminode_merge.c. Its figures are never in LumiLang's total and are optimised apart
from it. Held the same way: a part or the total past its baseline fails until `record` names the change, a raise past
256 B also needs a `Budget:` line, a saving only warns and the scheduled run lowers it. @req CAP-9
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lumilangcensus import FIRMWARE, main  # noqa: E402

if __name__ == "__main__":
    sys.exit(main(FIRMWARE, description=__doc__))
