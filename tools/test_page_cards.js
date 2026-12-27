#!/usr/bin/env node
// @req WEB-58
// @req WEB-59
// @req WEB-60
// @req WEB-69
// @req WEB-76
// The cards of the flashing page: one card on screen, only a press changes it, Back walks the stack (Stop during a run), focus lands on the new card,
// each run step is its own card with its buttons in the slots, and nothing of a finished card stays. tools/test_page.js runs the scenarios;
// `node tools/test_page_cards.js --browser [--shot DIR]` measures geometry, the information budget and leftovers in headless Chromium (a lab check).

'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const {createRequire} = require('module');
const {loadSettled, detectPage, openDetect, generatePage, fakeBoards, fpSession, probeSteps, API, HELLO} = require('./pageharness');   // namecheck: ok the harness's own exports
const {BOARD, STRONG, WEAK, SCAN, SIGNED, consentPage} = require('./test_page_fp');
const {probe, service: repairService, OPTIONS} = require('./test_page_probefirst');
const {clickValue} = require('./pageanswer');

// `--lang de` runs the tours and the browser in German; the budget and the order are checked in either.
const LANGUAGE = process.argv.includes('--lang') ? process.argv[process.argv.indexOf('--lang') + 1] : 'en', LANGUAGE_TAG = LANGUAGE === 'de' ? 'de-DE' : 'en-US';

const LISTED = 'esp32-4848s040c';
const FOCUS_LINE = '    if (!same) firstControl(card).focus();\n';
const CLEAR_LINE = "    if (!filled) for (const id of SLOTS) $(id).innerHTML = '';\n";
const count = (html, text) => html.split(text).length - 1;
const pickBoard = (page, id) => page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === id).click();

// The information budget of one card (tools/PAGE-SPEC.md §16): the browser check counts what is visible against it.
const BUDGET = {headingWords: 8, sentences: 2, words: 35, summaryLines: 2, details: 1, bodyControls: 3, safetyBullets: 3, safetySentences: 5, safetyWords: 70};   // WEB-76: the owner's note exceeds WEB-69's one lead sentence and 35 words, kept on purpose

// --- the run's cards, taken from the harness: what each one draws, for the scenarios here and the browser to replay --------------
const STEP_PARTS = ['cardHead', 'cardSummary', 'fpBox', 'slotPrimary', 'slotSecondary', 'slotLink'];
const SAFETY_PARTS = ['detectNote', 'probeWarn', 'fpChoice', 'detectWrites', 'detectHow', 'detectMoreHead'];
const markup = element => element.innerHTML || String(element.textContent || '').replace(/&/g, '&amp;').replace(/</g, '&lt;');
// The blocks under a card's body (WEB-100): the progress block with its time, the unplug note and Details, and the first flash's line.
const STATE_PARTS = ['progress', 'flashDetailsHead', 'progStatus', 'progPct', 'progLeft', 'progHelp', 'progStop', 'unplug', 'flashDetails', 'flashSaid'];
const stateOf = page => Object.assign(Object.fromEntries(STATE_PARTS.map(id => [id, {hidden: page.$(id).hidden === true, text: String(page.$(id).textContent || '')}])),
  {progMsg: {hidden: false, text: page.$('progress').querySelector('.msg').textContent}, progView: {hidden: page.$('progress').dataset.vh === '1', text: page.$('progress').dataset.state || ''}});
const snapshot = (page, label, parts = STEP_PARTS) => ({label, card: page.$('cards').dataset.card, run: !!page.$('cards').dataset.run, back: page.$('cardBack').textContent,
  html: Object.fromEntries(parts.map(id => [id, markup(page.$(id))])), state: stateOf(page)});
const ASK = (question, options) => ({kind: 'ask', id: 'ask.' + question, question_key: 'step.ask.' + question, options, why: ''});
// The widest answers a run offers: three shapes (German's Quadratisch is the longest word any button carries) and the
// seven size bands, each in two units. A narrower set hides the one fault these cards have: a label broken mid-word.
const RUN_STEPS = [ASK('shape', ['rect', 'square', 'round', 'dont_know']), ASK('touch', []), ASK('diagonal', ['lt2', '2to3', '3to4', '4to5', '5to6', '6to8', 'gt8', 'dont_know']), ASK('photo', []), SIGNED('dlc35010r', '7,8')];
const ASKED = new RegExp('data-ask="([^"]+)"');
// A button in a step's body that is neither an answer of its grid nor the size field's or the photo card's own.
const LOOSE_BUTTON = new RegExp('<button(?![^>]*id="(?:fpAnswer\\d+|fpAskSize\\d+|fpAskYes|fpAskNo|fpAskUse|fpAskPhoneOpen)")');
const DRAW_BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];

// What a person presses on each card of a run, until the install is offered.
function pressOn(page) {
  const box = page.step();
  for (const id of ['fpAskSize0', 'fpAskYes', 'fpTry', 'fpAnswer0', 'fpAskSkip']) if (box.includes('id="' + id + '"')) { page.click(id); return true; }
  return false;
}
// One detection run, card by card: the safety card, Start detection, then every card the run shows until the offer to install.
async function detectionRun(options = {}) {
  const page = await detectPage({lang: LANGUAGE, probe: {mode: 'boot-report', fp: BOARD, hello: HELLO, steps: probeSteps()}, mutate: options.mutate,
    service: fpSession.service({candidates: [STRONG], steps: RUN_STEPS.map(step => Object.assign({}, step))})});
  await page.clock.advance(60);
  await openDetect(page);
  const shots = [snapshot(page, 'detect', STEP_PARTS.concat(SAFETY_PARTS))];
  page.click('fpIdentify');
  for (let spent = 0; spent < 600 && !page.step().includes('id="fpUse"'); spent++) {
    await page.clock.advance(100);
    const last = shots[shots.length - 1], seen = snapshot(page, '');
    if (seen.card === last.card && seen.html.fpBox === last.html.fpBox) continue;
    seen.label = seen.card + '-' + shots.filter(shot => shot.card === seen.card).length;
    shots.push(seen);
    pressOn(page);
  }
  return {page, shots};
}
// A chosen board's test: its consent, the stripes, the four fills and the corner picture, and the failure card after an answer no setting mends.
const PREVIEWS = {stripes: 'stripes', blue: 'fill-blue', red: 'fill-red', green: 'fill-green', white: 'fill-white', letter: 'letter'};
async function drawRun() {
  const page = await detectPage({lang: LANGUAGE, probe: {mode: 'boot-report', hello: HELLO, steps: probe()}, builds: DRAW_BUILDS, service: repairService()});
  pickBoard(page, LISTED);
  await page.install('new', {chip: 'ESP32-S3'});
  for (let spent = 0; spent < 120 && !page.step().includes('id="testTry"'); spent++) await page.clock.advance(250);
  const shots = [snapshot(page, 'test-consent')];
  page.click('testTry');
  for (const [pattern, answer] of [['stripes', 'garbled'], ['blue', 'blue'], ['white', 'white'], ['red', 'red'], ['green', 'green'], ['letter', 'ok']]) {
    for (let spent = 0; spent < 120 && !page.step().includes('data-preview="' + PREVIEWS[pattern] + '"'); spent++) await page.clock.advance(250);
    shots.push(snapshot(page, 'draw-' + pattern));
    clickValue(page, answer);
    await page.clock.advance(300);
  }
  for (let spent = 0; spent < 400 && !page.step().includes('id="fpTestFailed"'); spent++) await page.clock.advance(250);
  shots.push(snapshot(page, 'test-failed'));
  return shots;
}
// The not-recognised answer with DEV session a3623d24's finding (SRV-72), the longest end card.
const FINDING = {name: 'XIAO ePaper driver board EE04', maker: 'Seeed Studio', url: 'https://wiki.seeedstudio.com/EE04_with_esphome_advanced', confidence: 'high', blocked: 'epaper'};
const withFinding = service => async (url, init) => {
  const reply = await service(url, init);
  return url.endsWith('/candidates') ? Object.assign({}, reply, {body: Object.assign({}, reply.body, {not_recognised: {can: []}, finding: FINDING})}) : reply;
};
// The bars question as the service path asks it: stripes seen, the third bar, the right bar (WEB-88).
async function barsRun() {
  const draw = {kind: 'draw', commands: ['lamp map clear', 'lamp map id=nm-epd-420.1a2b3c4d ctrl=SSD1683 bus=spi', 'draw bars hold=60000'], why: ''};
  const page = await fpSession({fp: BOARD, identify: true, page: {lang: LANGUAGE_TAG}, steps: probeSteps(), svc: fpSession.service({candidates: [STRONG, STRONG, STRONG], steps: [draw]})});
  const shots = [snapshot(page, 'bars-seen')];
  clickValue(page, 'yes'); shots.push(snapshot(page, 'bars-third'));
  clickValue(page, 'yellow'); shots.push(snapshot(page, 'bars-right'));
  return shots;
}
// The lamp question on its three kinds of step: the frame flashing, the backlight pins blinking, and nothing driven (WEB-90).
async function lampRun() {
  const shots = [];
  for (const [label, command] of [['lamp-pixels', 'lamp white=1 hold=20000 blink=1000'], ['lamp-backlight', 'lamp pins=5:1 white=1 hold=20000 blink=1000'], ['lamp-bare', 'lamp hold=20000']]) {
    const step = {kind: 'lamp', why: '', question: {id: 'lamp.lit', text: 'Is it lit? (the service)', options: ['lit', 'dark'].map(value => ({value, label: value}))}, commands: [command]};
    const page = await consentPage({page: {lang: LANGUAGE_TAG}, svc: fpSession.service({candidates: [WEAK], steps: [SCAN, step]})});
    page.click('fpTry');
    await page.clock.advance(100);
    shots.push(snapshot(page, label));
  }
  return shots;
}
// The touch card as the owner met it, the first flash's line still set: no square yet, then squares one after another on a resistive and on a capacitive controller, and a silent wait (WEB-100).
const TOUCH_MAP = 'lamp map id=dlc35010r ctrl=ST7789 bus=spi sig=14,13,12,15,2,-1,21', SQUARES = ['top-left', 'top-right', 'bottom-left', 'bottom-right'];
const squareNote = id => ({t: 'note', msg: 'touch the GREEN square (' + id + ') until it goes'});
async function touchRun(label, command, squares, silentMs = 0) {
  const words = require('./i18n/fingerprint.' + LANGUAGE + '.json');
  const page = await fpSession({fp: BOARD, identify: true, agree: true, page: {lang: LANGUAGE_TAG}, steps: probeSteps([], () => null),
    svc: fpSession.service({candidates: [STRONG, STRONG, STRONG], steps: [{kind: 'touch', commands: ['lamp map clear', TOUCH_MAP, command], board: 'dlc35010r', line: 'id=dlc35010r', why: ''}]})});
  await page.clock.advance(1000);
  page.$('flashSaid').textContent = 'ESP32-S3, 16 MB ' + (LANGUAGE === 'de' ? 'Flash' : 'flash') + ': ' + words['flash.first.combined'];
  page.$('flashSaid').hidden = false;
  for (const id of SQUARES.slice(0, squares)) { page.sim.say(squareNote(id)); await page.clock.advance(100); }
  await page.clock.advance(silentMs);
  return snapshot(page, label);
}
const SPI_TOUCH = 'touch spi cs=33', I2C_TOUCH = 'touch i2c sda=38 scl=39 ctrl=GT911';
const touchRuns = async () => [await touchRun('touch-start', SPI_TOUCH, 0), await touchRun('touch-spi-2', SPI_TOUCH, 2), await touchRun('touch-spi-silent', SPI_TOUCH, 2, 11000), await touchRun('touch-i2c-3', I2C_TOUCH, 3)];

// Every card a run can show, once: the browser replays these.
async function cardTour() {
  const {shots} = await detectionRun();
  const none = await fpSession({fp: BOARD, identify: true, page: {lang: LANGUAGE_TAG}, svc: fpSession.service({candidates: [], steps: [{kind: 'none', commands: [], why: ''}]})});
  const unknown = await fpSession({fp: BOARD, identify: true, page: {lang: LANGUAGE_TAG}, svc: withFinding(fpSession.service({candidates: [], steps: [{kind: 'none', commands: [], why: ''}]}))});
  return shots.concat(snapshot(none, 'none'), snapshot(unknown, 'not-recognised'), await drawRun(), await barsRun(), await lampRun(), await touchRuns());
}

async function shellScenarios({check, scenario}) {
  await scenario('every step is one card, nothing but a press changes it, and Back walks the stack (WEB-58)', async function cardSequence() {
    const page = await loadSettled({probe: {mode: 'silent'}}), seen = [];
    const note = label => seen.push(label + '=' + page.$('cards').dataset.card);
    note('load');
    const name = new RegExp('data-pick="' + LISTED + '"[^>]*><b>([^<]+)').exec(page.$('boardList').innerHTML)[1];
    pickBoard(page, LISTED); note('pick');
    check(page.$('cardHead').innerHTML.replace(new RegExp('<[^>]+>', 'g'), '').startsWith(name) && !page.$('boardPick').innerHTML.includes(name), 'the board card names the board in its header: ' + page.$('cardHead').innerHTML);
    await page.clock.advance(5000); note('idle');
    page.click('cardBack'); note('back');
    page.click('detectOpen'); note('detect');
    check(page.$('cardHead').textContent === 'Detect your board' && page.$('cardBack').textContent === '‹ Back', 'the safety card has its heading, and Back is Back: ' + page.$('cardHead').textContent);
    page.click('cardBack'); note('back');
    check(seen.join(' ') === 'load=select pick=board idle=board back=select detect=detect back=select', 'the cards: ' + seen.join(' '));
    check(['cardSummary', ...STEP_PARTS.slice(3)].every(id => !page.$(id).innerHTML), 'back on the list, the side card’s slots and summary are empty');
  });

  await scenario('a card change moves focus to the new card and names it once in the live region; the check fails without the focus (WEB-60)', async function focusMoves() {
    const page = await loadSettled({probe: {mode: 'silent'}});
    check(page.document.activeElement === page.$('picker'), 'after a load the first card takes focus');
    pickBoard(page, LISTED);
    check(page.document.activeElement === page.$('side') && page.$('cardSaid').textContent === page.$('cardHead').textContent, 'the board card: ' + page.$('cardSaid').textContent);
    page.click('cardBack');
    check(page.document.activeElement === page.$('picker') && page.$('cardSaid').textContent === 'Choose your board', 'back on the list: ' + page.$('cardSaid').textContent);
    const german = await loadSettled({probe: {mode: 'silent'}, lang: 'de'});
    german.click('detectOpen');
    check(german.$('cardSaid').textContent === 'Board erkennen' && german.$('cardBack').textContent === '‹ Zurück' && german.$('pickHead').textContent === 'Board auswählen', 'and in German');
    const mutant = await loadSettled({probe: {mode: 'silent'}, mutate: [[FOCUS_LINE, '']]});
    mutant.click('detectOpen');
    check(mutant.document.activeElement !== mutant.$('side'), 'mutation: a card change that keeps the old focus is caught');
  });

  await scenario('every card is a header with a summary strip, a body and an action area with fixed primary, secondary and link slots (WEB-59)', async function cardShape() {
    const html = generatePage(), css = html.match(new RegExp('<style>[^]*?</style>', 'g')).join('');
    const shapes = [...html.matchAll(new RegExp('<section class="screen-card" id="(\\w+)"[^]*?<header class="card-head">[^]*?<div class="card-body">[^]*?<div class="card-actions">' +
      '<div class="slot primary"[^>]*>[^]*?</div><div class="slot secondary"[^>]*></div><div class="slot link">', 'g'))].map(found => found[1]);
    check(shapes.join(' ') === 'picker side', 'both cards have the three rows and slots in order: ' + shapes);
    check(css.includes('.screen-card{height:100%;display:grid;grid-template:auto minmax(0,1fr) 76px/minmax(0,1fr)') && css.includes('.slot:empty{visibility:hidden}') &&
          new RegExp('\\.card-summary\\{[^}]*height:2\\.5em').test(css), 'the rows have fixed heights, the summary keeps two lines and an empty slot keeps its place');
  });
}

async function runScenarios({check, scenario}) {
  await scenario('a detection run shows each step as its own card, its buttons in the slots, and Back is Stop (WEB-58, WEB-59)', async function runCards() {
    const {page, shots} = await detectionRun();
    const cards = shots.map(shot => shot.card).filter((card, index, all) => card !== all[index - 1]);
    check(cards.join(' ') === 'detect probing ask offer look offer', 'the cards of one run: ' + cards.join(' '));
    check(shots.filter(shot => shot.card === 'ask').map(shot => ASKED.exec(shot.html.fpBox)[1]).join() === 'ask.shape,ask.touch,ask.diagonal,ask.photo', 'one card per question');
    const loose = shots.filter(shot => shot.card !== 'detect' && LOOSE_BUTTON.test(shot.html.fpBox));
    check(!loose.length, 'every button of a step sits in a slot or its answer grid: ' + loose.map(shot => shot.label));
    check(shots.slice(1).every(shot => shot.run && shot.back === '‹ Stop') && !shots[0].run && shots[0].back === '‹ Back', 'Back reads Stop on every run card and Back on the safety card');
    check(shots.filter(shot => shot.card !== 'detect').every(shot => STEP_PARTS.slice(3).every(id => count(shot.html[id], '<button') <= 1)), 'one button per slot');
    const summary = shots[shots.length - 1].html.cardSummary;
    const asked = shots.find(shot => shot.card === 'look').html.cardSummary;
    check(asked.split('<br>').length === 2 && asked.includes('Elecrow') && asked.includes('Rectangular · touch · Under 2 in (5.1 cm)'), 'the summary strip: the board, then the answers in the page’s words: ' + asked);
    check(!summary.includes('Elecrow') && summary.includes('Rectangular'), 'on the offer the heading names the board, so the strip does not: ' + summary);
    page.click('cardBack');
    check(page.$('cards').dataset.card === 'select' && !page.$('cards').dataset.run && ['cardSummary', ...STEP_PARTS.slice(3)].every(id => !page.$(id).innerHTML), 'Stop ends the run on board selection; the side card keeps no slot or summary of it');
    const mutant = (await detectionRun({mutate: [[CLEAR_LINE, '']]})).page;
    mutant.click('cardBack');
    check(STEP_PARTS.slice(3).some(id => mutant.$(id).innerHTML), 'mutation: a card change that keeps the last step’s buttons is caught');
  });

  await scenario('the safety card holds the bullets and Start detection; on every later card the CSS hides them, and on the safety card the run’s body (WEB-58)', async function safetyHidden() {
    const css = generatePage().match(new RegExp('<style>[^]*?</style>', 'g')).join('');
    check(css.includes('#cards:not([data-card="detect"]) :is(#detectNote,#detectShare,#probeWarn,#detectMore,#fpChoice,#detectChannel),#cards:not([data-run]) #fpBox,#cards[data-run] #fpCheck{display:none}'), 'the rule that hides an earlier card’s parts');
    const {shots} = await detectionRun();
    check(count(shots[0].html.probeWarn, '<li') === BUDGET.safetyBullets && shots[0].html.slotPrimary.includes('id="fpIdentify"') && shots[0].html.slotLink.includes('id="detectTell"'),
          'three bullets, Start detection in the primary slot, the session form behind the link: ' + shots[0].html.slotLink);
  });

  await scenario('the detect card centres Start detection, keeps the note and the check strip before the press only, and shows its other action as a secondary button (WEB-76, WEB-108)', async function detectCard() {
    const css = generatePage().match(new RegExp('<style>[^]*?</style>', 'g')).join('');
    check(css.includes('#cards[data-card="detect"] .slot.primary{grid-row:2;justify-content:center') && css.includes('#cards[data-card="detect"] .slot.primary .btn{width:min(100%,24rem);min-height:64px;font-size:1.25rem}') &&
          css.includes('.slot.secondary{display:none}'), 'the CSS puts the button in the middle row, large, and gives the secondary slot no row');
    for (const language of ['en', 'de']) {
      const problems = await detectCardProblems(language);
      check(problems.length === 0, language + ': ' + problems.join('; '));
    }
    for (const [name, from, to] of DETECT_MUTANTS) {
      const problems = await detectCardProblems('en', [[from, to]]);
      check(problems.length > 0, 'mutation caught, ' + name);
    }
  });

  await scenario('Start detection takes focus when the service answers late, unless a field is being typed in (WEB-76)', async function lateStartFocus() {
    const focusAfterAnswer = async (typing, mutate) => {
      let answer;
      const healthHeld = new Promise(resolve => { answer = resolve; }), served = fpSession.service({});
      const service = async (url, init) => { if (url.endsWith('/v1/health')) await healthHeld; return served(url, init); };
      const page = await detectPage({mutate, service, probe: {mode: 'boot-report', fp: BOARD, hello: HELLO}});
      page.click('detectOpen');
      if (typing) Object.assign(page.$('pickFilter'), {tagName: 'INPUT'}).focus();   // the harness builds declared elements as divs
      answer();
      await openDetect(page);
      return page.document.activeElement && page.document.activeElement.id;
    };
    check(await focusAfterAnswer(false) === 'fpIdentify', 'a late Start detection takes focus');
    check(await focusAfterAnswer(true) === 'pickFilter', 'a late Start detection leaves a typed field alone');
    check(await focusAfterAnswer(true, [['&& !typing) byId', ') byId']]) === 'fpIdentify', 'mutation caught: focus taken from the typed field');
    check(await focusAfterAnswer(false, [["byId('fpIdentify').focus();", ';']]) !== 'fpIdentify', 'mutation caught: no focus on a late Start detection');
  });

  await scenario('every screen-test card draws the picture and one button per answer the probe offers, in a fixed grid (WEB-59, WEB-68)', async function drawCards() {
    const shots = await drawRun();
    check(shots.map(shot => shot.card).join(' ') === 'test look look look look look look test', 'consent, the six pictures, the failure: ' + shots.map(shot => shot.label + '=' + shot.card).join(' '));
    for (const shot of shots.filter(shot => shot.card === 'look')) {
      const pattern = shot.label.slice('draw-'.length), answers = count(shot.html.fpBox, 'id="fpAnswer'), offered = pattern === 'letter' ? 3 : OPTIONS[pattern].length;   // WEB-106: normal, mirrored, I don't know
      check(shot.html.fpBox.includes('data-preview="' + PREVIEWS[pattern] + '"') && answers === offered && shot.html.fpBox.includes('class="fpaskgrid" data-options="' + answers + '"'),
            pattern + ': the preview and ' + offered + ' answers in the grid: ' + answers);
    }
    const letter = shots.find(shot => shot.label === 'draw-letter').html.fpBox;   // @req WEB-91
    check(['I can read it normally', 'It is mirrored'].every(label => letter.includes(label)) && !letter.includes('upside down') && letter.split('class="fporient"').length === 3,
          'the letter asks normal or mirrored, each with its drawn F, and no turn (WEB-106): ' + letter.slice(300, 700));
  });
}

// The detect card before and after the press, in one language: what it must show, hide and demote (WEB-76). Empty when all holds.
const DETECT_MUTANTS = [
  ['Start detection not in the primary slot', "byId('slotPrimary').innerHTML = serviceUp ? identifyButton(environment, tx, running) : '';", "byId('slotSecondary').innerHTML = serviceUp ? identifyButton(environment, tx, running) : '';"],
  ['the note missing', "$('detectNote').textContent = FP.say('probe.note') + ' ' + FP.say(off ? 'probe.sends.unshared' : 'probe.sends');", "$('detectNote').textContent = '';"],
  ['what detection sends unsaid', "FP.say('probe.note') + ' ' + FP.say(off ? 'probe.sends.unshared' : 'probe.sends');", "FP.say('probe.note');"],
  ['the safety strip removed', "['probe.warn.usb', 'probe.warn.external', 'probe.warn.mains'].map(", '[].map('],
  ['still shown after the press', 'byId(id).hidden = !!started;', 'byId(id).hidden = false;'],
  ['Tell us about the board a primary', "button('detectTell', 'detect.tell', 'btn ghost')", "button('detectTell', 'detect.tell', 'btn')"],
];
async function detectCardProblems(language, mutate) {
  const html = generatePage(), words = require('./i18n/fingerprint.' + language + '.json'), problems = [], expect = (ok, what) => { if (!ok) problems.push(what); };
  const page = await detectPage({lang: language, mutate, probe: {mode: 'boot-report', fp: BOARD, hello: HELLO, steps: probeSteps()}, service: fpSession.service({candidates: [STRONG], steps: RUN_STEPS.map(step => Object.assign({}, step))})});
  await page.clock.advance(60);
  await openDetect(page);
  const primary = page.$('slotPrimary').innerHTML, shown = id => page.$(id).hidden !== true;
  expect(count(primary, '<button') === 1 && primary.includes('class="btn" id="fpIdentify"') && primary.includes('>' + words['choice.identify'] + '<'), 'one primary Start detection: ' + primary);
  expect(page.$('detectNote').textContent === words['probe.note'] + ' ' + words['probe.sends'] && shown('detectNote'), 'the note, with what detection sends, is shown');
  const strip = page.$('probeWarn').innerHTML;
  expect(count(strip, '<li') === BUDGET.safetyBullets && ['usb', 'external', 'mains'].every(key => strip.includes(words['probe.warn.' + key])) && !strip.includes('warn"') && shown('probeWarn'), 'three safety lines, not styled as an error: ' + strip);
  expect(shown('detectMore') && page.$('detectMoreHead').textContent === words['choice.link'] && count(html, '<details id="detectMore">') === 1, 'the one disclosure');
  expect(!page.$('slotSecondary').innerHTML && page.$('slotLink').innerHTML.includes('class="btn ghost" id="detectTell"') && html.includes('class="link" id="cardBack"'), 'Tell us about the board is the secondary button, Back the link');
  page.click('fpIdentify');
  await page.clock.advance(300);
  expect(!['detectNote', 'detectShare', 'probeWarn', 'detectMore'].some(shown), 'after the press the note, the box, the strip and the disclosure are gone');
  page.click('cardBack');
  await openDetect(page);
  expect(['detectNote', 'detectShare', 'probeWarn', 'detectMore'].every(shown), 'back at the card they return');
  return problems;
}

async function cardScenarios(tools) {
  await shellScenarios(tools);
  await runScenarios(tools);
}

// --- the browser check -------------------------------------------------------------------------------------------------------------

// Each visible card's rows and slots, the focused control, and the page's horizontal overflow.
function measure() {
  const card = [...document.querySelectorAll('.screen-card')].find(node => node.getClientRects().length);
  const box = node => { const rect = node.getBoundingClientRect(); return [rect.x, rect.y, rect.width, rect.height].map(Math.round).join(','); };
  return {card: document.getElementById('cards').dataset.card, head: box(card.querySelector('.card-head')), body: box(card.querySelector('.card-body')),
    actions: box(card.querySelector('.card-actions')), slots: [...card.querySelectorAll('.card-actions .slot')].map(box).join(' '),
    buttons: [...card.querySelectorAll('.card-actions button')].map(button => button.id),
    focus: card.contains(document.activeElement) ? document.activeElement.id || document.activeElement.tagName : 'outside',
    overflow: document.documentElement.scrollWidth - window.innerWidth, animations: document.getAnimations().length, start: startBox()};
  function startBox() {
    const button = document.getElementById('fpIdentify'), strip = document.getElementById('probeWarn');
    if (document.getElementById('cards').dataset.card !== 'detect' || !button) return null;
    const inner = button.getBoundingClientRect(), outer = card.getBoundingClientRect();
    return {centre: Math.round(inner.x + inner.width / 2 - (outer.x + outer.width / 2)), width: Math.round(inner.width / outer.width * 100), height: Math.round(inner.height),
            focused: document.activeElement === button, stripBottom: Math.round(strip.getBoundingClientRect().bottom), viewport: window.innerHeight, phone: window.innerWidth <= 600};
  }
}
// The safety card's Start detection (WEB-76): in the middle, large, focused, with the check strip above the fold.
function startProblems(step, start) {
  const problems = [];
  if (Math.abs(start.centre) > 2) problems.push(step + ': Start detection is ' + start.centre + ' px off the middle of the card');
  if (start.height < 56 || start.width < (start.phone ? 90 : 30)) problems.push(step + ': Start detection is small, ' + start.width + '% wide, ' + start.height + ' px high');
  if (!start.focused) problems.push(step + ': Start detection has no focus');
  if (start.stripBottom > start.viewport) problems.push(step + ': the check strip ends at ' + start.stripBottom + ' px, below the fold of ' + start.viewport);
  return problems;
}
// What the visible card shows against the budget; runs in the page, so the budget comes in as an argument.
function overBudget(budget) {
  const card = [...document.querySelectorAll('.screen-card')].find(node => node.getClientRects().length), problems = [];
  const shown = node => node.getClientRects().length > 0 && getComputedStyle(node).visibility !== 'hidden' && !node.closest('details:not([open]) > :not(summary)');
  const body = card.querySelector('.card-body'), safety = document.getElementById('cards').dataset.card === 'detect';
  const outside = node => !node.closest('.fpaskgrid, .fpprev, #progress, summary, button');
  const blocks = [...body.querySelectorAll('p, li, .notice > strong')].filter(shown).filter(outside).filter(node => !node.parentElement.closest('p, li, label'));
  const bullets = blocks.filter(node => node.tagName === 'LI'), text = blocks.filter(node => node.tagName !== 'LI').map(node => node.textContent.trim()).join(' ');
  const sentences = (text.match(new RegExp('[^.!?]+[.!?]+(?=\\s|$)', 'g')) || []).length, words = text.split(new RegExp('\\s+')).filter(Boolean).length;
  const heading = card.querySelector('.card-head h2').textContent.trim().split(new RegExp('\\s+')).length, summary = card.querySelector('.card-summary');
  const details = [...body.querySelectorAll('details:not(#flashDetails)')].filter(shown), controls = [...body.querySelectorAll('button, input, select, textarea')].filter(shown).filter(node => !node.closest('.fpaskgrid'));
  if (heading > budget.headingWords) problems.push('heading of ' + heading + ' words');
  if (summary && (summary.innerHTML.split('<br>').length > budget.summaryLines || summary.scrollHeight > summary.clientHeight + 1)) problems.push('summary over two lines');
  if (sentences > (safety ? budget.safetySentences : budget.sentences)) problems.push(sentences + ' sentences: ' + text.slice(0, 120));
  if (words > (safety ? budget.safetyWords : budget.words)) problems.push(words + ' words');
  if (bullets.length > (safety ? budget.safetyBullets : 0)) problems.push(bullets.length + ' bullets');
  if (details.length > budget.details || details.some(node => node.open)) problems.push(details.length + ' Details, open: ' + details.some(node => node.open));
  if (controls.length > budget.bodyControls) problems.push(controls.length + ' controls in the body outside the answer grid');
  return problems;
}
// WEB-108: a button's label breaks at spaces, never inside a word, so a word wider than the button is the fault to catch -
// the break itself is only how the browser shows it. Each visible word is measured against the button's content box. Runs in the page.
function narrowButtons() {
  const shown = node => node.getClientRects().length > 0 && getComputedStyle(node).visibility !== 'hidden' && !node.closest('details:not([open]) > :not(summary)');
  const ruler = document.createElement('span');
  ruler.style.cssText = 'position:absolute;left:-9999px;top:0;white-space:pre;visibility:hidden';
  document.body.appendChild(ruler);
  const narrow = [];
  for (const button of [...document.querySelectorAll('.card-body button, .card-actions button')].filter(shown)) {
    const style = getComputedStyle(button);
    ruler.style.font = style.font;
    ruler.style.letterSpacing = style.letterSpacing;
    let widest = 0, longest = '';
    for (const word of button.textContent.trim().split(new RegExp('\\s+')).filter(Boolean)) {
      ruler.textContent = word;
      if (ruler.offsetWidth > widest) { widest = ruler.offsetWidth; longest = word; }
    }
    const room = button.clientWidth - parseFloat(style.paddingLeft) - parseFloat(style.paddingRight);
    if (widest > room + 0.5) narrow.push('“' + longest + '” needs ' + Math.ceil(widest) + ' px in a button with ' + Math.floor(room) + ' px: ' + button.textContent.trim().slice(0, 40));
  }
  ruler.remove();
  return narrow;
}
// WEB-100: where the person acts, the body leads the card and what sits under it is quiet; on any card the heading is whole. Runs in the page.
function directionProblems(acting, name) {
  const problems = [], visible = node => node.getClientRects().length > 0 && getComputedStyle(node).visibility !== 'hidden';
  const heading = document.querySelector('#side .card-head h2'), body = document.getElementById('fpBox'), progress = document.getElementById('progress'), unplug = document.getElementById('unplug');
  if (['touch', 'ask', 'look', 'listen'].includes(name) && heading.scrollWidth > heading.clientWidth + 1) problems.push('the heading is cut off: ' + heading.textContent.trim());
  if (!acting.includes(name)) return problems;
  const size = node => parseFloat(getComputedStyle(node).fontSize);
  if (visible(progress) && body.getBoundingClientRect().top > progress.getBoundingClientRect().top) problems.push('the body is below the progress block');
  if ([...progress.querySelectorAll('.prow, .msg')].some(visible)) problems.push('the bar or its message shows on a card that asks');
  if (visible(unplug) && (size(unplug) >= size(heading) || getComputedStyle(unplug).fontWeight >= 600 || parseFloat(getComputedStyle(unplug).borderTopWidth) > 0)) problems.push('the unplug note is louder than a note');
  return problems;
}
// WEB-100: the instruction of a touch or listen card is large, and the corner diagram is the thing the eye finds. Runs in the page.
function instructionProblems(name) {
  const heading = document.querySelector('#side .card-head h2'), map = document.getElementById('fpTouchMap'), size = parseFloat(getComputedStyle(heading).fontSize), problems = [];
  if (size < 25) problems.push('the instruction is only ' + size + ' px');
  if (name === 'touch' && map.getBoundingClientRect().width < 100) problems.push('the corner diagram is small');
  return problems;
}
// The content a person sees on the visible card: the body's text and controls and the slots' buttons, Back aside.
function noteVisible() {
  const card = [...document.querySelectorAll('.screen-card')].find(node => node.getClientRects().length);
  const shown = node => node.getClientRects().length > 0 && getComputedStyle(node).visibility !== 'hidden' && !node.closest('details:not([open]) > :not(summary)');
  window.cardSeen = [...card.querySelectorAll('.card-body p, .card-body li, .card-body button, .card-body input, .card-body details, .card-actions button:not(#cardBack)')].filter(shown).filter(node => !node.closest('#progress'));   // the progress block is the page's, not the card before
}
// What of the last card is still visible on this one.
function leftovers() {
  const shown = node => node.isConnected && node.getClientRects().length > 0 && getComputedStyle(node).visibility !== 'hidden' && !node.closest('details:not([open]) > :not(summary)');
  return (window.cardSeen || []).filter(shown).map(node => node.id || node.tagName + ':' + node.textContent.trim().slice(0, 30));
}
// A run card from the harness, drawn into the real page: the safety card's parts once, every later card's head, summary, body and slots.
function replay(shot) {
  for (const [id, html] of Object.entries(shot.html)) document.getElementById(id).innerHTML = html;
  for (const [id, shown] of Object.entries(shot.state)) {
    if (id === 'progMsg') { document.querySelector('#progress .msg').textContent = shown.text; continue; }
    if (id === 'progView') { document.getElementById('progress').dataset.state = shown.text; if (shown.hidden) document.getElementById('progress').dataset.vh = '1'; else delete document.getElementById('progress').dataset.vh; continue; }
    const node = document.getElementById(id);
    node.hidden = shown.hidden;
    if (!['progress', 'flashDetails'].includes(id)) node.textContent = shown.text;
  }
  const cards = document.getElementById('cards');
  cards.dataset.card = shot.card;
  if (shot.run) cards.dataset.run = 'on'; else delete cards.dataset.run;
  document.getElementById('detectPanel').hidden = false;
  document.getElementById('boardCard').hidden = true;
  document.getElementById('cardBack').textContent = shot.back;
}
const INSTRUCTION = ['touch', 'listen'];   // the cards whose heading is the instruction: large, wrapping, a taller header (WEB-100)
const ACTING = ['ask', 'look', 'touch', 'listen', 'offer', 'test'];   // the cards where the person acts (WEB-100)
const LAST = () => { const body = document.getElementById('fpBox'); body.parentNode.appendChild(body); };   // the body after the progress block
const STEPS = [
  ['load', () => {}],
  ['pick', () => document.querySelector('#boardList [data-pick]').click()],
  ['back', () => document.getElementById('cardBack').click()],
  ['search', () => { const field = document.getElementById('pickFilter'); field.value = 'no-such-board'; field.dispatchEvent(new Event('input')); }],
  ['detect', () => document.getElementById('detectOpen')?.click()],
  ['back', () => document.getElementById('cardBack').click()],
];

// The rows of a card against the first card's, and its head and body against its own first state where the header grows with the instruction.
function rowProblems(shot, seen, rows, own) {
  return ['head', 'body', 'actions', 'slots'].filter(row => seen[row] !== (['head', 'body'].includes(row) && INSTRUCTION.includes(shot.card) ? own : rows)[row])
    .map(row => shot.label + ': the ' + row + ' moved ' + (['head', 'body'].includes(row) && INSTRUCTION.includes(shot.card) ? own : rows)[row] + ' -> ' + seen[row]);
}
// What one step broke: a row or slot that moved against the card's first look, a removed button, focus outside, sideways scroll, motion under reduce.
function stepProblems(step, seen, before, firstCard, animated) {
  const problems = [];
  for (const row of ['head', 'body', 'slots']) if (seen[row] !== before[row]) problems.push(step + ': the ' + row + ' moved ' + before[row] + ' -> ' + seen[row]);
  if (seen.card !== 'detect' && seen.actions !== firstCard.actions) problems.push(step + ': the action area moved ' + seen.actions);
  if (seen.start) problems.push(...startProblems(step, seen.start));
  for (const id of before.buttons) if (!seen.buttons.includes(id)) problems.push(step + ': the ' + id + ' button was removed, not hidden');
  if (seen.focus === 'outside') problems.push(step + ': focus is outside the card');
  if (seen.overflow > 0) problems.push(step + ': the page scrolls sideways by ' + seen.overflow);
  if (animated) problems.push(step + ': a card change animates under reduced motion');
  return problems;
}
// One pass of the steps; `plant` runs in the page after the first is measured, for a mutant the check must catch.
async function walkSteps(page, label, shots, plant) {
  const problems = [], first = {};
  for (const [step, act] of STEPS) {
    if (plant && step !== 'load') { await page.evaluate(plant); plant = null; }
    await page.evaluate(act);
    const animating = (await page.evaluate(measure)).animations;
    await new Promise(resolve => setTimeout(resolve, 250));
    const seen = await page.evaluate(measure);
    first[seen.card] = first[seen.card] || seen;
    problems.push(...stepProblems(step, seen, first[seen.card], first[Object.keys(first)[0]], label.includes('reduce') && animating));
    problems.push(...await narrowProblems(page, step));
    if (shots && ['load', 'pick', 'detect'].includes(step)) await page.screenshot({path: path.join(shots, 'cards-' + LANGUAGE + '-' + label + '-' + step + '.png')});
    console.log('      ' + step.padEnd(14) + seen.card.padEnd(8) + 'actions ' + seen.actions + '  focus ' + seen.focus);
  }
  return problems;
}
// What narrowButtons found on the card now drawn, named for it.
const narrowProblems = async (page, label) => (await page.evaluate(narrowButtons)).map(narrow => label + ': a label does not fit its button, ' + narrow);
// The run's cards replayed in order: each keeps the side card's rows, stays in budget, and shows nothing of the card before it.
async function walkTour(page, tour, label, shots, plant) {
  const problems = [];
  let rows = null;
  const first = {};   // a card keeps its rows across its own states; an instruction card's header is taller than the others'
  for (const shot of tour) {
    await page.evaluate(noteVisible);
    await page.evaluate(replay, shot);
    if (plant) await page.evaluate(plant);
    const seen = await page.evaluate(measure), over = await page.evaluate(overBudget, BUDGET), left = await page.evaluate(leftovers);
    problems.push(...await narrowProblems(page, shot.label));
    if (shot.card !== 'detect') rows = rows || seen;   // the safety card lays itself out around its button (WEB-76)
    first[shot.card] = first[shot.card] || seen;
    if (shot.card !== 'detect') problems.push(...rowProblems(shot, seen, rows, first[shot.card]));
    const large = INSTRUCTION.includes(shot.card) ? await page.evaluate(instructionProblems, shot.card) : [];
    for (const problem of over.map(found => 'over budget, ' + found).concat(await page.evaluate(directionProblems, ACTING, shot.card), large)) problems.push(shot.label + ': ' + problem);
    if (seen.start) problems.push(...startProblems(shot.label, Object.assign(seen.start, {focused: true})));   // a replay has no focus to judge; the steps walk does
    if (shot !== tour[0] && left.length) problems.push(shot.label + ': still visible from the card before: ' + left.join(', '));
    if (seen.overflow > 0) problems.push(shot.label + ': the page scrolls sideways by ' + seen.overflow);
    if (shots) await page.screenshot({path: path.join(shots, 'card-' + LANGUAGE + '-' + label + '-' + shot.label + '.png')});
    console.log('      ' + shot.label.padEnd(14) + shot.card.padEnd(8) + (over.length ? 'OVER ' + over.join('; ') : 'in budget'));
  }
  return problems;
}

// The page reaches only its own files and the board index, which the harness's fake service answers.
async function answerRequest(request, boards) {
  if (request.url().startsWith('file:')) return request.continue();
  if (!request.url().startsWith(API)) return request.abort();
  if (request.url() === API + '/v1/health') return request.respond({status: 200, contentType: 'application/json', headers: {'access-control-allow-origin': '*'}, body: '{"ok":true}'});   // Start detection is offered once the service answers
  const reply = await boards(request.url().slice(API.length), {method: request.method()});
  return request.respond({status: reply.status, contentType: 'application/json', headers: Object.assign({'access-control-allow-origin': '*'}, reply.headers), body: JSON.stringify(reply.body)});
}

async function openPage(browser, file, width, scheme, motion) {
  const page = await browser.newPage(), boards = fakeBoards();
  await page.setViewport({width, height: width === 400 ? 800 : 900});
  await page.evaluateOnNewDocument(tag => Object.defineProperty(navigator, 'language', {get: () => tag}), LANGUAGE_TAG);
  await page.emulateMediaFeatures([{name: 'prefers-color-scheme', value: scheme}, {name: 'prefers-reduced-motion', value: motion}]);
  await page.setRequestInterception(true);
  page.on('request', request => answerRequest(request, boards));
  await page.goto('file://' + file, {waitUntil: 'domcontentloaded'});
  await page.waitForSelector('#boardList [data-pick]');
  return page;
}

// A mutant the check must catch; `caught` is what it found.
function reportMutant(what, caught) {
  if (!caught.length) { console.log('  FAIL  ' + what + ' went unseen'); return 1; }
  console.log('  ok    ' + what + ' caught: ' + caught[0]);
  return 0;
}
const EXTRA_TEXT = () => document.getElementById('fpBox').insertAdjacentHTML('beforeend', '<p>One sentence too many. And another one here.</p>');
const SMALL_START = () => document.head.insertAdjacentHTML('beforeend', '<style>#cards .slot.primary{justify-content:flex-start!important}#cards .slot.primary .btn{min-height:0!important;width:80px!important}</style>');
const SHOW_SAFETY = () => document.head.insertAdjacentHTML('beforeend', '<style>#cards #probeWarn{display:block!important}</style>');
// The narrow answer grid this page had until a German label was cut in half: the columns the swatches use, for words too.
const NARROW_GRID = () => document.head.insertAdjacentHTML('beforeend', '<style>#cards .fpaskgrid{grid-template-columns:repeat(auto-fill,minmax(8rem,1fr))!important}</style>');

// The code field in a real browser: typed a digit at a time across the countdown's redraws, and typed fast. `redraw` plants the old per-tick redraw.
async function typingCheck(browser, redraw) {
  const source = generatePage(undefined, 'index.html', null, {DF_SETUP_API: API}).replace('FP.init();', 'window.fingerprintFlow = FP; FP.init();');
  const file = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'page-typing-')), 'index.html');
  fs.writeFileSync(file, redraw ? source.replace('if (box.dataset.shape !== shape || !$(\'fpConfirmHead\')) {', 'if (true) {') : source);
  const page = await openPage(browser, file, 400, 'dark', 'no-preference');
  await page.evaluate(() => {
    document.querySelector('#boardList [data-pick]').click();
    window.fingerprintFlow.setupDone({trial: true});
    window.fingerprintFlow.onConfirm({t: 'confirm', state: 'asking', input: 'digits', seconds: 30});
  });
  const field = () => page.evaluate(() => ({value: document.getElementById('fpConfirmDigits').value, focused: document.activeElement.id === 'fpConfirmDigits'}));
  await page.click('#fpConfirmDigits');   // the person taps the field
  await page.keyboard.type('4');
  await new Promise(resolve => setTimeout(resolve, 2200));
  await page.keyboard.type('2');
  const slow = await field();
  await page.evaluate(() => { document.getElementById('fpConfirmDigits').value = ''; });
  await page.click('#fpConfirmDigits');
  await page.keyboard.type('73');
  const fast = await field();
  await page.close();
  return [slow.value === '42' && slow.focused ? '' : 'typed slowly: ' + JSON.stringify(slow), fast.value === '73' && fast.focused ? '' : 'typed fast: ' + JSON.stringify(fast)].filter(Boolean);
}

// @req WEB-93 - text a person selects in a card and in the Details stays selected when the page draws the same content again, and in a real browser a rewrite of the same
// content is what drops it. `rewrite` swaps the page's guarded write for a plain one.
async function selectionCheck(browser, rewrite) {
  let source = generatePage(undefined, 'index.html', null, {DF_SETUP_API: API}).replace('FP.init();', 'window.pageParts = {stepCard, drawDetails}; FP.init();');
  if (rewrite) source = source.replace("put($('fpBox'), body, 'innerHTML');", "$('fpBox').innerHTML = body;").replace("put($('flashLog'), currentReport());", "$('flashLog').textContent = currentReport();");
  const file = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'page-selection-')), 'index.html');
  fs.writeFileSync(file, source);
  const page = await openPage(browser, file, 1280, 'dark', 'no-preference');
  const problems = await page.evaluate(() => {
    const found = [], held = () => getSelection().toString();
    window.pageParts.stepCard('ask', '<p id="sample">Which shape does the screen have?</p>', {head: 'A question about your board', primary: '<button class="btn" id="x">Round</button>'});
    getSelection().selectAllChildren(document.getElementById('sample'));
    window.pageParts.stepCard('ask', '<p id="sample">Which shape does the screen have?</p>', {head: 'A question about your board', primary: '<button class="btn" id="x">Round</button>'});
    if (!held()) found.push('a card drawn again with the same content lost the selection in its text');
    window.pageParts.drawDetails();
    const progress = document.getElementById('progress');   // the block the Details sit in shows while a run works
    progress.hidden = false; delete progress.dataset.vh;
    document.getElementById('flashDetails').open = true;
    getSelection().selectAllChildren(document.getElementById('flashLog'));
    window.pageParts.drawDetails();
    if (!held()) found.push('the Details drawn again with the same content lost the selection');
    return found;
  });
  await page.close();
  return problems;
}

async function browserCheck(shots) {
  const puppeteer = createRequire(process.env.NODE_PATH + '/x')('puppeteer-core');
  const file = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'page-cards-')), 'index.html');
  fs.writeFileSync(file, generatePage(undefined, 'index.html', null, {DF_SETUP_API: API}));
  const tour = await cardTour();
  const browser = await puppeteer.launch({executablePath: process.env.CHROME, args: ['--no-sandbox', '--headless=new']});
  const open = (width, scheme, motion) => openPage(browser, file, width, scheme, motion);
  let failures = 0;
  for (const width of [400, 1280]) {
    for (const [scheme, motion] of [['dark', 'no-preference'], ['light', 'reduce']]) {
      const label = width + '-' + scheme + (motion === 'reduce' ? '-reduce' : ''), page = await open(width, scheme, motion);
      console.log(label);
      const problems = (await walkSteps(page, label, shots)).concat(await walkTour(page, tour, label, scheme === 'dark' ? shots : null));
      failures += problems.length;
      for (const problem of problems) console.log('  FAIL  ' + problem);
      await page.close();
    }
    const mutant = await open(width, 'dark', 'no-preference');
    console.log(width + ' mutants: a removed button, a card over budget, an earlier card left visible' + (width === 1280 ? ', a label that does not fit' : ''));
    failures += reportMutant('a removed button', await walkSteps(mutant, width + '-mutant', null, () => document.getElementById('detectOpen').remove()));
    failures += reportMutant('a third sentence', (await walkTour(mutant, tour.slice(1, 2), width + '-mutant', null, EXTRA_TEXT)).filter(problem => problem.includes('over budget')));
    failures += reportMutant('the safety text on a later card', (await walkTour(mutant, tour.slice(0, 2), width + '-mutant', null, SHOW_SAFETY)).filter(problem => problem.includes('still visible')));
    failures += reportMutant('the action after the progress block', (await walkTour(mutant, tour.filter(shot => shot.label === 'touch-spi-2'), width + '-mutant', null, LAST)).filter(problem => problem.includes('below the progress')));
    // Only where the old rule still fits two columns: on a phone it had already dropped to one, which is why the fault showed on the wider window.
    if (width === 1280) failures += reportMutant('an answer grid too narrow for its longest word', (await walkTour(mutant, tour.filter(shot => shot.card === 'ask'), width + '-mutant', null, NARROW_GRID)).filter(problem => problem.includes('does not fit')));
    await mutant.close();
    const small = await open(width, 'dark', 'no-preference');
    failures += reportMutant('a small Start detection', (await walkSteps(small, width + '-mutant', null, SMALL_START)).filter(problem => problem.includes('small')));
    await small.close();
  }
  const typing = await typingCheck(browser, false);
  console.log('code field' + (typing.length ? '' : ' ok'));
  for (const problem of typing) console.log('  FAIL  ' + problem);
  failures += typing.length;
  failures += reportMutant('a code field redrawn on every tick', await typingCheck(browser, true));
  const selection = await selectionCheck(browser, false);
  console.log('selection' + (selection.length ? '' : ' ok'));
  for (const problem of selection) console.log('  FAIL  ' + problem);
  failures += selection.length;
  failures += reportMutant('a card and Details written again with the same content', await selectionCheck(browser, true));
  await browser.close();
  return failures;
}

module.exports = cardScenarios;

if (require.main === module) {
  if (process.argv.includes('--help') || process.argv.includes('-h')) {
    console.log('usage: node tools/test_page_cards.js [--browser [--shot DIR]]\n  without --browser: the card scenarios on the page harness\n' +
      '  --browser: rows and slots keep their boxes across steps, and every run card (replayed from the harness) stays in the information budget and\n' +
      '  shows nothing of the card before it, at 400 and 1280 px in both colour schemes, and text selected in a card and the Details survives the same content drawn again; --shot writes a PNG per card; needs CHROME and NODE_PATH with puppeteer-core');
    process.exit(0);
  }
  const shots = process.argv.includes('--shot') ? process.argv[process.argv.indexOf('--shot') + 1] : null;
  (async () => {
    if (process.argv.includes('--browser')) process.exit(await browserCheck(shots) ? 1 : 0);
    let fails = 0;
    await cardScenarios({check: (ok, what) => { if (!ok) { fails++; console.log('  FAIL  ' + what); } }, scenario: async (name, run) => { console.log(name); await run(); }});
    process.exit(fails ? 1 : 0);
  })().catch(error => { console.error(error); process.exit(2); });
}
