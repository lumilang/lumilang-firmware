#!/usr/bin/env node
// @req WEB-118
// A board the catalogue holds twice is picked under its own name and installs as its twin, and the page says so (tools/test_page.js runs this).

'use strict';
const {loadSettled, detectPage, fpSession, HELLO, BOARDS_FIXTURE} = require('./pageharness');
const {panelDoor} = require('./test_page_probefirst');
const {BOARD} = require('./test_page_fp');

const OTHER = 'esp32-4848s040c', TWIN = 'box_4848s040', TWIN_NAME = 'Box label 4848S040';
const target = BOARDS_FIXTURE.boards.find(board => board.id === OTHER);
const twinOf = id => Object.assign({}, target, {id: TWIN, name: TWIN_NAME, maker: 'Label', chip: 'ESP32-C3', w: 1, h: 1, inch: null, shape: null, touch: false, tier: 'experimental', status: 'unsupported',
  reason: {code: 'twin', text: 'Installs as ' + target.name + '.'}, installs_as: {id, name: target.name}});
const served = card => ({cards: BOARDS_FIXTURE.boards.concat(card), lines: BOARDS_FIXTURE.lines});
const WORDS = {en: {list: 'installs as ' + target.name, card: 'You chose “' + TWIN_NAME + '”. It installs as this board: same pins and display.'},
  de: {list: 'wird installiert als ' + target.name, card: 'Du hast „' + TWIN_NAME + '“ gewählt. Es wird als dieses Board installiert: gleiche Pins, gleiches Display.'}};
const PLAIN = [["    return other && pickable(other) ?", '    return false ?']];
const button = (page, list) => page.$(list).querySelectorAll('[data-pick]').find(one => one.dataset.pick === TWIN);

async function pickedTwin(language, mutate) {
  const page = await loadSettled({lang: language, mutate, boards: served(twinOf(OTHER))});
  page.$('pickFilter').value = 'label 4848';
  page.$('pickFilter').fire('input');
  const row = button(page, 'boardList');
  if (row) { row.click(); await page.clock.advance(100); }
  return {page, listed: row ? page.$('boardList').innerHTML.split('&quot;').join('"') : ''};
}

module.exports = async function twinScenarios({check, scenario}) {
  await scenario('a board listed twice is offered under its own name, says what it installs as, and installs that (WEB-118)', async function installs() {
    for (const language of ['en', 'de']) {
      const {page, listed} = await pickedTwin(language), card = page.cardSeen();
      check(listed.includes(TWIN_NAME) && listed.includes(WORDS[language].list), language + ': the list names both: ' + listed.slice(0, 300));
      check(page.$('cardSummary').textContent === WORDS[language].card && card.heading.includes(target.name) && !page.$('installGo').disabled && !page.$('installRow').hidden, language + ': so does the card: ' + card.heading + ' | ' + page.$('cardSummary').textContent);
      page.click('cardBack');
      button(page, 'boardList').click();
      check(page.$('cardSummary').textContent === WORDS[language].card, language + ': and again after Back');
      page.click('cardBack');
      page.$('pickFilter').value = '';
      page.$('pickFilter').fire('input');
      page.$('boardList').querySelectorAll('[data-pick]').find(one => one.dataset.pick === OTHER).click();
      check(!page.$('cardSummary').textContent, language + ': the other board picked by its own name says nothing of it');
      page.click('cardBack');
      button(page, 'boardList').click();
      await page.install('panel', {chip: target.chip});
      page.sim.say({t: 'panel', chip: target.chip, version: '0.1.0', cfg: 'none', id: 'x', panel: '0x0'});
      await page.clock.advance(3000);
      const asked = page.boardRequests.map(request => request.path || request.url || String(request)).filter(path => path.includes('/setup')), lines = page.sim.sent.filter(line => line.startsWith('setup '));
      check(asked.length > 0 && asked.every(path => path.includes(OTHER)) && lines.length > 0 && lines.every(line => line.includes('id=' + OTHER) && !line.includes(TWIN)), language + ': the other board\u2019s line: ' + asked.join() + ' ' + lines.join(' / ').slice(0, 200));
    }
  });
  await scenario('a link that names a twin opens the card of the board it installs as (WEB-118, WEB-38)', async function linked() {
    for (const language of ['en', 'de']) {
      const page = await loadSettled({lang: language, search: '?board=' + TWIN, boards: served(twinOf(OTHER))}), card = page.cardSeen();
      check(card.heading.includes(target.name) && page.$('cardSummary').textContent === WORDS[language].card && page.writes.length === 0, language + ': ' + card.heading + ' | ' + page.$('cardSummary').textContent);
    }
  });
  await scenario('a detection that names the twin passes and starts the board it installs as, with that board\u2019s line (WEB-118)', async function detected() {
    const found = async (id, mutate) => {
      const line = BOARDS_FIXTURE.lines[OTHER].setup.replace('id=' + OTHER, 'id=' + id);
      const page = await detectPage({mutate, builds: ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, 'panel-ota-esp32s3.bin'], rom: {chip: 'ESP32-S3', flashId: 0x1840ef}, boards: served(twinOf(OTHER)),
        probe: {mode: 'boot-report', fp: BOARD, hello: HELLO, helloSilent: true, steps: panelDoor({up: false, cfg: 'none', wifi: false})},
        service: fpSession.service({candidates: [{board: TWIN, line, why: 'x', source: 'verified'}]})});
      await page.install('probe');
      page.sim.helloSilent = false;
      await page.clock.advance(20000);
      page.click('fpUse');
      await page.clock.advance(20000);
      return {started: page.sim.sent.includes('boot panel'), sent: page.sim.sent.filter(word => word.startsWith('setup ') && word.includes(' id=')), said: page.$('banner').textContent};
    };
    for (const id of [OTHER, TWIN]) {
      const run = await found(id);
      check(run.started && run.sent.length > 0 && run.sent.every(line => line.includes(' id=' + OTHER + ' ')), 'its line named ' + id + ': ' + run.sent.map(line => line.slice(0, 60)).join() + ' ' + run.said);
    }
    check(!(await found(OTHER, [['    return other ? {board: other.id, line:', '    return false ? {board: other.id, line:']])).started, 'mutation: a pass kept under the twin\u2019s own id starts nothing');
  });
  await scenario('a twin of a board this page has no image for stays unsupported, with the reason (WEB-118)', async function without() {
    const page = await loadSettled({boards: served(twinOf('nowhere'))});
    check(!button(page, 'boardList') && !!button(page, 'pickUnsupported'), 'not offered');
    button(page, 'pickUnsupported').click();
    await page.clock.advance(100);
    check(page.$('installRow').hidden && page.cardSeen().body.includes('Installs as ' + target.name), page.cardSeen().body);
    const offered = async mutate => {   // the other board is listed, but cannot be installed either
      const cards = BOARDS_FIXTURE.boards.map(board => (board.id === OTHER ? Object.assign({}, board, {status: 'unsupported', reason: {code: 'driver', text: 'No driver.'}}) : board));
      return !!button(await loadSettled({mutate, boards: {cards: cards.concat(twinOf(OTHER)), lines: BOARDS_FIXTURE.lines}}), 'boardList');
    };
    check(!(await offered()) && await offered([['return other && pickable(other) ? Object.assign({}, other, {', "return other ? Object.assign({}, other, {status: 'ready', "]]), 'nor is the twin of a listed board that cannot be installed');
  });
  await scenario('without the lead a twin cannot be picked: the check fails on it (WEB-118)', async function planted() {
    check(!(await pickedTwin('en', PLAIN)).listed, 'the row is gone');
  });
};
