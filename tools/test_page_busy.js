// @req WEB-35
// From the press of Install until the run ends, one busy state disables every control that starts another serial action, with the
// reason under the primary buttons; the entry points refuse in code; earlier cards are gone; an unplug says the write was interrupted
// (or that nothing was written); the question comes before any download, the state passes from preparing to writing with no gap, "Do not unplug the board."
// shows only once the write starts, and it clears when the run ends or its download fails, in English and German (tools/test_page.js runs this).

'use strict';
const {detectPage, loadSettled} = require('./pageharness');

const FIRST = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const CONTROLS = ['updateGo', 'installGo', 'detectOpen', 'fpIdentify', 'fpRun', 'fpPicker', 'fpImpGo', 'fpImpUse', 'cardDetect', 'portAgain',
  'portEmpty', 'wrongDetect', 'declinedAgain', 'bootDone', 'noBoot', 'writeAgain', 'justConnect', 'resetBoard', 'rerunRun'];
const PRESSED = ['installGo', 'updateGo', 'fpIdentify', 'detectOpen', 'justConnect', 'resetBoard', 'rerunRun'];
const WORDS = {
  en: {reason: 'Wait until the write has finished.', unplug: 'Do not unplug the board. Keep this tab in front.', testing: 'Do not unplug the board.', probing: 'Testing your board', interrupted: /the write was interrupted and the board may be only partly written/,
    prepare: ['Wait until the page has prepared the write.', 'Your board is not touched yet.'], nothingWritten: /unplugged before anything was written/,
    failed: /could not be downloaded \(HTTP 503\)/},
  de: {reason: 'Warte, bis das Schreiben fertig ist.', unplug: 'Zieh das Board nicht ab. Lass diesen Tab im Vordergrund.', testing: 'Zieh das Board nicht ab.', probing: 'Dein Board wird getestet', interrupted: /deshalb wurde das Schreiben unterbrochen und das Board ist vielleicht nur teilweise beschrieben/,
    prepare: ['Warte, bis die Seite das Schreiben vorbereitet hat.', 'Dein Board wird noch nicht verändert.'], nothingWritten: /abgezogen, bevor etwas geschrieben wurde/,
    failed: /konnte nicht geladen werden \(HTTP 503\)/},
};
const FIRST_PART = 'firmware/first-esp32s3/bootloader-8mb.bin';   // the part a run downloads first
const text = html => html.replace(new RegExp('<[^>]*>', 'g'), ' ').replace(new RegExp('\\s+', 'g'), ' ').trim();
// A control that is not drawn is neither disabled nor free; the list's own three are always there, so an empty answer is never a pass.
const ALWAYS = ['installGo', 'updateGo', 'detectOpen'];
const drawn = (page, id) => ALWAYS.includes(id) || page.shows(id);
// The handler itself, past the disabled button: the code refuses too, not the attribute alone. Detect my board only turns the card, so it is pressed as a person can.
const pressAll = page => { for (const id of PRESSED) if (drawn(page, id)) { if (id === 'detectOpen') page.click(id); else page.$(id).onclick(); } };
const mixed = page => CONTROLS.filter(id => drawn(page, id) && !(page.$(id).disabled === true && page.$(id).getAttribute('aria-disabled') === 'true'));
const freed = page => CONTROLS.filter(id => drawn(page, id) && (page.$(id).disabled !== false || page.$(id).getAttribute('aria-disabled') !== 'false'));
const counts = page => JSON.stringify([page.chooser.calls, page.writes.length, page.writes.stray.length]);

// The reason under each primary button; the Start detection card is drawn again with each state, which the harness cannot follow by id.
const reasons = page => ['updateWhy', 'installWhy'].map(id => page.$(id).hidden ? '' : page.$(id).textContent);
const note = page => page.$('unplug').hidden ? '' : page.$('unplug').textContent;
// What the busy state shows now, then every entry point pressed: it must change nothing.
const pressed = page => {
  const seen = {mixed: mixed(page), reasons: reasons(page), note: note(page), before: counts(page)};
  pressAll(page);
  return Object.assign(seen, {after: counts(page)});
};
// The values the page assigns to a control's `disabled`: a gap between two phases would show as a false before the end.
const assignments = element => {
  const log = [];
  let value = element.disabled;
  Object.defineProperty(element, 'disabled', {get: () => value, set: next => { log.push(next); value = next; }});
  return log;
};
// A slow download: the first part answers after `ms` virtual milliseconds, `during` runs just before it does.
const slowFirstPart = (page, ms, during, reply = () => null) => (name, count) => (name === FIRST_PART
  ? new Promise(resolve => page().clock.setTimeout(() => { during(count); resolve(reply(count)); }, ms)) : null);

// A write that stays under way for two virtual seconds; `during` runs in the middle of it and once more at the end of it.
const slowWrite = (during, finish) => () => [{wait: 1000, index: 0, written: 10, total: 100, look: during}, {wait: 1000, look: finish}];

module.exports = async function busyScenarios({check, scenario, PARTS}) {
  await downloadScenarios({check, scenario});
  for (const language of ['en', 'de']) {
    await scenario('while a write runs every control that starts a serial action is disabled with its reason and does nothing (WEB-35, ' + language + ')', async function writing() {
      const words = WORDS[language], seen = {};
      let page = null;
      const during = () => {
        Object.assign(seen, {mixed: mixed(page), banner: text(page.$('banner').innerHTML), said: [page.$('flashSaid').hidden, page.$('installSaid').hidden],
          reasons: reasons(page), unplug: note(page),
          before: counts(page)});
        pressAll(page);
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
      check(freed(page).length === 0 && page.$('progStatus').textContent === '' && page.$('cardHead').textContent === words.probing && page.$('installWhy').hidden, 'the write ending clears the state, and the probe it starts is followed: ' + JSON.stringify(freed(page)));
    });
  }

  await scenario('a board card install is guarded the same way, and an unplug during the write says it was interrupted without starting anything', async function install() {
    const seen = {};
    let page = null;
    const during = () => {
      page.port.unplug();
      page.fireSerial('disconnect', page.port);
      page.fireSerial('connect', page.port);
      pressAll(page);
    };
    page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {chip: 'ESP32-S3', flashId: 0x1740ef, script: slowWrite(during, () => { seen.progress = page.progress(); seen.calls = counts(page); })}});
    page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'esp32-4848s040c').click();
    await page.install('new', {chip: 'ESP32-S3'});
    await page.clock.advance(30000);
    check(WORDS.en.interrupted.test(seen.progress || ''), 'the progress line says so: ' + seen.progress);
    check(seen.calls === JSON.stringify([0, 1, 0]) || seen.calls === JSON.stringify([1, 1, 0]), 'no second write, no second chooser: ' + seen.calls);
    check(page.writes.length === 1 && freed(page).length === 0, 'and the state clears afterwards: ' + page.writes.length + ' ' + JSON.stringify(freed(page)));
  });

  await scenario('a write that fails clears the busy state and offers to try again', async function failing() {
    const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {chip: 'ESP32-S3', flashId: 0x1740ef, failAt: 0}});
    page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'esp32-4848s040c').click();
    await page.install('new', {chip: 'ESP32-S3'});
    await page.clock.advance(30000);
    check(/The write failed at the start/.test(text(page.$('banner').innerHTML)) && page.$('writeAgain'), 'the failure card: ' + text(page.$('banner').innerHTML));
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

async function downloadScenarios({check, scenario}) {
  for (const language of ['en', 'de']) {
    await scenario('during a slow download every entry point is a no-op and the hand-over to writing has no gap (WEB-35, ' + language + ')', async function downloading() {
      const words = WORDS[language], seen = {}, early = [];
      let page = null, disabled = null;
      const script = () => [{wait: 1000, index: 0, written: 10, total: 100, look: () => { seen.write = pressed(page); }}, {wait: 1000}];
      page = await detectPage({probe: {mode: 'boot-report'}, lang: language, builds: FIRST, env: {debug: true},
        rom: {chip: 'ESP32-S3', flashId: 0x1740ef, manualGate: true, script},
        partReply: slowFirstPart(() => page, 3000, () => { seen.download = pressed(page); })});
      disabled = assignments(page.$('installGo'));
      page.clock.setInterval(() => { if (page.writes.length === 0 && note(page) === words.unplug) early.push(page.clock.now); }, 50);
      await page.install('probe', {chip: 'ESP32-S3'});
      await page.clock.advance(30000);
      seen.confirm = pressed(page);
      check(page.parts.length === 0, 'the question comes before any download: ' + page.parts.length);
      page.$('flashUse').click();
      seen.handover = pressed(page);   // the click's answer has not run yet: this is the moment a gap would be
      await page.clock.advance(30000);
      check(seen.download && seen.download.mixed.length === 0, 'during the download every control is disabled: ' + JSON.stringify(seen.download));
      check(seen.download.reasons.every(line => line === words.prepare[0]) && seen.download.note === words.prepare[1], 'with the preparing reason and the untouched note: ' + JSON.stringify(seen.download));
      check(seen.download.after === seen.download.before && /,0,0\]$/.test(seen.download.before), 'pressing every entry point started and wrote nothing: ' + seen.download.before + ' ' + seen.download.after);
      check(seen.confirm.mixed.length === 0 && seen.confirm.reasons.every(line => line === '') && seen.confirm.note === '' && seen.confirm.after === seen.confirm.before,
        'at the question the controls stay disabled, with no working reason beside the owner\u2019s question: ' + JSON.stringify(seen.confirm));
      check(seen.handover.mixed.length === 0 && seen.handover.after === seen.handover.before, 'between the answer and the write nothing can start: ' + JSON.stringify(seen.handover));
      check(seen.write.mixed.length === 0 && seen.write.note === words.unplug && seen.write.reasons.every(line => line === words.reason) && seen.write.after === seen.write.before,
        'once the write runs the warning shows: ' + JSON.stringify(seen.write));
      check(early.length === 0, 'the warning never shows before the first write: ' + early);
      check(disabled.length >= 4 && disabled.slice(0, -1).every(value => value === true) && disabled[disabled.length - 1] === false, 'the button is disabled from the press to the end, once: ' + disabled);
      check(page.writes.length === 1 && freed(page).length === 0 && note(page) === words.testing, 'one write, and the state clears into the probe it starts: ' + page.writes.length + ' ' + JSON.stringify(freed(page)));
    });

    await scenario('a download that fails clears the busy state with its message, and an unplug before the write says nothing was written (WEB-35, ' + language + ')', async function downloadFails() {
      const words = WORDS[language], seen = {};
      let page = null;
      page = await detectPage({probe: {mode: 'boot-report'}, lang: language, builds: FIRST, env: {debug: true}, rom: {chip: 'ESP32-S3', flashId: 0x1740ef, manualGate: true},
        partReply: slowFirstPart(() => page, 700, count => {
          if (count !== 2) return;
          seen.retry = pressed(page);
          page.port.unplug();
          page.fireSerial('disconnect', page.port);
          seen.progress = page.progress();
        }, () => ({status: 503}))});
      await page.install('probe', {chip: 'ESP32-S3'});
      await page.clock.advance(5000);
      page.$('flashUse').click();
      await page.clock.advance(30000);
      check(seen.retry && seen.retry.mixed.length === 0 && seen.retry.note === words.prepare[1] && seen.retry.after === seen.retry.before, 'between two attempts the state holds: ' + JSON.stringify(seen.retry));
      check(words.nothingWritten.test(seen.progress || ''), 'an unplug before the write says nothing was written: ' + seen.progress);
      check(words.failed.test(text(page.$('banner').innerHTML)) && page.$('writeAgain'), 'the download message: ' + text(page.$('banner').innerHTML));
      check(freed(page).length === 0 && page.$('unplug').hidden && page.writes.length === 0 && page.writes.stray.length === 0, 'every control is back, nothing was written: ' + JSON.stringify(freed(page)));
    });
  }
}
