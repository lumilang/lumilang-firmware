// @req WEB-34
// The candidate card and its Not this button are on screen within 100 ms of the candidates answer, whatever the probe is doing; the probe's
// device time (real timers in the fake probe) runs beside it, and Not this stops a running step cleanly (tools/test_page.js runs this).

'use strict';
const {fpSession, probeSteps} = require('./pageharness');   // namecheck: ok the harness's own export
const {BOARD, STRONG, SIGNED, inBox, asked} = require('./test_page_fp');

const SHOWN_WITHIN_MS = 100;
const PAIRS = [[4, 5], [8, 18], [18, 17], [1, 2], [38, 39], [15, 16], [41, 42], [9, 10], [47, 48]];
const SCAN_NINE = {kind: 'scan', commands: PAIRS.map(([sda, scl]) => 'i2cscan ' + sda + ' ' + scl), why: 'the pairs boards on this chip use'};
const scanned = page => page.sim.sent.filter(line => line.startsWith('i2cscan ')).length;
const sentLines = page => asked(page).flatMap(body => body.probe || []);
const attempts = page => asked(page).flatMap(body => body.attempts || []);
const pause = milliseconds => new Promise(resolve => setTimeout(resolve, milliseconds));

// A probe whose i2cscan record arrives after `latency` real milliseconds; every other verb answers at once.
function slowProbe(latency, timers) {
  const others = probeSteps();
  return (text, probe) => {
    const words = text.split(' ');
    if (words[0] !== 'i2cscan') return others(text, probe);
    timers.push(setTimeout(() => probe.say({t: 'i2cscan', sda: +words[1], scl: +words[2], outcome: 'ok', confirmed: {}, acked_only: []}), latency));
    return true;
  };
}
// The page at the first candidates answer; `answeredAt` is when the service returned it (real time).
async function openPage({latency, steps, language, mutate, timers}) {
  const clock = {answeredAt: 0}, base = fpSession.service({candidates: [STRONG], steps});
  const service = async (url, init) => {
    const reply = await base(url, init);
    if (url.endsWith('/candidates') && !clock.answeredAt) clock.answeredAt = performance.now();
    return reply;
  };
  const page = await fpSession({fp: BOARD, identify: true, agree: false, steps: slowProbe(latency, timers), svc: service, page: {lang: language, mutate}});
  return {page, clock};
}
async function waitFor(page, ready, limit) {
  const start = performance.now();
  while (!ready() && performance.now() - start < limit) { await pause(5); await page.clock.advance(1); }
  return performance.now();
}
const CANCEL_MUTATION = [['loop.step = null; attempt(\'cancelled\'', 'attempt(\'cancelled\'']];
const BUTTON_MUTATION = [['board ? {secondary: button(\'fpNo\'', 'false ? {secondary: button(\'fpNo\'']];

// What Not this does during a running scan: the problems found, empty when it stopped cleanly.
async function declineScan(mutate) {
  const timers = [], problems = [];
  const {page} = await openPage({latency: 40, steps: [SCAN_NINE], mutate, timers});
  await waitFor(page, () => scanned(page) >= 2, 1000);
  if (!inBox(page, 'fpNo')) { timers.forEach(clearTimeout); return ['no Not this button during the scan']; }
  page.click('fpNo');
  await pause(500);
  await page.clock.advance(1);
  timers.forEach(clearTimeout);
  if (scanned(page) > 3) problems.push('the scan went on after Not this: ' + scanned(page) + ' commands');
  if (sentLines(page).some(line => line.t === 'sent' && line.kind === 'scan')) problems.push('a cancelled scan was posted as sent');
  if (!attempts(page).some(attempt => attempt.verdict === 'cancelled' && attempt.reason === 'user')) problems.push('the candidate was not posted as cancelled by the user');
  return problems;
}
async function shownDelay(mutate, latency) {
  const timers = [], {page, clock} = await openPage({latency, steps: [SCAN_NINE], mutate, timers});
  const shownAt = await waitFor(page, () => inBox(page, 'fpNo'), 3000);
  const result = {delay: shownAt - clock.answeredAt, running: scanned(page), stop: page.$('cardBack').textContent === '‹ Stop', use: inBox(page, 'fpUse')};
  const usedAt = await waitFor(page, () => inBox(page, 'fpUse'), 4000);
  timers.forEach(clearTimeout);
  return Object.assign(result, {useAfter: usedAt - clock.answeredAt, posted: sentLines(page).filter(line => line.t === 'i2cscan').length, usable: inBox(page, 'fpUse')});
}

module.exports = async function buttonsNowScenarios({check, scenario}) {
  await scenario('the candidate and its Not this button are drawn within 100 ms of the answer while 9 scans run at 200 ms each; the install button waits for the passed probe (WEB-34, DEC-130)', async function shownAtOnce() {
    const result = await shownDelay(undefined, 200);
    check(result.delay <= SHOWN_WITHIN_MS && result.running < 9 && result.stop && !result.use, 'Not this after ' + Math.round(result.delay) + ' ms, ' + result.running + ' of 9 scans sent, Stop shown, no install yet');
    check(result.usable && result.posted === 9 && result.useAfter > 1500, 'the scan still ran in full, all 9 records posted, the install button after ' + Math.round(result.useAfter) + ' ms');
  });

  await scenario('mutation: without the card beside the step the buttons wait for the scan (the check can fail)', async function shownMutated() {
    const result = await shownDelay(BUTTON_MUTATION, 60);
    check(result.delay > SHOWN_WITHIN_MS, 'the mutated page shows Not this only after ' + Math.round(result.delay) + ' ms');
  });

  await scenario('Not this during a running scan stops it, posts no sent line and posts the candidate as cancelled; a mutated stop fails the check', async function declineDuringScan() {
    const problems = await declineScan();
    check(problems.length === 0, 'stopped cleanly: ' + problems.join('; '));
    const mutated = await declineScan(CANCEL_MUTATION);
    check(mutated.length > 0, 'the mutated stop is found: ' + mutated.join('; '));
  });

  await scenario('a step that drives pins waits for the consent, then runs, and Stop ends it', async function consentGated() {
    const timers = [], {page} = await openPage({latency: 40, steps: [SIGNED('dlc35010r', '7,8')], timers});
    const driving = () => page.sim.sent.filter(line => /^(lamp|draw|step|touchrst|expander|rail|xpt2046) /.test(line));
    check(inBox(page, 'fpTry') && driving().length === 0, 'the consent card stands and nothing is driven: ' + driving().join(' | '));
    page.click('fpTry');
    await page.clock.advance(300);
    check(driving().length > 0 && inBox(page, 'fpAnswer0') && page.$('cardBack').textContent === '‹ Stop', 'after the consent the step runs and its question card stands: ' + driving().join(' | '));
    page.click('cardBack');
    await page.clock.advance(300);
    timers.forEach(clearTimeout);
    check(page.$('cards').dataset.card === 'select' && !sentLines(page).some(line => line.t === 'sent' && line.kind === 'lamp'), 'Stop ended it: board selection, no sent line');
  });

  await scenario('the running card says the probe is measuring, with its own button, in English and German', async function words() {
    for (const [language, hint, button] of [['en-US', 'The probe is measuring; nothing is installed', 'Not this one'], ['de-DE', 'Die Probe misst; vor dem Bestehen', 'Nicht diese']]) {
      const timers = [], {page} = await openPage({latency: 100, steps: [SCAN_NINE], language, timers});
      const text = page.stepText();
      timers.forEach(clearTimeout);
      check(text.includes(hint) && text.includes(button), language + ': ' + text.replace(/\s+/g, ' ').slice(0, 200));
    }
  });
};
