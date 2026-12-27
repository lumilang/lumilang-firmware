# LAB-6 — Test scenarios expressed as data

## need

Tests written in shell can only be written by whoever wrote the harness.
Expressed as data, the person designing a screen can write its test.

## accepts

- a scenario is a file, not a script
- acceptance criteria in this register map onto scenario files
- an expectation the runner does not understand is refused by name, rather than silently passing

## note

Half built, and the half that exists is the one that mattered.
`plugin/host/scenarios/` holds scenarios for the host tier: steps, taps,
waits and expectations as data, read by plugin/host/scenario.py, with a
vocabulary of thirteen expectations and a refusal for anything outside
it - so an assertion nobody implemented cannot quietly pass. A person
designing a screen writes its test without opening the harness, which is
what this entry asked for.

What is not built is the second accepts line, and it is the harder one.
Nothing mechanically connects a scenario to the register: a step cannot
cite the requirement it demonstrates and `reqtrace` cannot ask which
acceptance criteria a scenario covers. Today first-run.yml names its
requirements in comments, which reads well and checks nothing.

The emulator tier has no scenario files at all; espsim is still driven by
shell. That is where the rest of this belongs.
