#!/usr/bin/env python3
"""assert_sites - a failed LVGL check on the chip names its own site: every check calls the handler, and no two share one call.

    assert_sites.py link --built FILE      each image CI built (panel/sets/TARGET/ship/build/panel.elf)
    assert_sites.py elf ELF [--toolchain PREFIX]   one linked image, with the toolchain's objdump and addr2line
    assert_sites.py selftest               break each rule on made-up disassembly and expect a refusal

On the chip LV_ASSERT_HANDLER calls panel_lv_assert_fail() with no arguments, and the handler prints its return address
less one (panel/main/lvhook/lv_assert_hook.c), which tools/evidence_decode.py turns into file and line. That holds only
while, in the linked image:
  1. every reference to the handler is a call that returns an address (call0/4/8/12, callx after l32r, jal/jalr with a
     link register): a jump or tail call would leave the caller's caller in the return register;
  2. address − 1 of every call is inside the function that made it, and its line is known;
  3. every check that reaches a call (each branch into its block, and the branch it falls through from) has the call's
     own line in its inline chain, so cross-jumping never merged two checks into one call that names only one of them.
The handler printing address − 1 is checked in the source too. @req WEB-103
"""
import argparse
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from imagebudget import Refused, built_targets, checks_result  # noqa: E402
from lvglcensus import SETS, tool_of  # noqa: E402

HANDLER = "panel_lv_assert_fail"
HOOK_SOURCE = ROOT / "panel" / "main" / "lvhook" / "lv_assert_hook.c"
CHECK_MACRO = re.compile(r"\bLV_ASSERT\w*\s*\(")
LESS_ONE = re.compile(r"__builtin_return_address\(0\)\s*-\s*1\b")
FUNCTION_LINE = re.compile(r"^([0-9a-f]+) <([^>]+)>:$")
INSTRUCTION_LINE = re.compile(r"^\s*([0-9a-f]+):\s+(\S+)\s*(.*)$")
TARGET = re.compile(r"([0-9a-f]+) <([^>+]+)(\+0x[0-9a-f]+)?>")
CALLS = {"call0", "call4", "call8", "call12", "jal", "jalr", "c.jal", "c.jalr"}
INDIRECT_CALLS = {"callx0", "callx4", "callx8", "callx12"}
NEVER_FALL_THROUGH = {"j", "j.l", "jx", "jr", "c.j", "c.jr", "ret", "ret.n", "retw", "retw.n", "mret", "tail"}


def is_link_call(mnemonic, operands):
    """A call that leaves its return address in the link register: never jal/jalr into zero, which is a jump."""
    if mnemonic in INDIRECT_CALLS:
        return True
    return mnemonic in CALLS and not re.match(r"(zero|x0)\s*,", operands)


def is_transfer(row):
    """Ends a straight run of instructions: a branch, jump, call or return (a `b` mnemonic is a branch when it has a target)."""
    mnemonic = row["mnemonic"]
    return (mnemonic in CALLS or mnemonic in INDIRECT_CALLS or mnemonic in NEVER_FALL_THROUGH
            or (mnemonic.startswith("b") and row["target"] is not None) or mnemonic in {"loop", "loopnez", "loopgtz"})


def parse_disassembly(text):
    """[{name, start, instructions: [{address, mnemonic, operands, target, target_name, offset}]}] from objdump -d."""
    functions = []
    for line in text.splitlines():
        heading = FUNCTION_LINE.match(line)
        if heading:
            functions.append({"name": heading.group(2), "start": int(heading.group(1), 16), "instructions": []})
            continue
        found = INSTRUCTION_LINE.match(line)
        if not found or not functions or found.group(2).startswith("."):
            continue
        operands = found.group(3).split("#")[0].strip()
        target = TARGET.search(found.group(3))
        functions[-1]["instructions"].append({
            "address": int(found.group(1), 16), "mnemonic": found.group(2), "operands": operands,
            "target": int(target.group(1), 16) if target else None, "target_name": target.group(2) if target else None,
            "offset": target.group(3) if target else None})
    rows = [row for function in functions for row in function["instructions"]]   # a noreturn call may end its function
    for index, row in enumerate(rows):
        row["length"] = rows[index + 1]["address"] - row["address"] if index + 1 < len(rows) else None
    return [function for function in functions if function["instructions"]]


def literal_loads(function, literals):
    """Calls and other uses of a register an l32r filled from a literal that holds the handler's address."""
    uses = []
    rows = function["instructions"]
    for index, row in enumerate(rows):
        if row["mnemonic"] != "l32r" or row["target"] not in literals:
            continue
        register = row["operands"].split(",")[0].strip()
        use = next((later for later in rows[index + 1:] if re.search(rf"\b{register}\b", later["operands"])), None)
        uses.append((row, use, register))
    return uses


def within_symbols(functions, symbols):
    """FUNCTIONS without the rows past each symbol's size in `objdump -t` SYMBOLS: objdump runs a symbol on through code that
    has none (a binary blob's static functions, literal pools) and decodes it out of step, so those rows are no sites."""
    sizes = {int(start, 16): int(size, 16) for start, size in re.findall(r"^([0-9a-f]+)\s.*\sF\s+\S+\s+([0-9a-f]+)\s+\S+$", symbols, re.M)}
    for function in functions:
        size = sizes.get(function["start"])
        if size:
            function["instructions"] = [row for row in function["instructions"] if row["address"] < function["start"] + size]
    return [function for function in functions if function["instructions"]]


RESYNC_BYTES = 64   # objdump falls back in step within a few instructions of a branch target it ran past


def out_of_step(function):
    """The branch targets inside FUNCTION that start no decoded row: objdump ran on through the padding after a jump and decoded
    the code there out of step, so the rows around such a target are not the instructions the chip runs."""
    rows = function["instructions"]
    starts = {row["address"] for row in rows}
    first, last = rows[0]["address"], rows[-1]["address"]
    return sorted({row["target"] for row in rows if is_transfer(row) and row["target"] is not None
                   and first < row["target"] <= last and row["target"] not in starts})


def refers_to_handler(function, literals):
    return any(row["target_name"] == HANDLER or (row["mnemonic"] == "l32r" and row["target"] in literals) for row in function["instructions"])


def padding_start(rows, target):
    """Where the rows decoded out of step before TARGET begin: past the last jump before it, else at the row TARGET lands in."""
    before = [row for row in rows if row["address"] < target]
    jump = next((row for row in reversed(before) if row["mnemonic"] in NEVER_FALL_THROUGH), None)
    if jump:
        return jump["address"] + 1
    return before[-1]["address"] if before else target


def decoded_again(rows, target, decode):
    """ROWS with those from padding_start() to where both decodes agree replaced by decode(start, stop)'s rows from TARGET."""
    fresh = [row for row in decode(target, target + RESYNC_BYTES) if row["address"] >= target]
    starts = {row["address"] for row in rows}
    merge = next((row["address"] for row in fresh if row["address"] in starts), target + RESYNC_BYTES)
    cut = padding_start(rows, target)
    kept = [row for row in rows if not cut <= row["address"] < merge] + [row for row in fresh if row["address"] < merge]
    return sorted(kept, key=lambda row: row["address"])


def resynchronised(function, decode):
    """FUNCTION decoded again from each target out_of_step() names, with decode(start, stop) giving the rows from START: the rows
    objdump made of the padding between the jump before a target and the point where both decodes agree are dropped."""
    for target in out_of_step(function):
        function["instructions"] = decoded_again(function["instructions"], target, decode)
    rows = function["instructions"]
    for row, after in zip(rows, rows[1:]):
        row["length"] = after["address"] - row["address"]
    return function


def direct_sites(function, handler_address):
    """(calls, failures) of the rows in FUNCTION that name the handler as their target."""
    calls, failures = [], []
    for row in function["instructions"]:
        if row["target_name"] != HANDLER or row["mnemonic"] == "l32r":   # an l32r names its literal's address; literal_loads reads it
            continue
        where = f"{function['name']}+{row['address'] - function['start']:#x}"
        if row["offset"] or row["target"] != handler_address:
            failures.append(f"{where}: {row['mnemonic']} into the handler's middle")
        elif is_link_call(row["mnemonic"], row["operands"]):
            calls.append((function, row))
        else:
            failures.append(f"{where}: {row['mnemonic']} jumps to the handler instead of calling it, so its return address is not this site")
    return calls, failures


def handler_sites(functions, handler_address, literals):
    """(calls, failures): every call of the handler, and every other reference to it."""
    calls, failures = [], []
    for function in functions:
        if function["start"] == handler_address:
            continue
        direct_calls, direct_failures = direct_sites(function, handler_address)
        calls += direct_calls
        failures += direct_failures
        for load, use, register in literal_loads(function, literals):
            if use and use["mnemonic"] in INDIRECT_CALLS and use["operands"].strip() == register:
                calls.append((function, use))
            else:
                failures.append(f"{function['name']}+{load['address'] - function['start']:#x}: the handler's address is loaded and "
                                f"used by {use['mnemonic'] if use else 'nothing seen'}, not called")
    return calls, failures


def predecessors(function, call):
    """The block that ends in CALL, and the instructions that enter it: each branch to its start, and the one it falls
    through from."""
    rows = function["instructions"]
    entered = {row["target"] for row in rows if row["target"] is not None and row["address"] != call["address"]}
    index = rows.index(call)
    start = index
    while start > 0 and rows[start]["address"] not in entered and not is_transfer(rows[start - 1]):
        start -= 1
    block_start = rows[start]["address"]
    enter = [row for row in rows if row["target"] == block_start and row is not call and is_transfer(row)]
    if start > 0:
        before = rows[start - 1]
        ends_flow = before["mnemonic"] in NEVER_FALL_THROUGH or before["target_name"] == HANDLER
        if not ends_flow and not re.match(r"(zero|x0)\s*,", before["operands"]):
            enter.append(before)
    return enter


def check_of(chain, read_line):
    """The frame of CHAIN, innermost first, whose source line holds an LVGL check; None when the chain is the condition
    a check computes (its branch carries that line). A line that cannot be read is a refusal, never a pass."""
    for _, place in chain:
        file, _, number = place.rpartition(":")
        text = read_line(file, int(number)) if number.isdigit() else None
        if text is None:
            raise Refused(f"cannot read {place} to tell a check from the condition it computes")
        if CHECK_MACRO.search(text):
            return place
    return None


def shared_failures(where, function, call, chain, lines, read_line):
    """Rule 3: a check other than the call's own that branches into it (or falls through to it) shares the call."""
    site = chain[0][1]
    others = {check_of(lines.get(entry["address"]) or [], read_line) for entry in predecessors(function, call)
              if site not in [frame[1] for frame in lines.get(entry["address"]) or []]}
    own = check_of(chain, read_line)
    return [f"{where}: the check at {other} reaches the call that names {own or site}, so two checks share one call"
            for other in sorted(others - {None, own})]


def call_failures(function, call, lines, read_line):
    """Rules 2 and 3 for one call; LINES maps an address to its inline chain of (function, file:line), innermost first."""
    where = f"{function['name']}+{call['address'] - function['start']:#x}"
    if call["length"] is None:
        return [f"{where}: the call ends the disassembly, so its return address cannot be placed"]
    asked = call["address"] + call["length"] - 1
    chain = lines.get(asked) or []
    if not chain or chain[0][1].startswith("??") or chain[0][1].endswith(":0"):
        return [f"{where}: address − 1 ({asked:#x}) decodes to no line"]
    named = re.split(r"[.$]", function["name"])[0]   # a clone's symbol (lv_x.part.0, lv_x$part$0) is lv_x in the line table
    failures = [] if any(frame[0] == named for frame in chain) else [f"{where}: address − 1 decodes to {chain[-1][0]}, not to {named}"]
    return failures + shared_failures(where, function, call, chain, lines, read_line)


def site_failures(calls, lines, read_line):
    """Rules 2 and 3 for each call."""
    return [failure for function, call in calls for failure in call_failures(function, call, lines, read_line)]


# The folders an image's own sources are in: a path of another checkout is only looked up below one of them.
SOURCE_FOLDERS = ("components", "loader", "lumilang", "lumilang-engine", "panel", "plugin", "probe")


def source_reader(root):
    """read_line(file, number) over the build's sources; a path from another checkout (ccache, a renamed repository) maps into
    this one by its longest tail that starts at a source folder and names a file here, and a `..` through a build directory that is gone is resolved by name."""
    cache = {}

    def in_this_checkout(file):
        parts = Path(os.path.normpath(file)).parts
        return [root.joinpath(*parts[first:]) for first in range(1, len(parts) - 1) if parts[first] in SOURCE_FOLDERS]

    def read_line(file, number):
        if file not in cache:
            candidates = [Path(file), Path(os.path.normpath(file))]
            if "/managed_components/" in file:
                tail = file.split("/managed_components/", 1)[1]
                candidates += [root / "panel" / "managed_components" / tail, root / "lumilang" / "minimal" / "managed_components" / tail]
            found = next((path for path in candidates + in_this_checkout(file) if path.is_file()), None)
            cache[file] = found.read_text(errors="replace").splitlines() if found else None
        text = cache[file]
        return text[number - 1] if text is not None and 0 < number <= len(text) else None
    return read_line


def asked_addresses(calls):
    addresses = set()
    for function, call in calls:
        if call["length"] is not None:
            addresses.add(call["address"] + call["length"] - 1)
        addresses.update(entry["address"] for entry in predecessors(function, call))
    return sorted(addresses)


def parse_line_output(text):
    """addr2line -a -f -i -C output: {address: [(function, file:line), ...]}, innermost frame first."""
    chains, current = {}, None
    rows = text.splitlines()
    index = 0
    while index < len(rows):
        row = rows[index].strip()
        if re.fullmatch(r"0x[0-9a-f]+", row):
            current = int(row, 16)
            chains[current] = []
            index += 1
            continue
        if current is not None and index + 1 < len(rows):
            chains[current].append((row, rows[index + 1].strip().split(" (discriminator")[0]))
            index += 2
            continue
        index += 1
    return chains


def elf_words(path, address_wanted):
    """Addresses in the image's allocated sections whose 4-byte word holds ADDRESS_WANTED (Xtensa's l32r literals)."""
    data = Path(path).read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 1:
        raise Refused(f"{path} is not a 32-bit ELF")
    section_offset, = struct.unpack_from("<I", data, 0x20)
    entry_size, count = struct.unpack_from("<HH", data, 0x2E)
    found = set()
    wanted = struct.pack("<I", address_wanted)
    for index in range(count):
        _, kind, flags, address, offset, size = struct.unpack_from("<IIIIII", data, section_offset + index * entry_size)
        if kind != 1 or not flags & 2:   # SHT_PROGBITS, SHF_ALLOC
            continue
        body = data[offset:offset + size]
        position = body.find(wanted)
        while position != -1:
            if position % 4 == 0:
                found.add(address + position)
            position = body.find(wanted, position + 1)
    return found


def check_elf(elf, disassembler, line_tool):
    """Every rule on one linked image; returns (failures, number of calls)."""
    symbols = subprocess.run([disassembler, "-t", str(elf)], capture_output=True, text=True, check=True).stdout
    found = re.search(rf"^([0-9a-f]+)\s.*\s{HANDLER}$", symbols, re.M)
    if not found:
        linked_lvgl = re.search(r"\slv_init$", symbols, re.M)
        return ([f"{elf}: LVGL is linked without {HANDLER}, so a failed check prints nothing"] if linked_lvgl else []), 0
    handler_address = int(found.group(1), 16)
    text = subprocess.run([disassembler, "-d", "--no-show-raw-insn", str(elf)], capture_output=True, text=True, check=True).stdout
    functions, literals = within_symbols(parse_disassembly(text), symbols), elf_words(elf, handler_address)

    def decode(start, stop):
        ranged = subprocess.run([disassembler, "-d", "--no-show-raw-insn", f"--start-address={start:#x}", f"--stop-address={stop:#x}", str(elf)],
                                capture_output=True, text=True, check=True).stdout
        return [row for function in parse_disassembly(ranged) for row in function["instructions"]]
    functions = [resynchronised(function, decode) if refers_to_handler(function, literals) else function for function in functions]
    calls, failures = handler_sites(functions, handler_address, literals)
    if not calls:
        failures.append(f"{elf}: no LVGL check calls {HANDLER}: the check that finds them is broken, or LV_ASSERT_HANDLER changed")
    addresses = asked_addresses(calls)
    output = subprocess.run([line_tool, "-a", "-f", "-i", "-e", str(elf), *[hex(address) for address in addresses]],
                            capture_output=True, text=True, check=True).stdout if addresses else ""
    return failures + site_failures(calls, parse_line_output(output), source_reader(ROOT)), len(calls)


def source_failures(text):
    return [] if LESS_ONE.search(text) else [f"{HOOK_SOURCE.relative_to(ROOT)} no longer prints __builtin_return_address(0) - 1: "
                                             "the raw return address of a call that ends its function names the next function"]


def report(failures, success):
    print("\n".join(f"FAIL  {line}" for line in failures) or f"ok: {success}")
    return 1 if failures else 0


def command_link(arguments):
    failures, counted = source_failures(HOOK_SOURCE.read_text()), []
    for target in built_targets(arguments.built):
        build = SETS / target / "ship" / "build"
        elf = build / "panel.elf"
        if not elf.is_file():
            raise Refused(f"{elf} is missing: the image was not linked there")
        target_failures, calls = check_elf(elf, tool_of(build, "CMAKE_OBJDUMP"), tool_of(build, "CMAKE_ADDR2LINE"))
        failures += [f"{target}: {line}" for line in target_failures]
        counted.append(f"{target} {calls}")
    return report(failures, "every LVGL check calls the handler at its own site (" + ", ".join(counted) + ")")


def command_elf(arguments):
    prefix = arguments.toolchain or ""
    failures, calls = check_elf(Path(arguments.elf), prefix + "objdump", prefix + "addr2line")
    return report(source_failures(HOOK_SOURCE.read_text()) + failures, f"{calls} calls, each at its own site")


MADE_UP = """
42000000 <lv_one>:
42000000:	bnez	a0,4200000c <lv_one+0xc>
42000004:	jal	42000100 <panel_lv_assert_fail>
42000008:	nop
4200000c:	beqz	a1,42000014 <lv_one+0x14>
42000010:	ret
42000014:	jal	42000100 <panel_lv_assert_fail>
42000018:	nop

42000100 <panel_lv_assert_fail>:
42000100:	addi	sp,sp,-16
42000104:	ret
"""


def refused(action):
    try:
        action()
    except Refused:
        return True
    return False


def command_selftest(_arguments):
    lines = {0x42000007: [("lv_one", "lv_a.c:10")], 0x42000000: [("lv_one", "lv_a.c:10")],
             0x42000017: [("lv_one", "lv_a.c:20")], 0x4200000c: [("lv_one", "lv_a.c:20")]}

    source = {("lv_a.c", 10): "    LV_ASSERT(a != NULL);", ("lv_a.c", 20): "    LV_ASSERT_NULL(b);", ("lv_a.c", 19): "    if(x ||",
              ("lv_a.c", 30): "    LV_ASSERT_MSG(c, \"c\");", ("lv_b.c", 5): "    LV_ASSERT(d);"}

    def failures_of(text, line_map, literals=frozenset(), sizes="", decode=None):
        functions = within_symbols(parse_disassembly(text), sizes)
        functions = [resynchronised(function, decode) for function in functions] if decode else functions
        calls, found = handler_sites(functions, 0x42000100, literals)
        return found + site_failures(calls, line_map, lambda file, number: source.get((file, number)))

    merged = {**lines, 0x4200000c: [("lv_one", "lv_a.c:30")]}
    tail = MADE_UP.replace("42000014:	jal	42000100", "42000014:	j	42000100")
    zero = MADE_UP.replace("42000014:	jal	42000100", "42000014:	jal	zero,42000100")
    loaded = MADE_UP.replace("42000014:	jal	42000100 <panel_lv_assert_fail>", "42000014:	l32r	a8, 42000200 <lv_one+0x200>\n4200001a:	jx	a8")
    called = MADE_UP.replace("42000014:	jal	42000100 <panel_lv_assert_fail>", "42000014:	l32r	a8, 42000200 <lv_one+0x200>\n42000016:	callx8	a8")
    called_lines = {**lines, 0x42000017: [("lv_one", "lv_a.c:20")]}
    condition = {**lines, 0x4200000c: [("lv_one", "lv_a.c:19")]}
    unread = {**lines, 0x4200000c: [("lv_one", "lv_a.c:18")]}
    unknown = {**lines, 0x42000017: [("??", "??:0")]}
    elsewhere = {**lines, 0x42000017: [("lv_two", "lv_b.c:5")], 0x4200000c: [("lv_two", "lv_b.c:5")]}
    # The padding after a jump decoded out of step, as objdump did in shape_update on esp32s3-4mb: the branch into 0x42000028
    # lands inside the row at 0x42000026, and the call it makes of the next bytes names the handler's middle.
    padded = MADE_UP.replace("\n42000100 <panel_lv_assert_fail>:", """
42000020 <lv_two>:
42000020:	beqz	a2,42000028 <lv_two+0x8>
42000023:	j	42000030 <lv_two+0x10>
42000026:	mull	a0,a0,a0
42000029:	call4	42000102 <panel_lv_assert_fail+0x2>
4200002c:	nop
42000030:	ret

42000100 <panel_lv_assert_fail>:""")

    def in_step(start, _stop, at_target="42000028:	l32i	a8,a1,188"):
        return [row for function in parse_disassembly(f"{start:x} <lv_two+0x8>:\n{at_target}\n4200002c:	nop\n")
                for row in function["instructions"]]
    real = lambda start, stop: in_step(start, stop, "42000028:	call4	42000102 <panel_lv_assert_fail+0x2>")
    checks = [
        ("two calls, each reached by its own check, pass", not failures_of(MADE_UP, lines)),
        ("padding a jump leaves, decoded out of step, is refused when it is not decoded again",
         any("lv_two+0x9: call4 into the handler's middle" in line for line in failures_of(padded, lines))),
        ("padding decoded again from the branch target that lands inside it is no site", not failures_of(padded, lines, decode=in_step)),
        ("code decoded again from that target is still checked",
         any("lv_two+0x8: call4 into the handler's middle" in line for line in failures_of(padded, lines, decode=real))),
        ("a function decoded in step is left as it is",
         [row["address"] for row in resynchronised(parse_disassembly(MADE_UP)[0], None)["instructions"]]
         == [row["address"] for row in parse_disassembly(MADE_UP)[0]["instructions"]]),
        ("a branch from another line into a call is a merge", any("share one call" in line for line in failures_of(MADE_UP, merged))),
        ("a branch from the line of the condition a check computes is the check's own",
         not failures_of(MADE_UP, condition)),
        ("a branch whose line cannot be read is a refusal", refused(lambda: failures_of(MADE_UP, unread))),
        ("a jump to the handler is refused", any("jumps to the handler" in line for line in failures_of(tail, lines))),
        ("jal into zero is a jump", any("jumps to the handler" in line for line in failures_of(zero, lines))),
        ("a literal load used by a jump is refused", any("not called" in line for line in failures_of(loaded, lines, {0x42000200}))),
        ("a literal load used by callx8 is a call", not failures_of(called, called_lines, {0x42000200})),
        ("an l32r whose literal address falls in the handler is no site (objdump out of step after fill)",
         not failures_of(MADE_UP.replace("42000008:	nop", "42000008:	l32r	a0, 42000108 <panel_lv_assert_fail+0x8>"), lines)),
        ("a row past its symbol's size is no site",
         not failures_of(MADE_UP.replace("42000018:	nop\n", "42000018:	nop\n4200001c:	call4	42000102 <panel_lv_assert_fail+0x2>\n"), lines,
                         sizes="42000000 l     F .text\t0000001c lv_one\n")),
        ("the same row inside its symbol is refused",
         any("handler's middle" in line for line in
             failures_of(MADE_UP.replace("42000018:	nop\n", "42000018:	j	42000102 <panel_lv_assert_fail+0x2>\n"), lines))),
        ("address − 1 with no line is refused", any("no line" in line for line in failures_of(MADE_UP, unknown))),
        ("a call that ends its function takes its length from the next one",
         not failures_of(MADE_UP.replace("42000018:	nop\n", "\n42000018 <lv_two>:\n42000018:	nop\n"), lines)),
        ("address − 1 in another function is refused", any("not to lv_one" in line for line in failures_of(MADE_UP, elsewhere))),
        ("the source must print address − 1", bool(source_failures("__builtin_return_address(0)")) and not source_failures(HOOK_SOURCE.read_text())),
        ("a source path through a build directory that is gone is read",
         source_reader(ROOT)(str(ROOT / "panel/gone/build/../../../tools/assert_sites.py"), 1) == "#!/usr/bin/env python3"),
        ("a source path of a checkout under another repository name is read from this one",
         source_reader(ROOT)("/work/old-name/old-name/panel/gone/build/../../main/main.c", 1)
         == (ROOT / "panel/main/main.c").read_text().splitlines()[0]),
        ("a tail outside the source folders is not taken for a file here",
         source_reader(ROOT)("/old/build/tools/assert_sites.py", 1) is None),
        ("a bare file name is not guessed from another path", source_reader(ROOT)("/work/old-name/CLAUDE.md", 1) is None),
        ("addr2line's chains parse, innermost first",
         parse_line_output("0x42000007\nlv_inner\nlv_a.c:10\nlv_one\nlv_a.c:99 (discriminator 1)\n")
         == {0x42000007: [("lv_inner", "lv_a.c:10"), ("lv_one", "lv_a.c:99")]}),
    ]
    return checks_result(checks)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("link").add_argument("--built", required=True, help="a file naming each image CI built, one per line")
    one = commands.add_parser("elf")
    one.add_argument("elf")
    one.add_argument("--toolchain", help="the binutils prefix, e.g. xtensa-esp32s3-elf-")
    commands.add_parser("selftest")
    arguments = parser.parse_args(argv)
    try:
        return {"link": command_link, "elf": command_elf, "selftest": command_selftest}[arguments.command](arguments)
    except Refused as why:
        print(f"REFUSED  {why}")
        return 2


if __name__ == "__main__":
    sys.exit(main())
