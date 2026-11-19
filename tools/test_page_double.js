// @req WEB-35
// @req WEB-82
// A second press while an action takes the port does nothing: Start detection, Install and Update refuse it in the same tick and after each
// microtask turn, the port opens and the chooser asks once, and the controls are disabled and aria-busy from the first press. A step the board
// never answers is bounded, named and stoppable, releases the port, and ends on a message that says what to try; the flash stage keeps a log
// with no board address and no secret. Every check is shown to fail on a page with its guard removed (tools/test_page.js runs this).

'use strict';
const {loadPage, loadSettled, openDetect, FakePort, fpSession, HELLO, API} = require('./pageharness');   // namecheck: ok the harness's own export
const {BOARD} = require('./test_page_fp');

const LIBRARY = require('path').join(__dirname, 'testdata', 'bfp-library.json');
const LEGACY = [{name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const FIRST = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const turn = () => new Promise(resolve => setImmediate(resolve));
const text = html => html.replace(new RegExp('<[^>]*>', 'g'), ' ').replace(new RegExp('\\s+', 'g'), ' ').trim();
const GUARD = [['if (acting) return null;', 'if (false) return null;'], ['busyNow(env) || identify()', 'identify()']];   // the shared guard, and the button's own check
const drawn = (page, id) => page.$('slotPrimary').innerHTML.includes('id="' + id + '"');

// Port opens counted, each taking `delay` virtual milliseconds as a real chip's reset does.
const realOpen = FakePort.prototype.open;
function countOpens(page, delay) {
  const seen = {opens: 0, refused: []};
  FakePort.prototype.open = async function open() {
    seen.opens++;
    if (delay) await new Promise(resolve => page.clock.setTimeout(resolve, delay));
    try { return await realOpen.call(this); } catch (error) { seen.refused.push(error.message); throw error; }
  };
  return seen;
}
const wait = async (page, gap) => { if (gap === 'turn') await turn(); else if (gap > 0) await page.clock.advance(gap); };

// Start detection pressed twice, the second after `gap`; what the second press changed.
async function startTwice(gap, mutate) {
  const page = loadPage({probe: {mode: 'boot-report', fp: BOARD, hello: HELLO}, mutate, env: {BFP_LIBRARY: LIBRARY, DF_SETUP_API: API}, service: fpSession.service()});
  const seen = countOpens(page, 40);
  try {
    await page.ready; await turn(); await page.clock.advance(60);
    await openDetect(page);
    page.$('fpIdentify').click();
    const first = page.$('fpIdentify');
    const locked = first.disabled === true && first.getAttribute('aria-busy') === 'true';
    await wait(page, gap);
    if (drawn(page, 'fpIdentify')) page.$('fpIdentify').click();
    await page.clock.advance(20000);
    return Object.assign(seen, {locked, chooser: page.chooser.calls, banner: text(page.$('banner').innerHTML), sent: page.sim.sent.filter(line => line === 'hello').length});
  } finally { FakePort.prototype.open = realOpen; }
}
const problemsOf = run => [run.chooser !== 1 && 'chooser ' + run.chooser, run.opens !== 1 && 'opens ' + run.opens, run.refused.length && 'refused ' + run.refused,
  run.banner !== '' && 'a card: ' + run.banner, run.sent !== 2 && 'hello x' + run.sent, !run.locked && 'not disabled and busy in the first tick'].filter(Boolean);

// Install or Update pressed twice on a chosen board.
async function installTwice(id, gap, mutate) {
  const page = await loadSettled({probe: {mode: 'silent'}, builds: LEGACY, mutate, rom: {chip: 'ESP32-S3', flashId: 0x1840ef}, seedStore: {'LumiLang:flash-baud:1a86:7523': 115200}});
  page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'esp32-4848s040c').click();
  await page.clock.advance(5);
  page.$(id).click();
  const locked = page.$(id).disabled === true && page.$(id).getAttribute('aria-busy') === 'true';
  await wait(page, gap);
  page.$(id).click();
  await page.clock.advance(15000);
  return [page.chooser.calls !== 1 && 'chooser ' + page.chooser.calls, page.writes.length !== 1 && 'writes ' + page.writes.length, !locked && 'not disabled and busy in the first tick'].filter(Boolean);
}

// A loader that never answers `step`: the page after `seconds` (and a Stop press first when `stop`).
async function stuck(step, {stop, seconds = 0, language = 'en', mutate} = {}) {
  const page = await loadSettled({lang: language, probe: {mode: 'silent'}, builds: LEGACY, mutate, rom: {chip: 'ESP32-S3', flashId: 0x1840ef, hang: step}, seedStore: step === 'baud' ? {} : {'LumiLang:flash-baud:1a86:7523': 115200}});
  page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'esp32-4848s040c').click();
  page.$('installGo').click();
  await page.clock.advance(step === 'connect' ? 1000 : 3000);
  const waiting = {stop: !page.$('progStop').hidden, label: page.$('progStop').textContent, help: page.$('progHelp').textContent, left: page.$('progLeft').hidden ? '' : page.$('progLeft').textContent,
    where: page.progress()};
  if (stop) page.$('progStop').click();
  await page.clock.advance(seconds * 1000);
  const freed = ['installGo', 'updateGo', 'detectOpen'].filter(id => page.$(id).disabled !== false);
  return {page, waiting, freed, banner: text(page.$('banner').innerHTML), released: page.port.disconnects || [], hiddenAfter: page.$('progStop').hidden && page.$('progHelp').hidden};
}

// A normal install whose loader prints a MAC and a secret: what the Details log holds.
async function logOf(mutate) {
  const password = 'hunter2-wifi';
  const page = await loadSettled({probe: {mode: 'silent'}, builds: LEGACY, mutate, rom: {chip: 'ESP32-S3', flashId: 0x1840ef, say: ['Chip is ESP32-S3', 'MAC: 7c:df:a1:00:48:48', 'joined with ' + password]},
    seedStore: {'LumiLang:flash-baud:1a86:7523': 115200}});
  page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'esp32-4848s040c').click();
  page.$('wifiSsid') && (page.$('wifiSsid').value = 'Home');
  if (page.$('wifiPass')) page.$('wifiPass').value = password;
  const hiddenBefore = page.$('flashDetails').hidden;
  await page.install('new', {chip: 'ESP32-S3'});
  await page.clock.advance(20000);
  page.$('flashLogCopy').click();
  await turn();
  return {hiddenBefore, hiddenAfter: page.$('flashDetails').hidden, open: page.$('flashDetails').open, log: page.$('flashLog').textContent, copied: page.copied(), head: page.$('flashDetailsHead').textContent};
}

module.exports = async function doubleScenarios({check, scenario}) {
  await scenario('Start detection pressed twice (same tick, after a turn, while the port opens) asks the chooser once, opens the port once, draws no stray card and is disabled and busy from the first press', async function startDoubled() {
    for (const gap of [-1, 'turn', 20, 60]) {
      const problems = problemsOf(await startTwice(gap));
      check(problems.length === 0, 'second press after ' + gap + ': ' + problems.join('; '));
    }
    const mutated = problemsOf(await startTwice(-1, GUARD));
    check(mutated.length > 0, 'without the guard the second press is found: ' + mutated.join('; '));
  });

  await scenario('Install and Update pressed twice ask the chooser once, write once and are disabled and busy from the first press', async function installDoubled() {
    for (const id of ['installGo', 'updateGo']) for (const gap of [-1, 'turn', 20]) {
      const problems = await installTwice(id, gap);
      check(problems.length === 0, id + ' second press after ' + gap + ': ' + problems.join('; '));
    }
    const mutated = await installTwice('installGo', -1, GUARD);
    check(mutated.length > 0, 'without the guard the second Install is found: ' + mutated.join('; '));
  });

  await scenario('a loader that never answers is named, counted down and stoppable; Stop lets the port go and ends on a defined step with nothing written', async function stopped() {
    const run = await stuck('connect', {stop: true, seconds: 1});
    check(run.waiting.stop && run.waiting.label === 'Stop' && /hold BOOT/.test(run.waiting.help) && /plug the USB cable in again/.test(run.waiting.help), 'the wait offers Stop and the manual download mode: ' + JSON.stringify(run.waiting));
    check(/ROM loader/.test(run.waiting.where) && /\d+ s/.test(run.waiting.left), 'it names the wait and shows what is left: ' + run.waiting.where + ' / ' + run.waiting.left);
    check(run.banner === 'Stopped. Nothing was written to the board.' && run.page.writes.length === 0 && run.hiddenAfter, 'Stop ends on one notice, nothing written: ' + run.banner);
    check(run.released.length >= 1 && run.freed.length === 0, 'the port was released and every control is back: ' + JSON.stringify([run.released, run.freed]));
    const german = await stuck('connect', {stop: true, seconds: 1, language: 'de'});
    check(german.waiting.label === 'Abbrechen' && /BOOT gedrückt/.test(german.waiting.help) && /^Abgebrochen\./.test(german.banner), 'in German: ' + german.waiting.label + ' / ' + german.banner);
  });

  await scenario('a step that outlasts its bound ends on a message chosen by the step, releases the port and offers one retry', async function timedOut() {
    const expected = {connect: /did not answer within 30 seconds.*Hold BOOT.*another cable or port.*close every program/, flash: /did not report its flash within 15 seconds/};
    for (const step of ['connect', 'flash']) {
      const run = await stuck(step, {seconds: 31});
      check(expected[step].test(run.banner) && run.page.$('writeAgain') && run.released.length >= 1 && run.freed.length === 0 && run.page.writes.length === 0,
            step + ': ' + run.banner + ' ' + JSON.stringify([!!run.page.$('writeAgain'), run.released, run.freed]));
    }
    const baud = await stuck('baud', {seconds: 60});
    check(baud.page.writes.length === 1 && /step baud/.test(baud.page.$('flashLog').textContent), 'a raised speed that hangs is retried slowly and the write goes on: ' + baud.page.writes.length + ' ' + baud.banner);
    const german = await stuck('connect', {seconds: 31, language: 'de'});
    check(/innerhalb von 30 Sekunden.*BOOT gedrückt|Halte BOOT gedrückt/.test(german.banner), 'in German: ' + german.banner);
    const mutated = await stuck('connect', {seconds: 31, mutate: [['flasher.wait(milliseconds).then(', 'new Promise(() => {}).then(']]});
    check(!expected.connect.test(mutated.banner), 'without the timer the page stays stuck: ' + mutated.banner);
  });

  await scenario('the flash stage keeps a collapsed Details report with times, port ids, steps and chip in its log, and no board address or secret; Copy details copies exactly it', async function details() {
    const run = await logOf();
    check(run.hiddenBefore && !run.hiddenAfter && !run.open && run.head === 'Details', 'collapsed, shown once the stage starts: ' + JSON.stringify([run.hiddenBefore, run.hiddenAfter, run.open, run.head]));
    check(/^ +\d\d:\d\d:\d\d\.\d{3} \[rom\] step connect · port 1a86:7523 · 115200 baud/m.test(run.log) && /step flash · chip ESP32-S3/.test(run.log) && /Chip is ESP32-S3/.test(run.log), 'times, port ids, steps and loader lines: ' + run.log);
    check(/MAC: redacted/.test(run.log) && !/7c:df:a1/.test(run.log) && !/hunter2/.test(run.log), 'no address and no secret: ' + run.log);
    check(run.copied.length === 1 && run.copied[0] === run.log, 'Copy details copies the report: ' + JSON.stringify(run.copied));
    const mutated = await logOf([['String(text).replace(MAC_ADDRESS_PATTERN, \'redacted\')', 'String(text)']]);
    check(/7c:df:a1/.test(mutated.log), 'without the redaction the address is found in the log');
  });
};
