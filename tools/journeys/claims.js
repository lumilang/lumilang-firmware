// @req WEB-101
// @req WEB-24
// @req WEB-111
// Every claim the page makes about a board, and what in that board's own console refutes it. The sentences are keys of
// the page's language files (texts.js), so a claim is judged in German as in English.
//
// `refutedBy(seen)`: true when the claim is false. `seen` holds `lines` (all the board said), `since` (what it said after
// the last byte was written to it: a line from before a write says nothing about what the write left), `sent` (all the page
// wrote), `values` (what the page put into the sentence's placeholders), `board` (the desk) and `state`.
// A claim of success is refuted by silence: it needs its line, and no line is a lie told to a person.
'use strict';

const said = (lines, pattern) => lines.some(line => pattern.test(line));
const PANEL = /"t":"panel".*"cfg":/, STORED = /"t":"panel".*"cfg":"stored"/, UNSET = /"t":"panel".*"cfg":"none"/;
const SPOKE = /"t":"(panel|needcfg|hello|state|board)"/;
const TOUCH_PASSED = /"t":"touch"[^\n]*"outcome":"passed"/, TOUCH_ENDED = /"t":"touch"[^\n]*"outcome":"/;
const KEPT = /"t":"confirm","state":"kept"/, REVERTED = /"t":"confirm","state":"reverted"/;
const never = () => false;   // a fact no console line can settle: the cable, the service or the person

// A picture the person said looks wrong: the one thing besides a failed touch that fails a test. `unknown` and no answer do not.
const PICTURE_RIGHT = {bars: 'rgbw', stripes: 'ok', corner: 'tl', corners: 'both', letter: 'ok', blue: 'blue', red: 'red', green: 'green', white: 'white'};
const answered = line => /"t":"draw","pattern":"(\w+)".*?"answer":"(\w+)"/.exec(line);
function namesAFault(line) {
  const drawn = answered(line);
  return !!drawn && drawn[2] !== 'unknown' && drawn[2] !== PICTURE_RIGHT[drawn[1]];
}
const pictureRight = line => {
  const drawn = answered(line);
  return !!drawn && drawn[2] === PICTURE_RIGHT[drawn[1]];
};
// A picture shown again after the page changed a setting counts as it was answered last.
const lastAnswers = lines => [...new Map(lines.filter(answered).map(line => [answered(line)[1], line])).values()];
const picturesPassed = lines => lastAnswers(lines).some(pictureRight) && !lastAnswers(lines).some(namesAFault);

const CLAIMS = [
  // ---- what is wrong
  {name: 'the board never said who it is', keys: ['page.send.unannounced.head', 'page.panel.silent'],
    refutedBy: ({since, sent}) => sent.some(line => /^id\b/.test(line)) && said(since, PANEL),
    because: 'the page polled `id` and the board answered with a panel line'},
  {name: 'the board does not answer', keys: ['page.silent', 'page.chip.silent.head'],
    refutedBy: ({since}) => said(since, SPOKE), because: 'the board printed a line of its own'},
  {name: 'the board service is away', keys: ['page.service.head', 'page.service.note.head', 'svc.down'], refutedBy: never, because: ''},
  {name: 'the board in flash mode is the chip the card names', keys: ['flash.confirm'],
    refutedBy: ({values, board}) => !!board.chip && values.chip.toUpperCase() !== board.chip.toUpperCase(),
    because: 'the chip the card names is not the chip the loader read'},
  {name: 'a part of the fingerprint is missing', keys: ['read.down.status'],
    refutedBy: ({lines}) => said(lines, /"t":"fp"/), because: 'the fingerprint record arrived'},
  {name: 'the flash could not be copied or read', keys: ['flash.backup.failed', 'flash.layout.unreadable'], refutedBy: never, because: ''},
  {name: 'this board was not recognised', keys: ['notrec.head'], refutedBy: never, because: ''},
  {name: 'another program holds the port', keys: ['page.busy.head'], refutedBy: never, because: ''},
  {name: 'the cable came out', keys: ['flash.lost', 'flash.lost.writing', 'busy.unplugged', 'busy.interrupted'],
    refutedBy: ({board}) => !board.unplugs, because: 'nobody touched the cable'},
  {name: 'the write stopped', keys: ['flash.stopped', 'flash.timeout.baud', 'page.send.stopped', 'resume.text'], refutedBy: never, because: ''},
  {name: 'nothing was written', keys: ['flash.cancelled', 'flash.declined', 'page.written.none', 'page.chip.unknown.text', 'page.other.text', 'flash.download.failed'],
    refutedBy: ({state}) => state.written > 0, because: 'the loader took bytes from the page'},
  {name: 'part of an image is on the board', keys: ['page.written.part'],
    refutedBy: ({state}) => !state.written, because: 'the loader took no byte'},
  {name: 'the settings were not confirmed', keys: ['page.send.late.head'],
    refutedBy: ({since}) => said(since, /"t":"setup","stored":true/), because: 'the board said it stored them'},
  {name: 'the panel has not said how its check ended', keys: ['confirm.overdue'],
    refutedBy: ({since}) => said(since, KEPT) || said(since, REVERTED), because: 'the panel said how it ended'},
  {name: 'the test did not pass', keys: ['page.notpassed', 'loop.notpassed', 'touch.blocked.head'],
    refutedBy: ({lines}) => said(lines, TOUCH_PASSED), because: 'the probe said the touch test passed'},
  {name: 'the chip is not the one this board needs', keys: ['page.wrong.chip'],
    refutedBy: ({values, board}) => !!board.chip && values.found.toUpperCase() !== board.chip.toUpperCase(),
    because: 'the page’s own ROM loader read another chip, and something else was believed over it'},
  // Every experimental board is unseen, so what is judged is the source named with it: without one a person has nothing to check.
  {name: 'this board has not been seen on a screen', keys: ['card.unverified.text'],
    refutedBy: ({values}) => !values.source.trim(),
    because: 'the card names no source for its data, so a person has nothing to check'},
  {name: 'the settings did not pass the test', keys: ['test.failed'],
    refutedBy: ({lines}) => !said(lines, /"outcome":"(failed|implausible)"/) && !lines.some(namesAFault),
    because: 'no record of the test said it failed: not knowing an answer is not the board failing'},
  {name: 'the screen went back', keys: ['page.kept.not', 'confirm.reverted'],
    refutedBy: ({since}) => !said(since, REVERTED), because: 'the panel never said it went back'},

  // ---- what went well: each needs its line
  {name: 'the screen and touch test passed', keys: ['test.passed', 'test.passed.second'],
    refutedBy: ({lines, board}) => !picturesPassed(lines) || (board.touch !== false && !said(lines, TOUCH_PASSED)),
    because: 'no touch record said it passed, or no picture was answered as right: the test failed, could not run, or was never answered'},
  {name: 'the pictures passed and touch was not tested', keys: ['test.touch.going.skipped'],
    refutedBy: ({lines}) => !picturesPassed(lines) || said(lines, TOUCH_ENDED), because: 'the console says otherwise of the pictures or the touch test'},
  {name: 'the pictures passed and touch did not', keys: ['test.touch.going.failed'],
    refutedBy: ({lines}) => !picturesPassed(lines) || !said(lines, /"t":"touch"[^\n]*"outcome":"(failed|implausible)"/), because: 'the console says otherwise of the pictures or the touch test'},
  {name: 'the board already holds settings', keys: ['stored.head', 'stored.text'],
    refutedBy: ({since}) => !said(since, STORED), because: 'the panel never said it holds a stored configuration'},
  {name: 'the settings were stored', keys: ['page.send.stored'],
    refutedBy: ({since}) => !said(since, /"t":"setup","stored":true/), because: 'the board never said it stored them'},
  {name: 'the settings are on the board', keys: ['page.settings.on'],
    refutedBy: ({since}) => !said(since, STORED), because: 'since the last write the board never said it holds settings'},
  {name: 'the panel came up with Wi-Fi', keys: ['page.came.up.wifi'],
    refutedBy: ({since}) => !since.some(line => STORED.test(line) && /"wifi":true/.test(line)), because: 'the panel never announced settings and a stored Wi-Fi'},
  {name: 'the panel came up without Wi-Fi', keys: ['page.came.up.nowifi'],
    refutedBy: ({since}) => !since.some(line => STORED.test(line) && /"wifi":false/.test(line)), because: 'the panel never announced settings without a Wi-Fi'},
  {name: 'the screen kept the setup', keys: ['confirm.kept'],
    refutedBy: ({since}) => !said(since, KEPT), because: 'the panel never said it kept them'},
  {name: 'the setup was kept without a check', keys: ['confirm.skipped'],
    refutedBy: ({since}) => !said(since, KEPT), because: 'the panel never said it kept them'},
  {name: 'the panel is running without settings', keys: ['page.panel.here'],
    refutedBy: ({since}) => !said(since, UNSET) && !said(since, /"t":"needcfg"/), because: 'no panel said it runs without settings'},
  {name: 'the board is here and working', keys: ['page.send.here.head'],
    refutedBy: ({since}) => !said(since, PANEL) && !said(since, /"t":"needcfg"/), because: 'no panel has spoken since the last write'},
  {name: 'the probe is on the board', keys: ['page.probe.on.head', 'page.probe.idle'],
    refutedBy: ({since}) => !said(since, /"t":"(hello|state|board)"/), because: 'no probe has spoken since the last write'},
];

// A person whose page says one of these is done.
const SUCCESS = ['proof.works', 'page.send.stopped', 'page.settings.on', 'page.came.up.wifi', 'page.came.up.nowifi', 'confirm.kept'];

module.exports = {CLAIMS, SUCCESS, namesAFault, KEPT, REVERTED, STORED};
