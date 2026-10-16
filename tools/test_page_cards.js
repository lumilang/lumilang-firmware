#!/usr/bin/env node
// @req WEB-58
// @req WEB-59
// @req WEB-60
// The card shell of the flashing page: one card on screen, only a press changes it, Back walks the stack, and focus lands on the new card.
// tools/test_page.js runs the scenarios; `node tools/test_page_cards.js --browser [--shot DIR]` measures the geometry in headless Chromium (a lab check).

'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const {createRequire} = require('module');
const {loadSettled, detectPage, generatePage, fakeBoards, API} = require('./pageharness');   // namecheck: ok the harness's own exports
const {BOARD} = require('./test_page_fp');

const LISTED = 'esp32-4848s040c';
const FOCUS_LINE = '    firstControl(card).focus();\n';
const pickBoard = (page, id) => page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === id).click();

async function cardScenarios({check, scenario}) {
  await scenario('every step is one card, nothing but a press changes it, and Back walks the stack (WEB-58)', async function cardSequence() {
    const page = await loadSettled({probe: {mode: 'silent'}}), seen = [];
    const note = label => seen.push(label + '=' + page.$('cards').dataset.card);
    note('load');
    const name = new RegExp('data-pick="' + LISTED + '"[^>]*><b>([^<]+)').exec(page.$('boardList').innerHTML)[1];
    pickBoard(page, LISTED); note('pick');
    check(page.$('cardHead').innerHTML.startsWith(name) && !page.$('boardPick').innerHTML.includes(name), 'the board card names the board in its header: ' + page.$('cardHead').innerHTML);
    await page.clock.advance(5000); note('idle');
    page.click('cardBack'); note('back');
    page.click('detectOpen'); note('detect');
    check(page.$('cardHead').textContent === 'Detect your board', 'the detection card has its heading: ' + page.$('cardHead').textContent);
    page.click('cardBack'); note('back');
    check(seen.join(' ') === 'load=select pick=board idle=board back=select detect=detect back=select', 'the cards: ' + seen.join(' '));
  });

  await scenario('a probe run stays on the detection card until the person presses something (WEB-58)', async function probeRunStays() {
    const page = await detectPage({probe: {mode: 'boot-report', fp: BOARD}});
    page.click('detectOpen');
    for (let tries = 0; tries < 100 && !page.$('fpChoice').innerHTML.includes('id="fpIdentify"'); tries++) {
      await new Promise(resolve => setTimeout(resolve, 20));
      await page.clock.advance(1);
    }
    page.click('fpIdentify');
    const cards = new Set();
    for (let spent = 0; spent < 16000; spent += 500) { await page.clock.advance(500); cards.add(page.$('cards').dataset.card); }
    check(page.sim.sent.includes('hello') && cards.size === 1 && cards.has('detect'), 'the probe ran and the card held: ' + [...cards]);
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

  await scenario('every card is a header, a body and an action area with fixed primary, secondary and link slots (WEB-59)', async function cardShape() {
    const html = generatePage(), css = html.match(new RegExp('<style>[^]*?</style>', 'g')).join('');
    const shapes = [...html.matchAll(new RegExp('<section class="screen-card" id="(\\w+)"[^]*?<header class="card-head">[^]*?<div class="card-body">[^]*?<div class="card-actions">' +
      '<div class="slot primary">[^]*?</div><div class="slot secondary"></div><div class="slot link">', 'g'))].map(found => found[1]);
    check(shapes.join(' ') === 'picker side', 'both cards have the three rows and slots in order: ' + shapes);
    check(css.includes('.screen-card{height:100%;display:grid;grid-template:auto minmax(0,1fr) 76px/minmax(0,1fr)') && css.includes('.slot:empty{visibility:hidden}'),
          'the rows have fixed heights and an empty slot keeps its place');
  });
}

// Each visible card's rows and slots, the focused control, and the page's horizontal overflow.
function measure() {
  const card = [...document.querySelectorAll('.screen-card')].find(node => node.getClientRects().length);
  const box = node => { const rect = node.getBoundingClientRect(); return [rect.x, rect.y, rect.width, rect.height].map(Math.round).join(','); };
  return {card: document.getElementById('cards').dataset.card, head: box(card.querySelector('.card-head')), body: box(card.querySelector('.card-body')),
    actions: box(card.querySelector('.card-actions')), slots: [...card.querySelectorAll('.card-actions .slot')].map(box).join(' '),
    focus: card.contains(document.activeElement) ? document.activeElement.id || document.activeElement.tagName : 'outside',
    overflow: document.documentElement.scrollWidth - window.innerWidth, animations: document.getAnimations().length};
}
const STEPS = [
  ['load', () => {}],
  ['pick', () => document.querySelector('#boardList [data-pick]').click()],
  ['back', () => document.getElementById('cardBack').click()],
  ['search', () => { const field = document.getElementById('pickFilter'); field.value = 'no-such-board'; field.dispatchEvent(new Event('input')); }],
  ['detect', () => document.getElementById('detectOpen')?.click()],
  ['back', () => document.getElementById('cardBack').click()],
];

// One pass of the steps; `plant` runs in the page after the first is measured, for a mutant the check must catch.
async function walkSteps(page, label, shots, plant) {
  const problems = [], first = {};
  for (const [step, act] of STEPS) {
    if (plant && step !== 'load') { await page.evaluate(plant); plant = null; }
    await page.evaluate(act);
    const animating = (await page.evaluate(measure)).animations;
    await new Promise(resolve => setTimeout(resolve, 250));
    const seen = await page.evaluate(measure);
    const before = first[seen.card] = first[seen.card] || seen;
    for (const row of ['head', 'body', 'slots']) if (seen[row] !== before[row]) problems.push(step + ': the ' + row + ' moved ' + before[row] + ' -> ' + seen[row]);
    if (seen.actions !== first[Object.keys(first)[0]].actions) problems.push(step + ': the action area moved ' + seen.actions);
    if (seen.focus === 'outside') problems.push(step + ': focus is outside the card');
    if (seen.overflow > 0) problems.push(step + ': the page scrolls sideways by ' + seen.overflow);
    if (label.includes('reduce') && animating) problems.push(step + ': a card change animates under reduced motion');
    if (shots && ['load', 'pick', 'detect'].includes(step)) await page.screenshot({path: path.join(shots, 'cards-' + label + '-' + step + '.png')});
    console.log('      ' + step.padEnd(7) + seen.card.padEnd(7) + 'actions ' + seen.actions + '  focus ' + seen.focus);
  }
  return problems;
}

// The page reaches only its own files and the board index, which the harness's fake service answers.
async function answerRequest(request, boards) {
  if (request.url().startsWith('file:')) return request.continue();
  if (!request.url().startsWith(API)) return request.abort();
  const reply = await boards(request.url().slice(API.length), {method: request.method()});
  return request.respond({status: reply.status, contentType: 'application/json', headers: Object.assign({'access-control-allow-origin': '*'}, reply.headers), body: JSON.stringify(reply.body)});
}

async function openPage(browser, file, width, scheme, motion) {
  const page = await browser.newPage(), boards = fakeBoards();
  await page.setViewport({width, height: width === 400 ? 800 : 900});
  await page.emulateMediaFeatures([{name: 'prefers-color-scheme', value: scheme}, {name: 'prefers-reduced-motion', value: motion}]);
  await page.setRequestInterception(true);
  page.on('request', request => answerRequest(request, boards));
  await page.goto('file://' + file, {waitUntil: 'domcontentloaded'});
  await page.waitForSelector('#boardList [data-pick]');
  return page;
}

async function browserCheck(shots) {
  const puppeteer = createRequire(process.env.NODE_PATH + '/x')('puppeteer-core');
  const file = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'page-cards-')), 'index.html');
  fs.writeFileSync(file, generatePage(undefined, 'index.html', null, {DF_SETUP_API: API}));
  const browser = await puppeteer.launch({executablePath: process.env.CHROME, args: ['--no-sandbox', '--headless=new']});
  const open = (width, scheme, motion) => openPage(browser, file, width, scheme, motion);
  let failures = 0;
  for (const width of [400, 1280]) {
    for (const [scheme, motion] of [['dark', 'no-preference'], ['light', 'reduce']]) {
      const label = width + '-' + scheme + (motion === 'reduce' ? '-reduce' : ''), page = await open(width, scheme, motion);
      console.log(label);
      const problems = await walkSteps(page, label, shots);
      failures += problems.length;
      for (const problem of problems) console.log('  FAIL  ' + problem);
      await page.close();
    }
    const mutant = await open(width, 'dark', 'no-preference');
    console.log(width + ' mutant: the Detect button is removed after load');
    const caught = await walkSteps(mutant, width + '-mutant', null, () => document.getElementById('detectOpen').remove());
    if (!caught.length) { failures++; console.log('  FAIL  a removed button went unseen'); } else console.log('  ok    caught: ' + caught[0]);
    await mutant.close();
  }
  await browser.close();
  return failures;
}

module.exports = cardScenarios;

if (require.main === module) {
  if (process.argv.includes('--help') || process.argv.includes('-h')) {
    console.log('usage: node tools/test_page_cards.js [--browser [--shot DIR]]\n  without --browser: the card scenarios on the page harness\n' +
      '  --browser: header, body, action area and slots keep their boxes across steps at 400 and 1280 px, both colour schemes; needs CHROME and NODE_PATH with puppeteer-core');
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
