#!/usr/bin/env node
// @req WEB-116
// What a test came to is still on screen after the page has gone on: the sentence is looked for on the cards that follow, not in the card the
// same step replaces (tools/test_page.js runs this).

'use strict';
const {detectPage, confirmOnGlass, HELLO} = require('./pageharness');
const {clickValue} = require('./pageanswer');
const {probe, panelDoor, service} = require('./test_page_probefirst');

const BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const BOARD = 'esp32-4848s040c', PICTURES = ['ok', 'blue', 'white', 'red', 'green', 'tl'];
const WORDS = {
  en: {skipped: 'The pictures passed. Touch was not tested, so the panel software checks it.', failed: 'The pictures passed, but touch did not. The panel software checks touch again.', passed: 'The test passed.'},
  de: {skipped: 'Die Bilder haben bestanden. Touch wurde nicht getestet, deshalb prüft die Panel-Software ihn.', failed: 'Die Bilder haben bestanden, Touch nicht. Die Panel-Software prüft Touch noch einmal.', passed: 'Der Test ist bestanden.'},
};
const LOST = [["    sayOutcome(FP.say(going || (beside ? 'test.passed' : 'test.passed.second')), !!going);\n", '']];

// The person picks a board, answers the pictures and ends the touch test in one of three ways; every card shown from then on is kept, by step.
async function cardsAfter(how, {language = 'en', mutate, rollback = false, rom = {}} = {}) {
  const page = await detectPage({lang: language, mutate, builds: BUILDS, service: service(), rom: Object.assign({flashId: 0x1840ef}, rom),
    probe: {mode: 'boot-report', hello: Object.assign({}, HELLO, {letter: false}), steps: probe(panelDoor({up: false, cfg: 'none', wifi: false, rollback}))}});
  const until = async (id, limit = 160) => { for (let spent = 0; spent < limit && !page.step().includes('id="' + id + '"'); spent++) await page.clock.advance(250); };
  page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === BOARD).click();
  await page.install('new');
  await until('testTry');
  page.click('testTry');
  for (const answer of PICTURES) { await until('fpAnswer0'); clickValue(page, answer); await page.clock.advance(300); }
  await until('touchTry');
  if (how === 'failed') { page.holdTouch = true; page.sim.touchRecord = {outcome: 'failed', hits: [{id: 'top-left', hit: false, x: 5, y: 5, dx: 40, dy: 40, misses: 1}]}; }   // a tap that missed: no tap at all is no answer (R67)
  page.click(how === 'skipped' ? 'touchSkip' : 'touchTry');
  if (how === 'failed') { await page.clock.advance(800); page.click('touchSkip'); }
  const cards = [];
  for (let spent = 0; spent < 60; spent++) { await page.clock.advance(250); cards.push({at: spent * 250, step: page.$('side').dataset.view, body: page.cardSeen().body, words: page.cardSeen().bodyWords}); }
  if (page.$('side').dataset.view === 'check') { await confirmOnGlass(page); await page.clock.advance(1000); }
  return Object.assign(cards, {kept: page.cardSeen().body});
}
const shownFor = (cards, words) => cards.filter(card => card.body.includes(words)).length * 250;

module.exports = async function saidScenarios({check, scenario}) {
  await scenario('touch skipped or failed is still said on the cards that follow the test, in both languages (WEB-116)', async function unproven() {
    for (const language of ['en', 'de']) {
      for (const how of ['skipped', 'failed']) {
        const cards = await cardsAfter(how, {language}), words = WORDS[language][how], steps = [...new Set(cards.filter(card => card.body.includes(words)).map(card => card.step))];
        check(shownFor(cards, words) >= 5000 && !cards.some(card => card.body.includes(WORDS[language].passed)), language + ' ' + how + ': on screen for ' + shownFor(cards, words) + ' ms, in the steps ' + steps.join() + ': ' + cards[0].body);
        check(cards.some(card => card.step === 'check') && !cards.kept.includes(words), language + ' ' + how + ': and gone once the glass is confirmed: ' + cards.kept);
        check(cards.filter(card => card.step === 'check').every(card => card.body.includes(words)), language + ' ' + how + ': and beside the question of the glass');
      }
    }
    const second = await cardsAfter('skipped', {rom: {flashId: 0xffffff, macUnreadable: true}});   // no address, and the panel follows in a second write
    check(shownFor(second, WORDS.en.skipped) >= 5000, 'a board without an address, written twice: ' + shownFor(second, WORDS.en.skipped) + ' ms: ' + second[second.length - 1].body);
    const lost = await cardsAfter('skipped', {mutate: LOST});
    check(shownFor(lost, WORDS.en.skipped) === 0, 'mutation: a page that leaves the sentence to the test\'s own card shows it for ' + shownFor(lost, WORDS.en.skipped) + ' ms');
  });
  await scenario('a slow start of the write after the test says only what to do: how the test ended gives way to the help (WEB-108)', async function slowStart() {
    const HELP = {en: 'hold BOOT', de: 'BOOT gedrückt halten'}, ALWAYS = [[" && !(id === 'outcomeSaid' && stop)", '']];
    const helped = async (language, mutate) => (await cardsAfter('skipped', {language, mutate, rom: {flashId: 0xffffff, macUnreadable: true, connects: 1}})).filter(card => card.body.includes(HELP[language]));
    for (const language of ['en', 'de']) {
      const cards = await helped(language), over = cards.filter(card => card.words > 35 || card.body.includes(WORDS[language].skipped));
      check(cards.length > 4 && !over.length, language + ': ' + cards.length + ' cards with the help, at most 35 words: ' + JSON.stringify(over[0] || cards[0]));
    }
    const both = await helped('en', ALWAYS);
    check(both.some(card => card.words > 35), 'mutation: with both on the card it has ' + (both[0] || {}).words + ' words');
  });
  await scenario('a panel that went back to the probe is said while the page starts it once more, beside what the test left open (WEB-116)', async function rolledBack() {
    for (const [language, back] of [['en', 'The board went back to the probe instead of staying in the panel software. Trying again.'], ['de', 'Das Board ist zur Probe zurückgekehrt statt in der Panel-Software zu bleiben. Ein weiterer Versuch.']]) {
      const cards = await cardsAfter('skipped', {language, rollback: true});
      check(shownFor(cards, back) >= 1000 && cards.some(card => card.body.includes(WORDS[language].skipped + ' ' + back)), language + ': on screen for ' + shownFor(cards, back) + ' ms');
    }
  });
  await scenario('a pass is said while the panel starts and is gone when the glass asks (WEB-116)', async function proved() {
    const cards = await cardsAfter('passed');
    check(cards[0].body.includes(WORDS.en.passed) && !cards.some(card => card.step === 'check' && card.body.includes(WORDS.en.passed)), 'at first and not on the last card: ' + cards[0].body + ' | ' + cards[cards.length - 1].body);
  });
};
