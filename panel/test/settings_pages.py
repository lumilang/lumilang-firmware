"""Where the Settings pages keep their entries, for the QEMU tests that tap through them (UI-211): the entries of the top
page by name, and the rows and facts of a page by the words a person reads. `widgets` are the tree's nodes as dicts."""

TILE = {name: f"set_tile_{index}" for index, name in enumerate(("wifi", "display", "navigation", "language", "updates", "about"))}


def _beside(widgets, label, value, words):
    """The number of the item whose `label` reads `words`, and what its `value` label says."""
    said = {node.get("name"): node.get("text") for node in widgets}
    index = next((name.rsplit("_", 1)[1] for name, text in said.items() if (name or "").startswith(label + "_") and text == words), None)
    return index, said.get(f"{value}_{index}")


def row(widgets, words, prefix="set_row"):
    """The id of the row that reads `words`, or None; the Display page's rows are `disp_row`."""
    index = _beside(widgets, prefix + "k", prefix + "v", words)[0]
    return None if index is None else f"{prefix}_{index}"


def switch(widgets, words):
    """The id of the switch row that reads `words`, or None."""
    return row(widgets, words, "set_switch")


def fact(widgets, words):
    """What the page says about `words`, or None."""
    return _beside(widgets, "set_factk", "set_factv", words)[1]
