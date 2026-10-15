// @req WEB-35
// While the board is written, one busy state disables every control that starts another serial action, with the reason under the
// primary buttons; the entry points refuse in code; earlier cards are gone; an unplug says the write was interrupted; the state
// clears when the write ends or fails, in English and German (tools/test_page.js runs this).

'use strict';
const {detectPage, loadSettled} = require('./pageharness');

const FIRST = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const CONTROLS = ['updateGo', 'installGo', 'detectOpen', 'fpIdentify', 'fpRun', 'fpPicker', 'fpImpGo', 'fpImpUse', 'cardDetect', 'portAgain',
  'portEmpty', 'wrongDetect', 'declinedAgain', 'bootDone', 'noBoot', 'writeAgain', 'justConnect', 'resetBoard', 'rerunRun'];
const PRESSED = ['installGo', 'updateGo', 'fpIdentify', 'detectOpen', 'justConnect', 'resetBoard', 'rerunRun'];
const WORDS = {
  en: {reason: 'Wait until the write has finished.', unplug: 'Do not unplug the board.', interrupted: /the write was interrupted/},
  de: {reason: 'Warte, bis das Schreiben fertig ist.', unplug: 'Zieh das Board nicht ab.', interrupted: /deshalb wurde das Schreiben unterbrochen/},
};
const text = html => html.replace(new RegExp('<[^>]*>', 'g'), ' ').replace(new RegExp('\\s+', 'g'), ' ').trim();
const mixed = page => CONTROLS.filter(id => !(page.$(id).disabled === true && page.$(id).getAttribute('aria-disabled') === 'true'));
const freed = page => CONTROLS.filter(id => page.$(id).disabled !== false || page.$(id).getAttribute('aria-disabled') !== 'false');
const counts = page => JSON.stringify([page.chooser.calls, page.writes.length, page.writes.stray.length]);

// A write that stays under way for two virtual seconds; `during` runs in the middle of it and once more at the end of it.
const slowWrite = (during, finish) => () => [{wait: 1000, index: 0, written: 10, total: 100, look: during}, {wait: 1000, look: finish}];

module.exports = async function busyScenarios({check, scenario, PARTS}) {
  for (const language of ['en', 'de']) {
    await scenario('while a write runs every control that starts a serial action is disabled with its reason and does nothing (WEB-35, ' + language + ')', async function writing() {
      const words = WORDS[language], seen = {};
      let page = null;
      const during = () => {
        Object.assign(seen, {mixed: mixed(page), banner: text(page.$('banner').innerHTML), said: [page.$('flashSaid').hidden, page.$('installSaid').hidden],
          reasons: ['updateWhy', 'installWhy', 'identifyWhy'].map(id => page.$(id).hidden ? '' : page.$(id).textContent), unplug: page.$('unplug').hidden ? '' : page.$('unplug').textContent,
          before: counts(page)});
        for (const id of PRESSED) page.$(id).click();
      };
      const finish = () => { seen.after = counts(page); seen.banner2 = text(page.$('banner').innerHTML); };
      page = await detectPage({probe: {mode: 'boot-report'}, lang: language, builds: FIRST, env: {debug: true},
        rom: {chip: 'ESP32-S3', flashId: 0x1740ef, script: slowWrite(during, finish)}});
      page.$('flashSaid').hidden = page.$('installSaid').hidden = false;
      await page.install('probe', {chip: 'ESP32-S3'});
      await page.clock.advance(30000);
      check(seen.mixed && seen.mixed.length === 0, 'every control is disabled with aria-disabled: ' + JSON.stringify(seen.mixed));
      check(seen.reasons.every(line => line === words.reason), 'the reason sits under each primary button: ' + JSON.stringify(seen.reasons));
      check(seen.unplug === words.unplug, 'the warning is on the progress line: ' + seen.unplug);
      check(seen.banner === '' && seen.said[0] && seen.said[1], 'no earlier card or earlier result is left: ' + seen.banner);
      check(seen.after === seen.before && seen.banner2 === '', 'pressing every entry point started nothing, asked for no port and drew no card: ' + seen.before + ' ' + seen.after);
      check(page.writes.length === 1, 'one write only: ' + page.writes.length);
      check(freed(page).length === 0 && page.$('unplug').hidden && page.$('installWhy').hidden, 'the write ending clears the state: ' + JSON.stringify(freed(page)));
    });
  }

  await scenario('a board card install is guarded the same way, and an unplug during the write says it was interrupted without starting anything', async function install() {
    const seen = {};
    let page = null;
    const during = () => {
      page.port.unplug();
      page.fireSerial('disconnect', page.port);
      page.fireSerial('connect', page.port);
      page.$('installGo').click();
      page.$('updateGo').click();
    };
    page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {chip: 'ESP32-S3', flashId: 0x1740ef, script: slowWrite(during, () => { seen.progress = page.progress(); seen.calls = counts(page); })}});
    page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'esp32-4848s040c').click();
    await page.install('new', {chip: 'ESP32-S3'});
    await page.clock.advance(30000);
    check(/the write was interrupted/.test(seen.progress || ''), 'the progress line says so: ' + seen.progress);
    check(seen.calls === JSON.stringify([0, 1, 0]) || seen.calls === JSON.stringify([1, 1, 0]), 'no second write, no second chooser: ' + seen.calls);
    check(page.writes.length === 1 && freed(page).length === 0, 'and the state clears afterwards: ' + page.writes.length + ' ' + JSON.stringify(freed(page)));
  });

  await scenario('a write that fails clears the busy state and offers to try again', async function failing() {
    const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {chip: 'ESP32-S3', flashId: 0x1740ef, failAt: 0}});
    page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'esp32-4848s040c').click();
    await page.install('new', {chip: 'ESP32-S3'});
    await page.clock.advance(30000);
    check(/Writing stopped/.test(text(page.$('banner').innerHTML)) && page.$('writeAgain'), 'the failure card: ' + text(page.$('banner').innerHTML));
    check(freed(page).length === 0 && page.$('unplug').hidden, 'every control is back: ' + JSON.stringify(freed(page)));
  });

  await scenario('the BOOT card of a failed try is gone once the retry writes', async function bootCard() {
    const seen = {};
    let page = null;
    page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {chip: 'ESP32-S3', flashId: 0x1740ef, unreachable: true}});
    page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'esp32-4848s040c').click();
    await page.install('new', {chip: 'ESP32-S3'});
    await page.clock.advance(5000);
    check(/Hold BOOT/.test(text(page.$('banner').innerHTML)), 'the BOOT card asks: ' + text(page.$('banner').innerHTML));
    Object.assign(page.rom, {unreachable: false, script: slowWrite(() => { seen.banner = text(page.$('banner').innerHTML); }, () => {})});
    page.$('bootDone').click();
    await page.clock.advance(30000);
    check(seen.banner === '', 'nothing but the progress line shows mid-write: ' + seen.banner);
  });
};
