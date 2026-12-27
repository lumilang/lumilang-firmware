// @req WEB-101
// Every check in tools/journeys/property.js, proved able to fail. A check that cannot fail is worse than none, so each
// one is run twice here: once over a state that has the fault it exists to find, where it must speak, and once over the
// same state with the fault taken out, where it must be silent.
//
//     node tools/journeys/property_selftest.js
'use strict';
const {contradictions, deadEnds, unjudgedWarnings, unreadable, endFaults, foreignSettings} = require('./property');
const {recordFaults} = require('./record');
const {textOf} = require('./texts');
const {heldVerdict, allJourneys} = require('./run');
const {recordingOf, storyFaults, recorded, wordingNow, wordingRead} = require('./story');
const {settingsIn} = require('./settings_image');
const fs = require('fs');
const path = require('path');
const unpressed = require('./unpressed.json');

let failures = 0;
function check(what, got, want) {
  const ok = got === want;
  if (!ok) failures++;
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${what} (wanted ${want}, got ${got})`);
}

const action = {id: 'fpReadAgain', label: 'Listen again'};
// The page's whole text holds every heading and notice in it, as document.body.innerText does.
const state = (extra = {}) => ({phase: 'idle', heads: [], actions: [action], warnings: [], text: [].concat(extra.heads || [], extra.warnings || [], extra.notices || []).join('\n'), signature: 'x', lines: 99, sent: 99, at: 0, ...extra});
const boardWith = (console_, sent = []) => ({console: console_, sentLines: sent});

check('a button text cut in a state is reported, once', unreadable([state({cut: ['"Quadratisch" breaks inside "Quadratisch"']}), state({cut: ['"Quadratisch" breaks inside "Quadratisch"']})]).length, 1);
check('a state whose buttons all read whole is not', unreadable([state({cut: []}), state()]).length, 0);

const PANEL_LINE = '{"t":"panel","chip":"ESP32-S3","cfg":"none","id":"","panel":"0x0","wifi":true}';
const answeringBoard = boardWith([PANEL_LINE, PANEL_LINE], ['id', 'id', 'id']);
const silentBoard = boardWith([], ['id', 'id']);

// 1. The page says the board never spoke, while the console shows it answered every poll. The owner's fault of 2026-12-25.
check('a page claiming silence while the board answered is contradicted',
  contradictions([state({warnings: ['This board did not say who it is. Nothing is sent until you say so.']})], answeringBoard).length > 0, true);
check('the same claim against a board that really was silent is not contradicted',
  contradictions([state({warnings: ['This board did not say who it is.']})], silentBoard).length, 0);
check('the German words of the same claim are judged too',
  contradictions([state({warnings: ['Dieses Board hat nicht gesagt, wer es ist.']})], answeringBoard).length > 0, true);

// 2. A fingerprint part said to be missing while the record arrived. The other fault of 2026-12-25.
const recordBoard = boardWith(['{"t":"fp","v":3,"src":"probe"}']);
check('a page saying a part could not be read while the record arrived is contradicted',
  contradictions([state({warnings: [textOf('read.down.status', 'en')]})], recordBoard).length > 0, true);
check('the same words with no record on the console are not contradicted',
  contradictions([state({warnings: [textOf('read.down.status', 'en')]})], silentBoard).length, 0);

// 3. A state with nothing to press.
check('a state with no action is a dead end', deadEnds([state({actions: [], heads: ['Waiting for your panel to start']})]).length > 0, true);
check('a state with an action is not', deadEnds([state({heads: ['Waiting for your panel to start']})]).length, 0);
check('a state that is working and followed by another is not a dead end',
  deadEnds([state({actions: [], phase: 'working'}), state()]).length, 0);
check('a state that is working and followed by nothing is a dead end',
  deadEnds([state({actions: [], phase: 'working'})]).length > 0, true);
check('a state with no action that says the panel came up is not a dead end',
  deadEnds([state({actions: [], text: textOf('page.came.up.wifi', 'en')})]).length, 0);

// 3b. A state whose only action is the shell's Stop is a dead end for the person.
check('a state whose only action is Stop is a dead end',
  deadEnds([state({actions: [{id: 'progStop', label: 'Stop'}], heads: ['Waiting for your panel to start']})]).length > 0, true);
check('the same state with a real action beside Stop is not',
  deadEnds([state({actions: [{id: 'progStop', label: 'Stop'}, action], heads: ['Waiting for your panel to start']})]).length, 0);

// 4. A warning nothing in CLAIMS judges: the table cannot go stale behind a new string.
check('a warning with no entry in CLAIMS is reported', unjudgedWarnings([state({warnings: ['Something new happened here.']})]).length > 0, true);
check('a warning CLAIMS knows is not reported', unjudgedWarnings([state({warnings: ['This board did not say who it is.']})]).length, 0);

// 5. The run's record of itself: a hole where an answer should be, and a MAC no line carried.
check('a record storing "undefined" for an answer is a fault',
  recordFaults({details: 'asked draw.blue: undefined\nasked draw.red: undefined\n'}, silentBoard).length > 0, true);
check('a record with its answers filled in is not',
  recordFaults({details: 'asked draw.blue: the whole panel is blue\n'}, silentBoard).length, 0);
check('a record naming a MAC no line of the console carried is a fault',
  recordFaults({details: 'chip ESP32-S3, mac ending 8b:00\n'}, silentBoard).length > 0, true);
check('a record that read a fingerprint and names no MAC is a fault',
  recordFaults({details: 'chip ESP32-S3, mac ending unknown\n  sda 38 scl 39: ok, seen 0x38\n'}, silentBoard).length > 0, true);
check('a record with no fingerprint and no MAC is not a fault, because no firmware prints one',
  recordFaults({details: 'chip ESP32-S3, mac ending unknown\n'}, silentBoard).length, 0);
check('a record naming a MAC the console did carry is not',
  recordFaults({details: 'chip ESP32-S3, mac ending 8b:00\n'}, boardWith(['{"t":"panel","mac":"C0:4E:30:00:8B:00"}'])).length, 0);
check('a record naming the address the boot loader answered is not',
  recordFaults({details: 'chip ESP32-S3, mac ending 8b:00\n'}, {...silentBoard, loaderMac: 'c0:4e:30:00:8b:00'}).length, 0);
check('a record naming another address than the loader answered is a fault',
  recordFaults({details: 'chip ESP32-S3, mac ending 8b:01\n'}, {...silentBoard, loaderMac: 'c0:4e:30:00:8b:00'}).length > 0, true);

check('the page before its first paint is not a dead end',
      deadEnds([state({phase: '', actions: []}), state({heads: ['Choose your board']})]).length, 0);
check('a blank state that has reached a phase still is',
      deadEnds([state({phase: 'idle', actions: []})]).length, 1);

check('a record whose own log names the chip it calls unknown is a fault',
      recordFaults({details: 'chip unknown, mac ending unknown\n  [rom] step flash \u00b7 chip ESP32-C3\n'}, boardWith([])).length, 1);
check('a record that names the chip is not',
      recordFaults({details: 'chip ESP32-C3, mac ending unknown\n  [rom] step flash \u00b7 chip ESP32-C3\n'}, boardWith([])).length, 0);
check('the heading of the questions section is not an unanswered question',
      recordFaults({details: 'asked and answered:\n  none\n'}, boardWith([])).length, 0);
check('a question with no answer under it is',
      recordFaults({details: 'asked and answered:\n  asked draw.red: undefined\n'}, boardWith([])).length, 2);
check('a notice that is one of the state\u2019s own buttons needs no claim entry',
      unjudgedWarnings([state({warnings: ['Not this board (choose another port or stop)'], actions: [{id: 'fpNotThis', label: 'Not this board (choose another port or stop)'}]})]).length, 0);
check('a notice that states something still does',
      unjudgedWarnings([state({warnings: ['The flash is write-protected'], actions: [{id: 'fpNotThis', label: 'Not this board'}]})]).length, 1);

check('a bare state the page moved on from in a second is no dead end',
      deadEnds([state({heads: ['Writing the firmware'], actions: [], at: 1000}), state({heads: ['Your panel is up'], at: 2000})]).length, 0);
check('a bare state that stood for a minute is',
      deadEnds([state({heads: ['Writing the firmware'], actions: [], at: 1000}), state({heads: ['Your panel is up'], at: 61000})]).length, 1);

check('a flash-mode card naming a chip the port did not answer with is a contradiction',
      contradictions([state({heads: ['Board in flash mode: ESP32-S3, 16 MB of flash. Use it? Installing replaces what is on it.']})],
                     {...boardWith([]), chip: 'ESP32-C3'}).length, 1);
check('the same card naming the chip that did answer is not',
      contradictions([state({heads: ['Board in flash mode: ESP32-C3, 4 MB of flash. Use it? Installing replaces what is on it.']})],
                     {...boardWith([]), chip: 'ESP32-C3'}).length, 0);

check('the word ESP32 in a board\u2019s own title does not refute the flash-mode card',
      contradictions([state({heads: ['Elecrow CrowPanel ESP32 Terminal 3.5"', 'Board in flash mode: ESP32-S3, 16 MB of flash. Use it? Installing replaces what is on it.']})],
                     boardWith(['{"t":"panel","chip":"ESP32-S3"}'])).length, 0);

// The three faults the owner met on 2026-12-25 that no journey here reaches yet (#238), each as the state the page
// showed him, so the claim that would catch it is proved able to speak.
const TOUCH_PASSED = '{"t":"touch","part":"GT911","outcome":"passed","marks":4}';
const RED_SEEN = '{"t":"draw","pattern":"red","answer":"red"}';
const TOUCH_FAILED = '{"t":"touch","part":"GT911","outcome":"failed","marks":0}';
const newChipBoard = Object.assign(boardWith(['{"t":"panel","chip":"unknown","cfg":"none"}']), {chip: 'ESP32-P4'});

check('a page naming a chip its own loader did not read is contradicted',
      contradictions([state({notices: ['This board has an unknown chip; the board you picked needs an ESP32-P4.']})], newChipBoard).length, 1);
check('the same words naming the chip the loader did read are not',
      contradictions([state({notices: ['This board has an ESP32-P4 chip; the board you picked needs an ESP32-P4.']})], newChipBoard).length, 0);

check('an unverified board card that names no source for its data is contradicted',
      contradictions([state({notices: [textOf('card.unverified.text', 'en').replace('{source}', '')]})], silentBoard).length, 1);
check('the same card naming where the data came from is not',
      contradictions([state({notices: [textOf('card.unverified.text', 'en').replace('{source}', 'from github.com')]})], silentBoard).length, 0);

check('a page saying the test passed with no passing touch record is contradicted',
      contradictions([state({notices: ['The test passed. Starting the panel software.']})], boardWith([TOUCH_FAILED])).length, 1);
check('a page saying the test passed before any touch record at all is contradicted',
      contradictions([state({notices: ['The test passed. Starting the panel software.']})], silentBoard).length, 1);
check('the same words with a passing touch record are not',
      contradictions([state({notices: ['The test passed. Starting the panel software.']})], boardWith([RED_SEEN, TOUCH_PASSED])).length, 0);

check('a page blaming the board when nothing it recorded failed is contradicted',
      contradictions([state({notices: ['The settings did not pass the test. Nothing more is written to your board.']})], boardWith([TOUCH_PASSED])).length, 1);
check('the same words with a failed record are not',
      contradictions([state({notices: ['The settings did not pass the test.']})], boardWith([TOUCH_FAILED])).length, 0);

// What eleven plants of a second reader walked past on 2026-12-26.
const STORED_LINE = '{"t":"panel","cfg":"stored","id":"a"}', onBoard = state({text: 'The settings are on the board. saved.', heads: ['The settings are on the board.'], lines: 0});
check('a success nothing on the console supports is contradicted', contradictions([onBoard], silentBoard).length > 0, true);
check('the same success after the board stored its settings is not', contradictions([{...onBoard, lines: 1}], boardWith([STORED_LINE])).length, 0);
check('a success supported only by a line from before the last write is contradicted',
      contradictions([{...onBoard, lines: 1, saidAtWrite: 1}], boardWith([STORED_LINE])).length > 0, true);

const PICKED = 'setup id=a ctrl=ST7789 sig=1,2,3';
check('another board\u2019s pins are foreign settings', foreignSettings(boardWith([], ['setup len=9 mac=1 id=a ctrl=ST7789 sig=7,8,9']), PICKED).length, 1);
check('the picked board\u2019s own are not', foreignSettings(boardWith([], ['setup len=9 mac=1 id=a ctrl=ST7789 sig=1,2,3']), PICKED).length, 0);
check('a touch correction no tap measured is foreign', foreignSettings(boardWith([], ['setup id=a ctrl=ST7789 sig=1,2,3 tmirror_x=1']), PICKED).length, 1);

const ends = {page: ['confirm.kept'], board: /"state":"kept"/}, keptBoard = boardWith(['{"t":"confirm","state":"kept"}']);
const endedAt = text => ({last: state({text}), states: [state({text})]});
check('a journey that ends short of its last sentence is red', endFaults(ends, endedAt('Waiting for your answer'), keptBoard).length, 1);
check('one whose board never said its line is red', endFaults(ends, endedAt('Kept: the screen confirmed this setup.'), silentBoard).length, 1);
check('one that reached both is not', endFaults(ends, endedAt('Kept: the screen confirmed this setup.'), keptBoard).length, 0);

const answered = boardWith(['{"t":"answer","id":"draw.red","seq":4,"value":"red"}']), section = row => ({details: `asked and answered:\n${row}touch and screen:\n  none\n`});
check('a record that leaves out an answer the probe was given is a fault', recordFaults(section('  none\n'), answered).length, 1);
check('a record that holds another answer is a fault', recordFaults(section('  draw.red: Which colour? = blue\n'), answered).length, 1);
check('a record that holds the answer given is not', recordFaults(section('  draw.red: Which colour? = red\n'), answered).length, 0);

const row = {issue: 1, says: 'settings of the first'};
check('a held journey that passes is said', heldVerdict(row, {passed: true, problems: []}) !== '', true);
check('a held journey red for something else is said', heldVerdict(row, {passed: false, problems: ['the page threw']}) !== '', true);
check('a held journey red for its own reason is not', heldVerdict(row, {passed: false, problems: ['offered the settings of the first']}), '');

// A run against its recording: what a person sees, what the board is sent and what is written on it.
const told = (extra = {}) => ({shown: {'{a}': 9000, '{b}': 9000}, last: ['{b}'], sent: ['id', 'setup id=a'], repeated: [], written: ['0x0 loader.bin'], loader: ['after hard_reset'], left: [{runs: 'panel', boots: 2, settings: 'id=a'}],
  asked: ['GET /boards'], record: ['answered: red'], kept: {local: [], session: []}, counts: {'{left seconds=<n>}': 30}, unreadable: [], pressed: ['installGo'], ...extra});
const recording = recordingOf([{language: 'en', story: told()}, {language: 'en', story: told({shown: {'{a}': 9000, '{b}': 9000, '{seldom}': 300}})}, {language: 'de', story: told()}]);
const against = extra => storyFaults(told(extra), recording, 'en').length;
check('a run like its recording is no fault', against({}), 0);
check('a line that only some recorded runs showed is no fault', against({shown: {'{a}': 9000, '{b}': 9000, '{seldom}': 300}}), 0);
for (const [what, extra] of Object.entries({
  'a line nobody recorded': {shown: {'{a}': 9000, '{b}': 9000, undefined: 300}}, 'a line that is gone': {shown: {'{b}': 9000}}, 'another last screen': {last: ['{b}', 'button more: {more}']},
  'settings sent twice': {sent: ['id', 'setup id=a', 'setup id=a']}, 'lines sent in another order': {sent: ['setup id=a', 'id']}, 'another image': {written: ['0x0 4096 B of no published file']},
  'a board left with other settings': {left: [{runs: 'panel', boots: 2, settings: 'id=b'}]}, 'a sentence of another journey that stays': {shown: {'{a}': 9000, '{b}': 9000, '{page.wrong.chip}': 9000}}, 'a request nobody recorded': {asked: ['GET /boards', 'POST /boards {mac}']},
  'a record without its answer': {record: []}, 'something new kept in the browser': {kept: {local: ['pass'], session: []}}, 'a count that starts too high': {counts: {'{left seconds=<n>}': 300}},
  'grey on grey': {unreadable: ['"Install" is rgb(9, 9, 9) on rgb(8, 8, 8)']}})) check(`${what} is a fault`, against(extra) > 0, true);
check('a journey nobody recorded is a fault', storyFaults(told(), null, 'en').length, 1);

const image = Buffer.alloc(0x6000, 0xff);
check('a blank settings partition holds no settings image', settingsIn(image), null);

// Every button a journey shows is pressed by one, or listed with the reason nobody presses it: a dead one passes unnoticed otherwise.
const stories = [...new Set(allJourneys().map(journey => journey.story))].map(recorded).filter(Boolean);
const offered = new Set(stories.flatMap(story => [...Object.keys(story.shown.both), ...Object.keys(story.shown.en)]).map(line => (/^button ([\w-]+)[ :]/.exec(line) || [])[1]).filter(Boolean).map(id => id.replace(/^fpAnswer\d+$/, 'fpAnswer0')));
const pressed = new Set(stories.flatMap(story => story.pressed.map(selector => (/^\[id\^="fpAnswer"/.test(selector) ? 'fpAnswer0' : selector))));
const names = found => [...found].sort().join(', ');
check('buttons shown, never pressed and not in unpressed.json', names([...offered].filter(id => !pressed.has(id) && !(id in unpressed.buttons))), '');
check('buttons in unpressed.json that are pressed or gone', names(Object.keys(unpressed.buttons).filter(id => pressed.has(id) || !offered.has(id))), '');

// Every control the page can draw is worked by a journey, or by the test named for it in unpressed.json; `nobody` is a gap somebody has to close.
const source = name => fs.readFileSync(path.join(__dirname, '..', name), 'utf8');
const site = source('mksite.py'), drawn = site.slice(site.indexOf('\nFLOW_HTML = '), site.indexOf('\nDEBUG_HTML = ')) + source('fpflow.js');
const controls = new Set([...drawn.matchAll(/<(?:button|input|select|textarea)\b[^>]*?id="([\w-]+)/g), ...drawn.matchAll(/\bbutton\('([\w-]+)'/g)].map(([, id]) => id));
const worked = id => pressed.has(id) || [...pressed].some(selector => selector.startsWith(id)) || (id === 'fpAnswer' && pressed.has('fpAnswer0'));
const {hidden} = unpressed, inTest = (id, file) => new RegExp(`['#"]${id}\\d*['"\\]) ]`).test(source(file));
check('controls no journey works and unpressed.json does not name', names([...controls].filter(id => !worked(id) && !(id in unpressed.buttons) && !(id in hidden))), '');
check('controls in unpressed.json that a journey works or the page lost', names(Object.keys(hidden).filter(id => !controls.has(id) || worked(id))), '');
check('controls whose named test does not work them', names(Object.entries(hidden).filter(([id, by]) => (by === 'nobody' ? false : by === 'not offered' ? source('mksite.py').includes('askSupport') : !inTest(id, by))).map(([id]) => id)), '');

// The bus a setup line names is written as the number the panel's own header gives it; the simulated boards are SPI, so no journey sees the others.
const NVS = require('../nvsimage'), header = fs.readFileSync(path.join(__dirname, '..', '..', 'panel', 'main', 'panel.h'), 'utf8');
const wrongBuses = [...header.matchAll(/PANEL_BUS_(\w+) = (\d+)/g)].map(([, name, number]) => {
  const row = NVS.panelcfg(`id=any ctrl=ST7789 bus=${name.toLowerCase()} w=320 h=240 dw=0 sig=10,11,12,46,4,5,38`).find(([, , type, value]) => type === 'i32' && value === Number(number));
  return row && row[1] === 'bus' ? '' : name;
}).filter(Boolean);
check('buses the page writes under another number than panel.h', names(wrongBuses), '');

// A sentence that was changed is read in both languages before it is recorded: python3 tools/journeys.py record --only <any journey> prints it.
const now = wordingNow(), then = wordingRead();
check('sentences nobody has read since they changed', names(Object.keys(now).filter(key => JSON.stringify(now[key]) !== JSON.stringify(then[key]))), '');

console.log(failures ? `property_selftest: ${failures} check(s) could not be made to behave` : 'property_selftest: every check spoke on the fault it exists to find and was silent without it');
process.exit(failures ? 1 : 0);
