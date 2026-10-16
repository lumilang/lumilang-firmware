// @req WEB-61
// @req SRV-62
// @req HW-107
// The touch question, the touch step and the verdicts a confirmed setup rests on: the page asks in its own words, drives the probe's `touch` line
// after the person agreed, says what failed and offers retry, "no touch" or skip, carries the touch keys a passed test established, and never
// reports success for a screen without a kept verdict or a touch verdict.

'use strict';
const fs = require('fs');
const path = require('path');
const {fpSession, probeSteps, TOUCH_PASSED, confirmOnGlass, API, BOARDS_FIXTURE} = require('./pageharness');   // namecheck: ok the harness's own export
const {BOARD, STRONG, plain, inBox, asked} = require('./test_page_fp');

const askStep = () => ({kind: 'ask', id: 'ask.touch', question_key: 'step.ask.touch', options: ['yes', 'no'], answer: 'touch', why: 'LEAK-service-text'});
const MAP = 'lamp map id=dlc35010r ctrl=ST7789 bus=spi sig=14,13,12,15,2,-1,21';
const touchStep = (extra = {}) => Object.assign({kind: 'touch', commands: ['lamp map clear', MAP, 'touch spi cs=33'], board: 'dlc35010r', line: 'L-b', why: 'the line declares a touch part'}, extra);
const LANGUAGES = [['en-US', 'Does this board\'s screen respond to touch?', 'Touch the marks', 'Touch was not confirmed', 'Try again'],
                   ['de-DE', 'Reagiert der Bildschirm dieses Boards auf Berührung?', 'Berühre die Markierungen', 'Touch wurde nicht bestätigt', 'Noch einmal versuchen']];
const failed = hits => ({t: 'touch', bus: 'spi', outcome: 'failed', cause: null, cs: 33, hits: TOUCH_PASSED.hits.slice(0, hits)});
const untestable = cause => ({t: 'touch', bus: 'spi', outcome: 'untestable', cause, cs: -1, hits: []});
const posts = (page, tail) => page.requests.filter(request => request.method === 'POST' && request.url.endsWith(tail));
const rows = page => asked(page).flatMap(body => body.probe || []);
const touchPage = (steps, touch, options = {}) => fpSession(Object.assign({fp: BOARD, identify: true, agree: true, steps: probeSteps([], touch),
  svc: fpSession.service({candidates: [STRONG, STRONG, STRONG], steps})}, options));

module.exports = async function touchScenarios({check, scenario}) {
  await scenario('the touch question is the page\'s own words in both languages: yes, no and I don\'t know, nothing driven', async function question() {
    for (const [language, text] of LANGUAGES) {
      const page = await touchPage([askStep()], undefined, {agree: false, page: {lang: language}});
      check(inBox(page, 'fpAsk') && page.$('fpBox').innerHTML.includes('data-ask="ask.touch"') && plain(page).includes(text) && !page.$('fpBox').innerHTML.includes('LEAK'), language + ': ' + plain(page).join(' | '));
      check(inBox(page, 'fpAskYes') && inBox(page, 'fpAskNo') && inBox(page, 'fpAskSkip') && page.sim.sent.filter(line => /^(lamp|draw|touch) /.test(line)).length === 0, language + ': three ways, nothing driven');
    }
    for (const [button, answer] of [['fpAskYes', 'yes'], ['fpAskNo', 'no']]) {
      const page = await touchPage([askStep()], undefined, {agree: false});
      page.click(button);
      await page.clock.advance(16000);
      const body = posts(page, '/v1/identify/s1/answers');
      check(body.length === 1 && body[0].body === '{"answers":{"touch":"' + answer + '"},"asked":["touch"]}' && rows(page).some(row => row.t === 'asked' && row.id === 'ask.touch'), answer + ': posted with the asked line: ' + body.map(request => request.body));
    }
    const unknown = await touchPage([askStep()], undefined, {agree: false});
    unknown.click('fpAskSkip');
    await unknown.clock.advance(16000);
    check(posts(unknown, '/answers').length === 0 && rows(unknown).some(row => row.t === 'asked' && row.id === 'ask.touch'), 'I don\'t know: no answer posted, the asked line goes');
  });

  await scenario('the touch step waits for the person\'s yes, shows "Touch the marks" while the probe waits and posts the passed record', async function passes() {
    for (const [language, , head] of LANGUAGES) {
      const waiting = await touchPage([touchStep()], () => null, {agree: false, page: {lang: language}});
      check(inBox(waiting, 'fpConsent') && !waiting.sim.sent.some(line => line.startsWith('touch ')), language + ': the consent card first, nothing driven');
      waiting.click('fpTry');
      await waiting.clock.advance(100);
      check(waiting.sim.sent.includes('touch spi cs=33') && inBox(waiting, 'fpLoop') && plain(waiting).includes(head), language + ': the card says what to do: ' + plain(waiting).join(' | '));
      waiting.sim.say(TOUCH_PASSED);
      await waiting.clock.advance(16000);
      check(rows(waiting).some(row => row.t === 'touch' && row.outcome === 'passed') && rows(waiting).some(row => row.t === 'sent' && row.kind === 'touch'), language + ': the record and the sent line went to the service');
    }
    const page = await touchPage([touchStep()]);
    check(rows(page).filter(row => row.t === 'sent' && row.kind === 'touch').length === 1 && !inBox(page, 'fpTouch'), 'one touch step, no failure card: ' + plain(page).join(' | '));
  });

  await scenario('a failed test says so, in both languages, and offers retry, "this board has no touch" and skip; retry asks the probe again', async function failure() {
    for (const [language, , , head, retry] of LANGUAGES) {
      const page = await touchPage([touchStep()], count => (count ? TOUCH_PASSED : failed(2)), {page: {lang: language}});
      check(inBox(page, 'fpTouch') && plain(page).includes(head) && plain(page).some(line => line.includes('2')) && plain(page).join(' ').includes('[' + retry + ']') && inBox(page, 'fpTouchNone') && inBox(page, 'fpTouchSkip'), language + ': ' + plain(page).join(' | '));
      check(!rows(page).some(row => row.t === 'sent' && row.kind === 'touch'), language + ': not reported as sent while the person decides');
      page.click('fpTouchRetry');
      await page.clock.advance(16000);
      check(page.sim.sent.filter(line => line === 'touch spi cs=33').length === 2 && rows(page).some(row => row.t === 'touch' && row.outcome === 'passed') && !inBox(page, 'fpTouch'), language + ': retry ran the line again and passed');
    }
    const silent = await touchPage([touchStep()], () => untestable('no_answer'));
    check(plain(silent).some(line => line.includes('did not answer')) && inBox(silent, 'fpTouch'), 'a part that never answered is a card, not a verdict: ' + plain(silent).join(' | '));
  });

  await scenario('"this board has no touch" posts the answer; skip posts a skipped test and never an answer; a controller the probe cannot drive closes as untestable', async function ways() {
    const none = await touchPage([touchStep()], () => failed(0));
    none.click('fpTouchNone');
    await none.clock.advance(16000);
    check(posts(none, '/v1/identify/s1/answers').map(request => request.body).includes('{"answers":{"touch":"no"},"asked":["touch"]}') && rows(none).some(row => row.t === 'sent' && row.kind === 'touch'), 'no touch: the answer and the sent line');
    const skip = await touchPage([touchStep()], () => failed(0));
    skip.click('fpTouchSkip');
    await skip.clock.advance(16000);
    check(rows(skip).some(row => row.t === 'test' && row.test === 'touch' && row.outcome === 'skipped') && posts(skip, '/v1/identify/s1/answers').length === 0, 'skip: a skipped test line, no answer');
    const cannot = await touchPage([touchStep()], () => untestable('no_driver'));
    check(!inBox(cannot, 'fpTouch') && rows(cannot).some(row => row.t === 'test' && row.test === 'touch' && row.outcome === 'untestable' && row.cause === 'no_driver'), 'no driver: closed as untestable with its cause, no card');
  });

  await scenario('the glass verdicts: success only for a kept screen and a touch verdict; a skip or a missing verdict is unknown, never reverted', async function verdicts() {
    const BUILDS = [{name: 'panel-esp32s3'}, 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin'];
    const finished = async (verdict, steps, mutate = []) => {
      const page = await fpSession.oneGo({identify: true, fp: BOARD, verdict, steps: probeSteps(), svc: fpSession.service({steps}), page: {builds: BUILDS, mutate}});
      await page.clock.advance(100);
      const outcome = page.requests.filter(request => request.url.endsWith('/outcome')).map(request => JSON.parse(request.body)).pop() || {};
      const attempts = asked(page).flatMap(body => body.attempts || []);
      return {page, outcome, attempts};
    };
    const touched = await finished({state: 'kept', input: 'keys'}, [touchStep({board: 'esp32-4848s040c'})]);
    check(touched.attempts.some(attempt => attempt.verdict === 'kept' && JSON.stringify(attempt.observations) === '[{"kind":"touch.answering","value":true,"origin":"measured"}]') && touched.outcome.success === true, 'kept after a passed touch test: carries what it measured, success: ' + JSON.stringify([touched.attempts, touched.outcome.success]));
    const untouched = await finished({state: 'kept', input: 'keys'}, []);
    check(untouched.attempts.some(attempt => attempt.verdict === 'kept' && !attempt.observations) && untouched.outcome.success === undefined && untouched.page.$('fpConfirm').innerHTML.includes('Touch was not confirmed'), 'kept with no touch verdict: no success, and said: ' + JSON.stringify([untouched.attempts, untouched.outcome]));
    const skipped = await finished({state: 'kept', input: 'skipped'}, []);
    check(skipped.attempts.some(attempt => attempt.verdict === 'unknown' && attempt.reason === 'user') && !skipped.attempts.some(attempt => attempt.verdict === 'kept') && skipped.outcome.success === undefined, 'a skipped check: unknown, reason user, no success: ' + JSON.stringify([skipped.attempts, skipped.outcome]));
    const silent = await finished(null, []);
    check(silent.attempts.some(attempt => attempt.verdict === 'unknown') && !silent.attempts.some(attempt => attempt.verdict === 'reverted') && silent.outcome.success === undefined, 'no verdict: unknown, not reverted, no success: ' + JSON.stringify([silent.attempts, silent.outcome]));
    // The checks above can fail: with the rule removed the unverified setups are reported as a success, and a skip as a kept screen.
    const claimed = await finished({state: 'kept', input: 'keys'}, [], [['success: verified() || null', 'success: true']]);
    check(claimed.outcome.success === true, 'mutation: success without the verdict check is posted, so the no-success check above can fail');
    const kept = await finished({state: 'kept', input: 'skipped'}, [], [[" && message.input !== 'skipped'", '']]);
    check(kept.attempts.some(attempt => attempt.verdict === 'kept'), 'mutation: without the skip guard a skipped check is a kept attempt, so the unknown check above can fail');
    const order = page => [page.requests.findIndex(request => request.url.endsWith('/candidates') && /"attempts"/.test(request.body)), page.requests.findIndex(request => request.url.endsWith('/outcome'))];
    check(order(touched.page)[0] >= 0 && order(touched.page)[0] < order(touched.page)[1], 'the attempt reaches the service before the outcome that rests on it: ' + order(touched.page));
  });

  await scenario('a passed SPI test puts the touch keys it established into the setup line, and only then (the shipped function, read from the page source)', async function line() {
    const source = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8');
    const touchLine = new Function(source.slice(source.indexOf('function touchLine'), source.indexOf('// A step the probe carries out')) + '; return touchLine;')();
    const spi = BOARDS_FIXTURE.lines.lilygo_t_display_s3_pro.setup, tested = {t: 'touch', bus: 'spi', outcome: 'passed', cs: 33};
    check(/ tsda=-1 tscl=-1 tctrl=XPT2046 tcs=33 tmiso=8$/.test(touchLine(spi, tested)) && touchLine(spi, tested).startsWith(spi.replace(' tsda=-1 tscl=-1', '')), 'the keys of the test replace the line\'s: ' + touchLine(spi, tested));
    const declared = spi.replace(' tsda=-1 tscl=-1', ' tsda=-1 tscl=-1 tctrl=XPT2046 tcs=33 tmiso=8 tirq=36');
    check(touchLine(declared, Object.assign({}, tested, {cs: 5})).match(/tcs=/g).length === 1 && touchLine(declared, Object.assign({}, tested, {cs: 5})).includes(' tcs=5 tmiso=8') && touchLine(declared, Object.assign({}, tested, {cs: 5})).includes(' tirq=36'), 'a declared part\'s own keys are replaced, never doubled: ' + touchLine(declared, Object.assign({}, tested, {cs: 5})));
    const rgb = BOARDS_FIXTURE.lines['esp32-4848s040c'].setup;
    check(touchLine(rgb, tested) === rgb && touchLine(spi, null) === spi && touchLine(spi, {t: 'touch', bus: 'i2c', outcome: 'passed'}) === spi && touchLine(spi, Object.assign({}, tested, {cs: -1})) === spi, 'an RGB line, no test, an I2C test and no chip select leave the line alone');
  });
};
