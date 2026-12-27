# WEB-2 — The page renders the probe's questions as controls

## need

Typing exact pin numbers and command names into a serial terminal is where board bring-up loses people. The probe already emits each question as a structured line naming its choices, so the flashing page renders that as buttons and sends back the chosen value. Every option is visible at once: a drop-down hides nine of ten behind a click at the moment somebody is comparing the glass against what is on offer. Where an answer describes an appearance, the page draws it beside the words, because "which of these is on your screen" is a question about a picture.

The page stays thin on purpose: it knows nothing of the probe's command set, only how to draw a question that describes itself. That keeps a plain serial terminal a first-class client; the controls remove typing and are not the only way in.

## accepts

- every option of a question is visible at once, whatever the number of them
- an answer that describes what is on the panel is drawn as well as named, and one that describes movement moves
- choosing an option sends back the option's value and nothing else
- the page can draw an answer the firmware has only just started offering, without being changed
- the pin map fills in from the run itself, not only from a command typed by hand
- a pin the firmware refused to drive is marked on the map and stays marked, whatever is measured afterwards
- a pin being pulled is drawn differently from a pin being driven, and the page says which, at what impedance and at what current
- the same question is answerable by typing that value in any serial terminal
- the page needs no built-in knowledge of the probe's commands or options
- flashing shows its stage and how far through it is
- the console attaches itself when the write finishes, with no second port prompt
- the boot log is caught rather than missed, because attaching does not wait on a click
