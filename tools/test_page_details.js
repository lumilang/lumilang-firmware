// @req WEB-93
// What a person can copy of a run: the Details report holds what the page and the board said and no secret, the Details are not rewritten with
// the content they already show or over a selection held in them, and a refused clipboard leaves the text selected (tools/test_page.js runs this).

'use strict';
const fs = require('fs');
const path = require('path');
const {fpSession, confirmOnGlass, probeSteps, BOARDS_FIXTURE, loadSettled} = require('./pageharness');   // namecheck: ok the harness's own exports
const {BOARD} = require('./test_page_fp');
const flowScript = python => python.match(new RegExp('\nFLOW_JS = r"""([^]*?)\n"""'))[1];
const PARTS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];

const SHORTLISTED = "the probe's shortlist, rank 1 (score 6, pin inventory); I2C evidence 3";
const candidate = (board, source, why) => ({board, line: BOARDS_FIXTURE.lines[board].setup, why, source});
const SHAPE = {kind: 'ask', id: 'ask.shape', question_key: 'step.ask.shape', options: ['rect', 'round', 'dont_know'], why: ''};
const PLANTED = {password: 'hunter2-wifi', broker: 'BROKER-SECRET-PLANTED', claim: 'CLAIM-PLANTED', brokerId: 'BROKER-ID-PLANTED', mac: '7c:df:a1:00:48:48', serial: 'SN-0123456789', aiReason: 'AI-REASON-PLANTED'};
const LEAKS = ['broker', 'claim', 'brokerId', 'serial', 'aiReason'];

// A run that scans, ranks two candidates, asks one question and is answered, then has the lines of a board that says too much.
async function ran(options = {}) {
  const page = await fpSession({fp: BOARD, identify: true, steps: probeSteps(), agree: false, wait: 16000, page: {mutate: options.mutate, clipboard: options.clipboard, builds: options.builds},
    svc: fpSession.service({candidates: [candidate('dis03024h', 'shortlist', SHORTLISTED + ' for ' + PLANTED.mac), candidate('esp32-4848s040c', 'ai', PLANTED.aiReason)], steps: [SHAPE]})});
  await page.clock.advance(200);
  const said = value => page.sim.say(value);
  said({t: 'i2cscan', sda: 19, scl: 20, outcome: 'ok', confirmed: {'0x38': 'FT6336'}, acked_only: ['0x5d']});
  said({t: 'touch', outcome: 'passed', cause: null, hits: []});
  said({t: 'mqtt', uri: 'mqtts://user:' + PLANTED.broker + '@broker.example', id: PLANTED.brokerId, pass: PLANTED.broker, claim: PLANTED.claim});
  said({t: 'probe_note', uri: 'mqtts://user:' + PLANTED.broker + '@broker.example', pass: PLANTED.broker, claim: PLANTED.claim, serial: PLANTED.serial, mac: PLANTED.mac});
  page.sim.raw('keep set mqtt-link pass ' + PLANTED.broker);
  page.sim.raw('keep set mqtt-link id ' + PLANTED.brokerId);
  page.sim.raw('joined on ' + PLANTED.mac + ' Serial: ' + PLANTED.serial);
  await page.clock.advance(300);
  page.click('fpAskSize1');
  await page.clock.advance(800);
  page.click('fpNo');
  await page.clock.advance(800);
  page.click('fpUse');
  await page.clock.advance(100);
  if (!options.closed) { page.$('flashDetails').open = true; page.$('flashDetails').fire('toggle'); }   // and the person opens the Details afterwards
  return page;
}
const reportOf = page => page.$('flashLog').textContent;
// The one place a password is typed: the Wi-Fi step after the glass kept the setup. The board echoes it while it stands in the field.
async function typedAtTheStep(mutate) {
  const page = await fpSession({identify: true, fp: BOARD, page: {mutate, builds: [{name: 'panel-esp32s3'}, 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin']}});
  page.click('fpUse');
  await page.clock.advance(10);
  page.sim.mode = 'panel';
  await page.install('new');
  page.sim.say({t: 'panel', mac: page.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'esp32-4848s040c', wifi: false});
  await confirmOnGlass(page, undefined, 'wait');
  page.$('wifiSsid').value = 'Home';
  page.$('wifiPass').value = PLANTED.password;
  page.sim.raw('joined with ' + PLANTED.password);
  await page.clock.advance(300);
  page.$('flashDetails').open = true; page.$('flashDetails').fire('toggle');
  return reportOf(page);
}
// What the copied report must hold. As RegExp objects, not literals: lizard (tools/complexcheck.py) reads a regex literal as
// division and misparsed this file from here on, which made every function after it read as one.
const REPORT_HOLDS = [
  ['the page and panel versions, the channel', new RegExp('^page \\S+, panel \\S+, channel production$', 'm')],
  ['the manifests', new RegExp('^manifests: first-manifest\\.json, probe-manifest\\.json', 'm')],
  ['the chip, and why a run that wrote nothing has no MAC to name', new RegExp('^chip ESP32-S3, mac ending unknown \\(read off the chip only when this page writes it\\)$', 'm')],
  ['an i2c scan with its outcome and addresses', new RegExp('^ {2}sda 19 scl 20: ok, seen 0x38 \\(FT6336\\), 0x5d', 'm')],
  ['the shortlist rank with its own reason', new RegExp("^ {2}1\\. dis03024h \\(shortlist, after \\w+\\): the probe's shortlist, rank 1", 'm')],
  ['an AI-named row with no reason', new RegExp('^ {2}1\\. esp32-4848s040c \\(ai, after \\w+\\)$', 'm')],
  ['the board named, how and from where', new RegExp('^named: esp32-4848s040c, accepted, source ai$', 'm')],
  ['the question and its answer', new RegExp('^ {2}shape = round$', 'm')],
  ['the touch outcome', new RegExp('^ {2}touch passed$', 'm')],
  ['the log', new RegExp('^log, the last 50 lines:$', 'm')],
];
const LOG_LINE = new RegExp('^ {2}\\d\\d:');
const leaksIn = text => LEAKS.filter(key => text.includes(PLANTED[key])).concat(text.includes(PLANTED.mac) ? ['mac'] : []);

// How many times each part of the run's card was written with the content it already held.
async function repeatedWrites(mutate) {
  const page = await fpSession({fp: BOARD, identify: true, steps: probeSteps(), agree: false, wait: 200, page: {mutate},
    svc: fpSession.service({candidates: [candidate('esp32-4848s040c', 'verified', 'x')], steps: [SHAPE]})});
  const elementPrototype = Object.getPrototypeOf(page.$('fpBox')), watched = new Set(['fpBox', 'cardHead', 'cardSummary', 'progStatus', 'unplug', 'progPct', 'flashLog']), same = [];
  const restore = ['innerHTML', 'textContent'].map(property => {
    const original = Object.getOwnPropertyDescriptor(elementPrototype, property);
    Object.defineProperty(elementPrototype, property, {configurable: true, get: original.get, set(value) {
      if (watched.has(this.id) && original.get.call(this) === String(value)) same.push(this.id + '.' + property);
      original.set.call(this, value);
    }});
    return () => Object.defineProperty(elementPrototype, property, original);
  });
  try {
    await page.clock.advance(20000);
    page.click('fpAskSize1');
    await page.clock.advance(5000);
    page.click('fpUse');
    await page.clock.advance(5000);
  } finally { restore.forEach(undo => undo()); }
  return same;
}

// A line arrives while the person holds a selection in the Details: what the text does, then and once the selection ends.
async function heldSelection(mutate) {
  const page = await ran({mutate}), shown = reportOf(page);
  page.sim.raw('a line that arrives while text is selected');
  await page.clock.advance(50);
  page.win.getSelection().selectAllChildren(page.$('flashLog'));
  page.$('flashDetails').open = true;
  page.$('flashDetails').fire('toggle');
  const held = reportOf(page) === shown;
  page.win.getSelection().isCollapsed = true;
  page.win.getSelection().anchorNode = null;
  page.document.fire('selectionchange');
  return {held, drawn: reportOf(page).includes('a line that arrives while text is selected')};
}

// The lines the user's board printed on 2026-12-25: the probe's "YOUR TURN" banner before each real question, the
// question, the answer, and three boot reports' scans of the same pin pairs that disagree between boots.
const OWNER_LINES = [
  {t: 'stage', n: 2, of: 2, run: 1, name: 'wiring', doing: 'which pins are already spoken for'},
  {t: 'i2cscan', sda: 11, scl: 12, outcome: 'stuck_low', low: 'stuck', sda_mv: 120, scl_mv: 3280, sda_rise_us: -1, scl_rise_us: 2},
  {t: 'i2cscan', sda: 38, scl: 39, outcome: 'ok', confirmed: {}, acked_only: ['0x38']},
  {t: 'stage', n: 2, of: 2, run: 2, name: 'wiring', doing: 'which pins are already spoken for'},
  {t: 'i2cscan', sda: 11, scl: 12, outcome: 'ok', confirmed: {}, acked_only: []},
  {t: 'i2cscan', sda: 38, scl: 39, outcome: 'ok', confirmed: {}, acked_only: ['0x38']},
  {t: 'stage', n: 2, of: 2, run: 3, name: 'wiring', doing: 'which pins are already spoken for'},
  {t: 'i2cscan', sda: 11, scl: 12, outcome: 'stuck_low', low: 'stuck', sda_mv: 95, scl_mv: 3270, sda_rise_us: -1, scl_rise_us: 2},
  {t: 'ask', id: 'draw.stripes', msg: 'YOUR TURN - answer with the buttons below'},
  {t: 'ask', id: 'draw.stripes', seq: 7, run: 3, stage: 9, q: 'Three ramps, R, G and B. What do you see?', ui: 'buttons', opts: [], timeout_ms: 60000},
  {t: 'draw', pattern: 'stripes', drawn: true, answer: 'ok', rgb565: 0, swap_applied: 0},
  {t: 'ask', id: 'draw.letter', msg: 'YOUR TURN - answer with the buttons below'},
  {t: 'ask', id: 'draw.letter', seq: 8, run: 3, stage: 9, q: 'A white F was drawn. Which looks like it on the glass?', ui: 'buttons', opts: [], timeout_ms: 60000},
  {t: 'draw', pattern: 'letter', drawn: true, answer: 'ok', rgb565: 65535, swap_applied: 0},
];

// A run whose board printed those lines, with the Details open: the report's text.
async function ownerReport(mutate) {
  const page = await ran({closed: true, mutate});
  for (const line of OWNER_LINES) page.sim.say(line);
  await page.clock.advance(300);
  page.$('flashDetails').open = true;
  page.$('flashDetails').fire('toggle');
  return reportOf(page);
}

// @req WEB-93. Deciding whether to render by comparing markup with the markup about to be written cannot work in a
// browser: its getter re-serialises (`hidden` comes back as `hidden=""`), so the comparison never matches there and
// does match in a harness whose DOM round-trips exactly - a guard that passes its test and fails every install.
// Comparing with what the same getter returned after the last write is the sound form, and takes the marker.
const MARKUP_READ = '\\.(innerHTML|outerHTML)\\s*(?:!==|===|!=|==)';   // textContent holds no markup to re-serialise, so comparing it with a string is sound
function markupComparisons(source) {
  return source.split('\n').map((text, at) => ({text, at: at + 1}))
    .filter(row => new RegExp(MARKUP_READ).test(row.text) && !row.text.includes('markup: ok'))
    .map(row => row.at + ': ' + row.text.trim().slice(0, 90));
}

// A board picked by hand whose first part fails to write, settled on its outcome card.
async function failedInstall(mutate) {
  const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {chip: 'ESP32-S3', flashId: 0x1740ef, failAt: 1}, mutate});
  page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'esp32-4848s040c').click();
  await page.clock.advance(100);
  await page.install('new', {chip: 'ESP32-S3'});
  await page.clock.advance(2000);
  return page;
}

// What the Details hold once a write has failed: the chip the loader named, and the report itself, still on the screen.
async function failureScenarios({check, scenario}) {
  // @req WEB-93 - every install journey of 2026-12-25 wrote "chip unknown" into the report while its own log line three rows
  // above named the chip: the page kept the loader's answer only at the end of a write, so any run that stopped earlier
  // reported a fact it already held as unknown. The chip is kept where the loader names it, as the MAC is (SEC-24).
  await scenario('a run that stops before the write still names the chip the loader read (WEB-93)', async function chipKept() {
    const page = await failedInstall();
    page.$('flashDetails').open = true;
    page.$('flashDetails').fire('toggle');
    const report = page.$('flashLog').textContent;
    check(/step flash · chip ESP32-S3/.test(report), 'the log line naming the chip is there, as it was in his report: ' + (report.split('\n').find(line => /step flash/.test(line)) || 'none'));
    check(/chip ESP32-S3,/.test(report) && !/chip unknown/.test(report), 'and the report above it names the same chip: ' + (report.split('\n').find(line => /^chip /.test(line)) || 'none'));
  });

  // @req WEB-93 - the Details sat inside the progress block, which an outcome card hides, so the one screen where a person
  // needs the report - a failed install - was the one screen without it; tonight's report had to be dug out of the element.
  await scenario('the Details stay on screen when an install fails, and the report can still be copied from there (WEB-93)', async function onFailure() {
    const page = await failedInstall();
    check(new RegExp('Writing stopped|failed').test(page.$('banner').textContent), 'the install failed on its own card: ' + page.$('banner').textContent.slice(0, 120));
    check(page.$('flashDetails').hidden === false && page.$('flashDetails').dataset.vh === undefined, 'the Details are still there');
    check(page.$('progress').dataset.vh === '1', 'while the progress block the card hides is gone');
    page.$('flashLogCopy').click();
    await page.clock.advance(5);
    check(page.copied().length === 1 && new RegExp('step flash').test(page.copied()[0]), 'and the report copies from it: ' + (page.copied()[0] || 'nothing').slice(0, 60));
    // The Details as the progress block carried them: shown by the same views, hidden by the same outcome.
    const inside = await failedInstall([['<details id="flashDetails" hidden>', '<details id="flashDetails" data-view="work send wifi check" hidden>'],
      ["const VIEW_BLOCKS = ['outcomeSaid', 'boardCard', 'progress',", "const VIEW_BLOCKS = ['flashDetails', 'boardCard', 'progress',"]]);
    check(inside.$('flashDetails').dataset.vh === '1', 'mutation: Details the card hides with the progress block are gone from the failure, report and all');
  });
}

module.exports = async function detailsScenarios({check, scenario}) {
  await scenario('the Details report names each question once with the answer the board recorded, and groups the scans by the boot report that made them (WEB-93)', async function ownerRun() {
    const text = await ownerReport(), asked = text.split('\n').filter(line => /^ {2}draw\./.test(line));
    check(!/undefined/.test(text), 'no row reads undefined: ' + (text.split('\n').find(line => /undefined/.test(line)) || ''));
    check(asked.length === 2, 'each question once, not once per banner record: ' + asked.join(' | '));
    check(/^ {2}draw\.stripes: Three ramps, R, G and B\. What do you see\? = ok$/m.test(text) && /^ {2}draw\.letter: A white F was drawn\. Which looks like it on the glass\? = ok$/m.test(text),
          'with the answer beside the question: ' + asked.join(' | '));
    check(/^i2c scans, by the boot report that made them \(3 in this log\):$/m.test(text), 'the scans say how many boot reports the log holds: ' + text.split('\n').filter(line => /i2c scans/.test(line)));
    check(/^ {2}boot 1: sda 11 scl 12: stuck_low \(sda 120 mV rise -1 us, scl 3280 mV rise 2 us, stuck\), seen nothing$/m.test(text) &&
          /^ {2}boot 2: sda 11 scl 12: ok, seen nothing$/m.test(text) && /^ {2}boot 3: sda 11 scl 12: stuck_low \(sda 95 mV/m.test(text),
          'each scan under its boot, with the levels a verdict other than ok rests on: ' + text.split('\n').filter(line => /sda 11/.test(line)).join(' | '));
    check(/^ {2}boot 1: sda 38 scl 39: ok, seen 0x38 \(no answer to a read\)$/m.test(text), 'and a pair that saw a part says so under its boot: ' + text.split('\n').filter(line => /sda 38/.test(line)).join(' | '));
    const counted = await ownerReport([["records.filter(askedAQuestion)", "records.filter(record => record.t === 'ask')"]]);
    check(/undefined/.test(counted), 'mutation: a report that counts the probe’s banner records shows undefined again');
    const unnumbered = await ownerReport([["record.t === 'stage' && record.run !== undefined", 'false']]);
    check(!/boot 1:/.test(unnumbered) && /sda 11 scl 12: stuck_low/.test(unnumbered), 'mutation: without the run numbers the scans read as one run contradicting itself');
  });

  await scenario('the Details report names the versions, manifests, chip, MAC end, scans, ranking, naming, answers and outcomes, and copies exactly what it shows (WEB-93)', async function report() {
    const page = await ran({closed: true});
    const text = reportOf(page), mac = page.sim.mac;
    check(page.$('flashDetails').hidden === false && !page.$('flashDetails').open, 'the Details appear with the run, closed');
    for (const [what, pattern] of REPORT_HOLDS) check(pattern.test(text), what + ': ' + text.slice(0, 1200));
    check(!text.includes(mac) && text.split('\n').filter(line => line.startsWith('    ') || LOG_LINE.test(line)).length <= 50, 'not the whole MAC, and at most 50 log lines');
    page.$('flashLogCopy').click();
    await page.clock.advance(5);
    check(page.copied().length === 1 && page.copied()[0] === reportOf(page) && page.$('flashLogCopy').textContent === 'Details copied', 'Copy details copies the text on the page: ' + page.$('flashLogCopy').textContent);
    page.sim.raw('a line after the copy');
    await page.clock.advance(50);
    page.$('flashDetails').open = true;
    page.$('flashDetails').fire('toggle');
    check(page.$('flashLogCopy').textContent === 'Copy details', 'a report that changed after the copy is not called copied: ' + page.$('flashLogCopy').textContent);
    const note = page.$('flashDetailsNote').textContent;
    check(note.includes('Copies the page and panel versions') && note.includes('No password, login or full address'), 'one line says what it holds');
    const german = await fpSession({fp: BOARD, identify: true, steps: probeSteps(), page: {lang: 'de'}});
    await german.clock.advance(100);
    check(german.$('flashLogCopy').textContent === 'Details kopieren' && german.$('flashDetailsNote').textContent.includes('Kein Passwort'), 'in German: ' + german.$('flashLogCopy').textContent);
  });

  await scenario('a planted broker login, claim, MAC, serial number and AI reason reach neither the report nor the copied text (WEB-93)', async function redaction() {
    const page = await ran();
    page.$('flashLogCopy').click();
    await page.clock.advance(5);
    for (const [what, text] of [['the report', reportOf(page)], ['the copy', page.copied()[0] || '']]) check(!leaksIn(text).length, what + ' leaks ' + leaksIn(text) + ': ' + text.slice(-900));
    check(/\[rom\]|joined on redacted/.test(reportOf(page)) && /sda 19 scl 20/.test(reportOf(page)), 'and the report still has the rest');
    const mutants = [['a report without its mask', [['return maskedText(text.join(\'\\n\'), secrets);', 'return text.join(\'\\n\');']]],
      ['a log that keeps credential lines', [['if (String(line).trim() && consoleLineMayLeave(String(line))) {', 'if (true) {']]],
    ];
    for (const [what, mutate] of mutants) {
      const text = reportOf(await ran({mutate}));
      check(leaksIn(text).length > 0, 'mutation: ' + what + ' is caught (it leaks ' + leaksIn(text) + ')');
    }
    const typed = await typedAtTheStep();
    check(!typed.includes(PLANTED.password) && /joined with redacted/.test(typed), 'a password typed at the Wi-Fi step is masked where the board echoes it: ' + typed.slice(-300));
    const bare = await typedAtTheStep([['maskedText(line, [typedPassword()])', 'line'], ['return maskedText(text.join(\'\\n\'), secrets);', 'return text.join(\'\\n\');']]);
    check(bare.includes(PLANTED.password), 'mutation: a log that does not mask the typed password is caught');
  });

  await scenario('a refused or missing clipboard opens the Details with the text selected, and the link says so (WEB-93)', async function refused() {
    for (const clipboard of ['refuse', 'none']) {
      const page = await ran({clipboard});
      page.$('flashLogCopy').click();
      await page.clock.advance(5);
      const selection = page.win.getSelection();
      check(page.$('flashDetails').open === true && selection.isCollapsed === false && selection.anchorNode === page.$('flashLog') && /select the text above/.test(page.$('flashLogCopy').textContent),
            clipboard + ': the text is selected in the open Details: ' + page.$('flashLogCopy').textContent);
    }
  });

  await scenario('the Details text is not rewritten with what it holds or over a selection, and the card parts are written only when they changed (WEB-93)', async function steady() {
    const kept = await heldSelection();
    check(kept.held, 'a selection held in the Details keeps the text as it was');
    check(kept.drawn, 'and the text is drawn once the selection ends');
    check(!(await heldSelection([['if (heldIn($(\'flashLog\')) && !force) { S.detailsLate = true; return; }', '']])).held, 'mutation: a Details that is rewritten over a selection is caught');
    check(!(await repeatedWrites()).length, 'no part of a run\'s card is written with the content it holds: ' + await repeatedWrites());
    check((await repeatedWrites([['    if (last && last.value === value && last.property === property && node[property] === last.shown) return;\n', '']])).length > 0, 'mutation: a part written again with the same content is caught');
  });

  await failureScenarios({check, scenario});

  await scenario('no part of the page decides whether to render by comparing the markup it is about to write (WEB-93)', async function markupGuards() {
    const sources = [['mksite.py page script', flowScript(fs.readFileSync(path.join(__dirname, 'mksite.py'), 'utf8'))],
                     ['fpflow.js', fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8')],
                     ['fpqueue.js', fs.readFileSync(path.join(__dirname, 'fpqueue.js'), 'utf8')]];
    for (const [name, source] of sources) {
      const found = markupComparisons(source);
      check(found.length === 0, name + ': ' + found.join(' | '));
    }
    check(markupComparisons("if ($('sendBox').innerHTML !== html) $('sendBox').innerHTML = html;").length === 1 &&
          markupComparisons("if (S.shown !== $('b').innerHTML) {   // markup: ok it holds the last read").length === 0,
          'the scan sees the guard that cost two installs, and lets the sound form through with its reason');
  });
};
