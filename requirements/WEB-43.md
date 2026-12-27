# WEB-43 — The end-to-end identify runs can meet an owner who answers the probe's questions truthfully from a ground-truth board file

## need

A scripted run that answers every lamp question "dark" never meets the flows a real owner met: a wrong first candidate,
a lamp question that goes unanswered, an e-paper offered a lamp test, a backlight search nobody can finish. The person at
the desk knows what their board does, so a run can simulate that person from the board's file, and so can a later policy
that must find the board itself without being able to cheat.

## accepts

- `tools/e2e_identify.py --host PROFILE --owner truth:BOARD` answers the lamp, bars and corner questions from boards/BOARD.yml against the map the probe is shown: lit only when the backlight pin and level and the bus pins match, flags from the differing map flags; without --owner every run is as before
- a fact the board file does not state is said (`truth file lacks backlight`) and ends that run as pending, never guessed
- `--wrong-first N`, `--no-answer`, `--answer-delay MS` and `--lie lit|dark|flip` make the owner refuse, stay silent, wait or lie, deterministically
- `tools/simulated_owner.js` offers reset, observe, act and score to any policy; an action off the page's list, a verb off the probe's list, or a drive with no consent for its candidate is refused and counted, and a page that drives before consent is caught in the probe's journal
- `--owner scenarios` runs, in under a minute, a 7-inch truth refusing wrong candidates, an e-paper truth meeting no lamp step, a 2.4-inch truth refusing the wrong shortlist with no drive before consent, and a silent owner whose lamp question is asked twice and then stops with no group search
- `--owner scenarios` also runs an owner who answers an `ask.diagonal` card from the truth board's declared diagonal, one who skips it, and one who skips an `ask.photo` card; each is pending while the service copy sends no ask step, and the owner never answers a size the board file does not declare
- each scenario is pending, not passed, while the service copy it runs against lacks the behaviour (e-paper without a lamp step, the lamp retry)
- `--owner scenarios` is a CI step on pull requests touching `probe/`, `tools/fpflow.js`, `tools/mksite.py` or `tools/simulated_owner.js`; an outcome other than passed or pending fails the job, and a step planted to fail is shown to turn it red

## note

The host probe answers its own questions from a simulated world, so with --owner its lamp and draw lines are the desk's instead
(tools/simulated_owner.js deskSteps) and the page's person is the simulated owner. The fingerprint is a host profile's or the
nm-epd-420 library sample: the truth files record none for dis08070h or dis03024h. No AI policy lives here.
