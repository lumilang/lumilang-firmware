#!/usr/bin/env node
// @req WEB-113
// A write needs its tab in front and the screen on: the page says so before the press and while it writes, and holds the browser's
// screen wake lock for exactly that long (tools/test_page.js runs this).

'use strict';
const {detectPage} = require('./pageharness');

const BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, 'panel-ota-esp32s3.bin'];
const BOARD = 'esp32-4848s040c';
const WORDS = {
  en: {before: 'Keep this tab in front.', writing: 'Do not unplug the board. Keep this tab in front.'},
  de: {before: 'Lass diesen Tab im Vordergrund.', writing: 'Zieh das Board nicht ab. Lass diesen Tab im Vordergrund.'},
};

// The browser's lock: `held` counts what the page holds; leaving the tab drops them, as a browser does.
function wakeLock(refuse, granted) {
  const locks = [], browser = {asked: [], held: () => locks.filter(lock => !lock.released).length};
  const drop = lock => { if (lock.released) return; lock.released = true; for (const listener of lock.listeners) listener(); };
  browser.request = async kind => {
    browser.asked.push(kind);
    if (refuse) throw Object.assign(new Error('The document is not allowed to hold a lock.'), {name: 'NotAllowedError'});
    if (granted) await granted;
    const lock = {released: false, listeners: [], addEventListener: (name, listener) => lock.listeners.push(listener), release: async () => drop(lock)};
    locks.push(lock);
    return lock;
  };
  browser.leaves = () => locks.forEach(drop);
  return browser;
}

// A board written part by part; `during` runs as each part goes out.
async function writes({language = 'en', lock, mutate, during = () => {}, fails = false} = {}) {
  let page = null;
  page = await detectPage({lang: language, mutate, wakeLock: lock, builds: BUILDS, probe: {mode: 'silent'}, rom: {chip: 'ESP32-S3', flashId: 0x1840ef,
    script: files => files.map((file, index) => ({wait: 500, index, written: 1024, total: 2048, look: () => {
      during(page);
      if (fails && index === 1) throw new Error('Timed out waiting for packet header');
    }}))}});
  page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === BOARD).click();
  await page.clock.advance(100);
  const before = page.cardSeen().body;
  await page.install('panel', {chip: 'ESP32-S3'});
  await page.clock.advance(30000);
  return {page, before};
}

module.exports = async function awakeScenarios({check, scenario}) {
  await scenario('the page asks to keep its tab in front before the press and while it writes, in both languages (WEB-113)', async function said() {
    for (const language of ['en', 'de']) {
      const notes = [];
      const {before} = await writes({language, during: page => notes.push(page.$('unplug').hidden ? '' : page.$('unplug').textContent)});
      check(before.includes(WORDS[language].before), language + ': the card says it before the press: ' + before);
      check(notes.length > 0 && notes.every(note => note === WORDS[language].writing), language + ': and during the write: ' + notes[0]);
    }
  });
  await scenario('the screen lock is held during the write, taken again when the tab is back, and gone after it, failed or not (WEB-113)', async function held() {
    for (const fails of [false, true]) {
      const lock = wakeLock(), seen = [];
      const {page} = await writes({lock, fails, during: () => seen.push(lock.held())});
      check(seen.length > 0 && seen.every(count => count === 1) && lock.asked.every(kind => kind === 'screen'), 'one lock while it writes' + (fails ? ', a write that fails' : '') + ': ' + seen.join());
      check(lock.held() === 0 && page.writes.length > 0, 'and none afterwards: ' + lock.held());
    }
    const lock = wakeLock(), counts = [];
    let left = false;
    await writes({lock, during: page => {
      if (left) return;
      left = true;
      lock.leaves(); page.tab('hidden'); counts.push(lock.held());
      page.tab('visible'); counts.push(lock.asked.length);
    }});
    check(counts[0] === 0 && counts[1] >= 2 && lock.held() === 0, 'dropped with the tab, asked for again when it is back: ' + counts.join());
    const forgetful = wakeLock();
    await writes({lock: forgetful, mutate: [["keepAwake(kind === 'preparing' || kind === 'writing');", "if (kind) keepAwake(true);"]]});
    check(forgetful.held() === 1, 'mutation: a page that never lets go keeps the lock, so the check above can fail');
  });
  await scenario('a lock the browser grants only after the write has ended is let go at once (WEB-113)', async function late() {
    const run = async mutate => {
      let grant = null;
      const lock = wakeLock(false, new Promise(resolve => { grant = resolve; })), {page} = await writes({lock, mutate});
      grant();
      await page.clock.advance(1000);
      return {held: lock.held(), asked: lock.asked.length};
    };
    const after = await run();
    check(after.asked === 1 && after.held === 0, 'asked once, held by nobody: ' + JSON.stringify(after));
    check((await run([['      if (!awake.wanted) keepAwake(false);\n', '']])).held === 1, 'mutation: a page that keeps a late lock is caught');
  });
  await scenario('a browser that refuses the lock, or has none, writes the board all the same (WEB-113)', async function without() {
    const lock = wakeLock(true), refused = await writes({lock}), absent = await writes();
    check(refused.page.writes.length > 0 && absent.page.writes.length > 0, 'both boards are written: ' + refused.page.writes.length + ' ' + absent.page.writes.length);
    check(/may let the screen sleep during the write: NotAllowedError/.test(refused.page.$('flashLog').textContent), 'and the Details name the refusal');
  });
};
