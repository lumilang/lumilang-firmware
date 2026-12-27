"""The reference corpus on disk: corpus.yaml (schema and sources) and boards/<id>.yaml, one board per file.

Every reader loads through load_corpus and every writer goes through corpus_files, so the same corpus is always the
same bytes and a change to one board is a diff of one file. Needs PyYAML. @req HW-120
"""
from pathlib import Path

import yaml

LOADER = getattr(yaml, "CSafeLoader", yaml.SafeLoader)
METADATA = "corpus.yaml"
BOARDS = "boards"


def dump_yaml(node):
    return yaml.safe_dump(node, sort_keys=False, width=120, allow_unicode=True, default_flow_style=False)


def corpus_files(document):
    """{relative path: text} of the files that hold `document`."""
    files = {METADATA: dump_yaml({key: document[key] for key in document if key != "boards"})}
    for entry in document["boards"]:
        files[f"{BOARDS}/{entry['id']}.yaml"] = dump_yaml(entry)
    return files


def load_corpus(directory):
    """The document: metadata keys, then `boards` in id order."""
    directory = Path(directory)
    document = yaml.load((directory / METADATA).read_text(), Loader=LOADER)
    boards = [yaml.load(path.read_text(), Loader=LOADER) for path in (directory / BOARDS).glob("*.yaml")]
    document["boards"] = sorted(boards, key=lambda entry: entry["id"])
    return document


def stale_files(directory, files):
    """Paths under `directory` that differ from `files`: missing, changed, or present and unwanted."""
    directory = Path(directory)
    wanted = {directory / name: text for name, text in files.items()}
    present = {directory / METADATA, *(directory / BOARDS).glob("*.yaml")}
    return sorted((path for path, text in wanted.items() if not path.exists() or path.read_text() != text), key=str) \
        + sorted(present - set(wanted), key=str)


def write_corpus(directory, files):
    """Write `files` and remove the board files they no longer hold."""
    directory = Path(directory)
    (directory / BOARDS).mkdir(parents=True, exist_ok=True)
    for path in set((directory / BOARDS).glob("*.yaml")) - {directory / name for name in files}:
        path.unlink()
    for name, text in files.items():
        (directory / name).write_text(text)
