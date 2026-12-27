# HW-3 — The probe takes commands

## need

A one-shot report can only answer questions somebody anticipated at build time. Identifying an unknown panel is a search (try a pin map, read what came back, try the next), and a reflash between attempts makes it too slow to run. So the probe accepts commands on its console and answers each as it goes, exploring an unknown board in one session.

It asks only where it cannot continue alone (which pin map next, whether the panel went red, which network to join), never what somebody would like to do: a probe that opens with a menu has handed back its work. A question carries its own choices and a hint of how to show them, so a host can draw controls knowing nothing of the command set. Commands arrive as whole lines and answers leave through a caller-supplied sink (as DEV-10 does).

## accepts

- the probe answers typed commands on the serial console
- a question too long for one line is sent in a compact form, never truncated into a well-formed half-question
- an I2C scan runs against pins named at the prompt, not only the built-in candidates
- the boot-time report still prints unattended, so flash-and-read still works
- the command handler takes a line and a reply sink, so another transport drives it unchanged
- the probe completes its own report without asking anything
- it asks only where it cannot proceed without a person
- each question carries its own options and a hint of how to show them
- an answer is the option's value alone, so any plain serial terminal can give one
- every question, answer and state line carries the run number, the stage and the question's sequence number, and an answer may name the question it answers; one naming a question that is no longer open is refused, and a state line from before the run a host started is not read as that run's progress or end
