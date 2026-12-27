# PLG-65 — A module that imports a verb which waits was built to suspend, and the build proves it from the bytes

## need

PLG-64 lets a module suspend instead of blocking the shared interpreter, with
the build deriving asyncify's scope. A scope can still arrive wrong in three
measured ways (PLG-64's study). Two are silent: an
ignore-indirect flag with a blocking call behind a function pointer, and an
only-list that names the blocking function but not its callers. Both give no
suspension, no trap and a wrong answer (23,830 where 3,159 was correct); the
third, `--asyncify` forgotten, is loud. Each builds clean and boots.

Recording what the build used would record an intention, which is what failed,
so the check is on the bytes: an instrumented function consults a state
global, visible even with names stripped. A fourth way is cost: inlining can
take a 4.3 KB module from no overhead to 3.5x its code and +117% interpreter
time, so cost is ratcheted. The gate is bounded by what has been observed.

## accepts

- a module importing a verb its publisher declared blocking must carry the five `asyncify_*` exports, and a module that does not is refused by name, at build time, where the module is made
- every function that can reach a blocking import — directly, or through any chain of calls — must be instrumented; that is what a correct scope produces and what both silent misconfigurations break
- a function containing `call_indirect` is held to the same rule, because default asyncify instruments it on the assumption that an indirect call may reach anything, and `asyncify-ignore-indirect` is precisely the removal of that assumption
- instrumentation is recognised from the bytes: the state global is read out of `asyncify_get_state`'s own body, so nothing depends on a name section, a build-emitted manifest, or a flag anybody wrote down
- a refusal names the function and prints the chain from it to the blocking import, because a gate that says only "no" is a gate people switch off
- a module whose `asyncify_get_state` this cannot read is refused rather than guessed at — an unrecognised shape is a gap, and a gap that passes is worse than no check
- a module importing no blocking verb is unaffected and pays nothing; that is every module in the tree today
- the instrumented fraction of every built module is measured, committed, and may only go down without somebody saying why — `complexcheck.py`'s contract, applied to instrumented bytes
- the measurement excludes the five functions the asyncify pass itself adds: they are a fixed cost of the transform, identical in every module, and counting them would move the number when Binaryen changes rather than when a plugin does
- the ratchet runs where the modules are built, over all of them, rather than in a suite of its own — a ratchet over modules nobody built is a ratchet over nothing
- each rule is broken and confirmed caught by `wasmcheck.py selftest`, on modules assembled byte by byte, because an instrumented-in-the-wrong-places module is one `wasm-opt` will not produce on request
- and the selftest is shown able to fail: neutering the gate fails several cases, and removing only the `call_indirect` rule fails only the `call_indirect` case, so the rules are covered independently rather than collectively
- the gate grows only against observed failure: every rule corresponds to a misconfiguration seen, against a real module, to ship one that does not suspend; the three today are those in `need`; a rule with no observed failure behind it does not go in, and one whose failure nobody can reproduce comes out

## note

The gate is exact about what it sees: a probe built with ignore-indirect
passes, correctly, as it has no indirect call; what is refused is an
uninstrumented function that calls indirectly (the selftest carries that
case). Building with an only-list naming a missing function reproduced the
predicted trap: a warning, exit 0, a green build, nothing instrumented. Not
checked: that a suspending module also resumes (the conformance suite and QEMU
boot) and CPU (display-fleet#511). Seven defects were found before merge in
display-fleet#506, including a coverage gate that did not require its own new
step, `stop()` mid-cycle, `SystemExit` escaping a refusal, and a sync constant
aliasing the void kind; several were caught by mutation-testing the checks.
Where the failure is a wrong answer behind a green build, the checks have to
be checked too.

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
