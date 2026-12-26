// @req WEB-61
// @req SRV-62
// @req WEB-75
// @req WEB-77
// @req WEB-100
// @req HW-107
// The touch question, the touch step and the verdicts a confirmed setup rests on: the page asks in its own words, drives the probe's `touch` line
// after the person agreed, says what failed or could not be checked and offers retry, "no touch" or another board but never a way past, carries the
// touch keys a passed test established, and never reports success for a screen without a kept verdict or a touch verdict.

'use strict';
const fs = require('fs');
const path = require('path');
const {fpSession, probeSteps, TOUCH_PASSED, confirmOnGlass, API, BOARDS_FIXTURE, generatePage} = require('./pageharness');   // namecheck: ok the harness's own export
const {BOARD, STRONG, plain, inBox, asked} = require('./test_page_fp');

const askStep = () => ({kind: 'ask', id: 'ask.touch', question_key: 'step.ask.touch', options: ['yes', 'no'], answer: 'touch', why: 'LEAK-service-text'});
const MAP = 'lamp map id=dlc35010r ctrl=ST7789 bus=spi sig=14,13,12,15,2,-1,21';
const touchStep = (extra = {}) => Object.assign({kind: 'touch', commands: ['lamp map clear', MAP, 'touch spi cs=33'], board: 'dlc35010r', line: 'id=dlc35010r', why: 'the line declares a touch part'}, extra);
const LANGUAGES = [['en-US', 'Does this board\'s screen respond to touch?', 'Tap the green square.', 'Touch was not confirmed', 'Try again', 'Touch could not be checked on this board.', 'Confirming needs a passed touch test'],
                   ['de-DE', 'Reagiert der Bildschirm dieses Boards auf Berührung?', 'Tippe auf das grüne Quadrat.', 'Touch wurde nicht bestätigt', 'Noch einmal versuchen', 'Touch ließ sich auf diesem Board nicht prüfen.', 'Bestätigen braucht einen bestandenen Touch-Test']];
const failed = hits => ({t: 'touch', bus: 'spi', outcome: 'failed', cause: null, cs: 33, hits: TOUCH_PASSED.hits.slice(0, hits)});
const untestable = cause => ({t: 'touch', bus: 'spi', outcome: 'untestable', cause, cs: -1, hits: []});
const wentOn = page => rows(page).some(row => row.t === 'sent' && row.kind === 'touch');
const posts = (page, tail) => page.requests.filter(request => request.method === 'POST' && request.url.endsWith(tail));
const rows = page => asked(page).flatMap(body => body.probe || []);
const touchPage = (steps, touch, options = {}) => fpSession(Object.assign({fp: BOARD, identify: true, agree: true, steps: probeSteps([], touch),
  svc: fpSession.service({candidates: [STRONG, STRONG, STRONG], steps})}, options));

// @req WEB-75
async function errorScenarios({check, scenario}) {
  await scenario('a part the probe cannot test is an error card that says it blocks the confirmation, never a verdict: no test line, no sent line, no way past', async function blocked() {
    for (const [language, , , , retry, head, counts] of LANGUAGES) {
      for (const cause of ['no_driver', 'e_paper']) {
        const page = await touchPage([touchStep()], () => untestable(cause), {page: {lang: language}});
        const text = plain(page).join(' | ');
        check(inBox(page, 'fpTouch') && text.includes(head) && text.includes(counts) && !text.includes('[' + retry + ']') && inBox(page, 'fpTouchNone') && inBox(page, 'fpTouchOther') && !inBox(page, 'fpTouchSkip') && !inBox(page, 'fpTouchRetry'),
              language + ' ' + cause + ': ' + text);
        check(!rows(page).some(row => (row.t === 'test' && row.test === 'touch') || (row.t === 'sent' && row.kind === 'touch')), language + ' ' + cause + ': no verdict line and no sent line');
      }
    }
    const page = await touchPage([touchStep()], () => untestable('no_driver'));
    await page.clock.advance(300000);
    check(inBox(page, 'fpTouch') && !wentOn(page), 'the card waits for the person, with no timer that ends it');
    const unready = await touchPage([touchStep()], () => untestable('map_unready'));
    check(inBox(unready, 'fpTouchRetry') && plain(unready).join(' ').includes('Confirming needs a passed touch test'), 'a cause a retry can mend keeps Try again and still blocks: ' + plain(unready).join(' | '));
  });

  // The rule: a touch step ends only on a passed record or the person's word of no touch; failed, untestable of every cause and silent end on a card.
  const TOUCH_ENDS = [['passed', () => TOUCH_PASSED, true], ['failed, no mark hit', () => failed(0), false], ['failed, 3 of 4', () => failed(3), false],
    ...['no_driver', 'e_paper', 'map_unready', 'ctrl_refused', 'no_answer', 'other'].map(cause => ['untestable ' + cause, () => untestable(cause), false]),
    ['silent, no touch line', () => null, false]];
  const touchRule = async (mutate = []) => {
    const problems = [];
    for (const [name, record, goes] of TOUCH_ENDS) {
      const page = await touchPage([touchStep()], record, {page: {mutate}});
      for (let second = 0; second < 300 && !inBox(page, 'fpTouch') && !wentOn(page); second++) await page.clock.advance(1000);   // a silent probe ends on the step's own bound
      if (wentOn(page) !== goes) problems.push(name + (goes ? ' did not go on' : ' went on'));
      if (!goes) {
        if (!page.shows('fpTouchNone')) { problems.push(name + ' has no card'); continue; }
        page.click('fpTouchNone');
        await page.clock.advance(16000);
        if (!wentOn(page)) problems.push(name + ': the person\'s word of no touch did not end the step');
      }
    }
    return problems;
  };
  await scenario('no touch outcome but a pass goes on: a table over every outcome and cause (WEB-75)', async function rule() {
    const problems = await touchRule();
    check(problems.length === 0, 'every row: ' + problems.join('; '));
    const PASSED_ONLY = "if (record && record.outcome === 'passed') {";
    for (const [forward, caught] of [['if (record) {', 'failed, no mark hit'], ["if (record && record.outcome !== 'failed') {", 'untestable no_driver'], ["if (!record || record.outcome === 'passed') {", 'silent, no touch line']]) {
      const problems = await touchRule([[PASSED_ONLY, forward]]);
      check(problems.includes(caught + ' went on'), 'mutation ' + forward + ': the ' + caught + ' row catches a step that goes on past it: ' + problems.join('; '));
    }
  });
}

// @req HW-107 - a controller wired another way round: the probe names the flips, the page says so, and the line carries them.
async function orientationScenarios({check, scenario}) {
  const fixed = Object.assign({}, TOUCH_PASSED, {outcome: 'passed', corrected: {tswap_xy: 1, tmirror_x: 0, tmirror_y: 1}});

  await scenario('a passed test with a corrected orientation is said on its card in both languages and goes on only when the person continues (HW-107)', async function said() {
    for (const [language, head] of [['en-US', 'Touch was mirrored – corrected.'], ['de-DE', 'Touch war gespiegelt – korrigiert.']]) {
      const page = await touchPage([touchStep()], () => fixed, {page: {lang: language}});
      check(plain(page).includes(head) && inBox(page, 'fpTouchGo') && !wentOn(page), language + ': the card says it and waits: ' + plain(page).join(' | '));
      page.click('fpTouchGo');
      await page.clock.advance(16000);
      check(wentOn(page) && rows(page).some(row => row.t === 'touch' && row.corrected && row.corrected.tswap_xy === 1), language + ': after Continue the record and the sent line go on');
    }
    const plainPass = await touchPage([touchStep()]);
    check(!inBox(plainPass, 'fpTouchGo') && wentOn(plainPass), 'a pass with nothing corrected goes straight on');
    const lost = await touchPage([touchStep()], () => fixed, {page: {mutate: [["if (record && record.outcome === 'passed' && record.corrected) {", "if (false) {"]]}});
    check(!inBox(lost, 'fpTouchGo') && wentOn(lost), 'mutation: a page that passes a corrected record straight on says nothing, so the check above can fail');
  });

  await scenario('the corrected flips replace the line\'s own touch-only keys, and only for a passed record (the shipped function, read from the page source)', async function flips() {
    const source = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8');
    const touchLine = new Function(source.slice(source.indexOf('function touchLine'), source.indexOf('// A step the probe carries out')) + '; return touchLine;')();
    const line = BOARDS_FIXTURE.lines['esp32-4848s040c'].setup;
    const mended = touchLine(line, fixed).split(' ');
    check(mended.includes('tswap_xy=1') && mended.includes('tmirror_y=1') && !mended.some(word => word.startsWith('tmirror_x=')) && touchLine(line, fixed).startsWith(line), 'the set flips are appended: ' + mended.slice(-4).join(' '));
    const had = touchLine(line + ' tmirror_x=1 tswap_xy=1', fixed).split(' ');
    check(!had.includes('tmirror_x=1') && had.filter(word => word.startsWith('tswap_xy=')).length === 1 && had.includes('tmirror_y=1'), 'the line\'s own keys are replaced, never doubled: ' + had.slice(-4).join(' '));
    check(touchLine(line, Object.assign({}, fixed, {outcome: 'failed'})) === line && touchLine(line, TOUCH_PASSED) === line && touchLine(line, Object.assign({}, fixed, {corrected: 'x'})) === line, 'a failed record, one with nothing corrected and a malformed one leave the line alone');
  });
}

// @req WEB-77 - the clue in the question and the two cards that refuse to go on.
async function clueScenarios({check, scenario}) {
  const CLUE = {address: '15', id: 'b6', family: 'CST816', could_be: ['CST816', 'CST820', 'CST716'], sure: 'id_read', shared: false};
  const issueStep = (issue, answered, presence, found = [CLUE]) => ({kind: 'touch_issue', issue, answered, board: 'dlc35010r', line: 'id=dlc35010r', why: 'x', measured: {presence, pair: [19, 45], found}});

  await scenario('the touch question shows what the scan found as a clue in both languages, never as an identification, and drops service text outside the safe set (WEB-77)', async function clues() {
    for (const [language, row, caution] of [['en-US', 'Address 0x15 could be CST816, CST820, CST716.', 'is not certain'], ['de-DE', 'Adresse 0x15 könnte CST816, CST820, CST716 sein.', 'ist aber nicht sicher']]) {
      const page = await touchPage([Object.assign(askStep(), {measured: {presence: 'unmeasured', pair: [19, 45], found: [CLUE, {address: '<img src=x>', could_be: ['X'], sure: 'address'}]}})], undefined, {agree: false, page: {lang: language}});
      const text = plain(page).join(' ');
      check(text.includes(row) && text.includes(caution) && !page.step().includes('<img') && inBox(page, 'fpAskYes') && inBox(page, 'fpAskNo') && inBox(page, 'fpAskSkip'), language + ': ' + text);
    }
  });

  await scenario('a conflict is a visible card that goes no further: measure again runs the scan, correcting the answer is the owner\'s button, and no install is offered (WEB-77)', async function conflict() {
    for (const [language, head] of [['en-US', 'Your answer and the measurement disagree'], ['de-DE', 'Deine Antwort und die Messung widersprechen sich']]) {
      const page = await touchPage([issueStep('conflict', 'yes', 'absent')], undefined, {agree: false, page: {lang: language}});
      check(inBox(page, 'fpIssue') && plain(page).join(' ').includes(head) && inBox(page, 'fpIssueCorrect') && inBox(page, 'fpIssueAgain') && !inBox(page, 'fpUse') && !inBox(page, 'fpConfirm'), language + ': ' + plain(page).join(' | '));
    }
    const again = await touchPage([issueStep('conflict', 'yes', 'absent')], undefined, {agree: true});
    again.click('fpIssueAgain');
    await again.clock.advance(100);
    check(again.sim.sent.includes('i2cscan 19 45'), 'measure again scans the touch pins: ' + again.sim.sent.join(' | '));
    const fixed = await touchPage([issueStep('conflict', 'no', 'present')], undefined, {agree: false});
    check(plain(fixed).join(' ').includes('Change my answer to yes'), 'the button names the change: ' + plain(fixed).join(' | '));
    fixed.click('fpIssueCorrect');
    await fixed.clock.advance(16000);
    check(posts(fixed, '/v1/identify/s1/answers').some(request => request.body === '{"answers":{"touch":"yes"},"asked":["touch"]}'), 'the corrected answer is posted: ' + posts(fixed, '/answers').map(request => request.body));
  });

  await scenario('a yes against a bus that cannot be read is an error card whose only way on is the owner\'s no (WEB-77)', async function cannot() {
    const page = await touchPage([issueStep('cannot_check', 'yes', 'untestable', [])], undefined, {agree: false});
    check(inBox(page, 'fpIssue') && plain(page).join(' ').includes('cannot be confirmed') && !inBox(page, 'fpIssueCorrect') && !inBox(page, 'fpUse'), plain(page).join(' | '));
    page.click('fpIssueNone');
    await page.clock.advance(16000);
    check(posts(page, '/v1/identify/s1/answers').some(request => request.body === '{"answers":{"touch":"no"},"asked":["touch"]}'), 'no touch is posted: ' + posts(page, '/answers').map(request => request.body));
  });
}

async function touchScenarios({check, scenario}) {
  await scenario('the touch question is the page\'s own words in both languages: yes, no and I don\'t know, nothing driven', async function question() {
    for (const [language, text] of LANGUAGES) {
      const page = await touchPage([askStep()], undefined, {agree: false, page: {lang: language}});
      check(inBox(page, 'fpAsk') && page.step().includes('data-ask="ask.touch"') && plain(page).includes(text) && !page.step().includes('LEAK'), language + ': ' + plain(page).join(' | '));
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

  await scenario('the touch step waits for the person\'s yes, shows the instruction while the probe waits and posts the passed record', async function passes() {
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

  await scenario('a failed test says so, in both languages, and offers retry, "this board has no touch" and another board, never a skip; retry asks the probe again', async function failure() {
    for (const [language, , , head, retry] of LANGUAGES) {
      const page = await touchPage([touchStep()], count => (count ? TOUCH_PASSED : failed(2)), {page: {lang: language}});
      check(inBox(page, 'fpTouch') && plain(page).includes(head) && plain(page).some(line => line.includes('2')) && plain(page).join(' ').includes('[' + retry + ']') && inBox(page, 'fpTouchNone') && inBox(page, 'fpTouchOther') && !inBox(page, 'fpTouchSkip'), language + ': ' + plain(page).join(' | '));
      check(!rows(page).some(row => row.t === 'sent' && row.kind === 'touch'), language + ': not reported as sent while the person decides');
      page.click('fpTouchRetry');
      await page.clock.advance(16000);
      check(page.sim.sent.filter(line => line === 'touch spi cs=33').length === 2 && rows(page).some(row => row.t === 'touch' && row.outcome === 'passed') && !inBox(page, 'fpTouch'), language + ': retry ran the line again and passed');
    }
    const silent = await touchPage([touchStep()], () => untestable('no_answer'));
    check(plain(silent).some(line => line.includes('did not answer')) && inBox(silent, 'fpTouch'), 'a part that never answered is a card, not a verdict: ' + plain(silent).join(' | '));
  });

  await scenario('"this board has no touch" posts the answer; "not this board" cancels the candidate and goes on to the next, not past the step', async function ways() {
    const none = await touchPage([touchStep()], () => failed(0));
    none.click('fpTouchNone');
    await none.clock.advance(16000);
    check(posts(none, '/v1/identify/s1/answers').map(request => request.body).includes('{"answers":{"touch":"no"},"asked":["touch"]}') && rows(none).some(row => row.t === 'sent' && row.kind === 'touch'), 'no touch: the answer and the sent line');
    const other = await touchPage([touchStep()], () => failed(0));
    other.click('fpTouchOther');
    await other.clock.advance(16000);
    check(asked(other).some(body => (body.attempts || []).some(attempt => attempt.verdict === 'cancelled' && attempt.reason === 'user')) && !rows(other).some(row => row.t === 'sent' && row.kind === 'touch') && posts(other, '/v1/identify/s1/answers').length === 0,
          'not this board: a cancelled attempt, no sent touch line, no answer');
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
    const kept = await finished({state: 'kept', input: 'skipped'}, [], [["if (message.input === 'skipped') return", 'if (false) return']]);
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
}

const note = id => ({t: 'note', msg: 'touch the GREEN square (' + id + ') until it goes'});
const SPI = 'touch spi cs=33', GT911 = 'touch i2c sda=38 scl=39 ctrl=GT911';
const touching = async (command, language, mutate = []) => {
  const page = await touchPage([touchStep({commands: ['lamp map clear', MAP, command]})], () => null, {page: {lang: language, mutate}});
  await page.clock.advance(100);
  return page;
};
const states = page => [...page.step().matchAll(new RegExp('<i data-state="(\\w+)"', 'g'))].map(found => found[1]).join();
const said = async (page, ids) => { for (const id of ids) { page.sim.say(note(id)); await page.clock.advance(50); } };


// @req WEB-100 - the touch card leads with the instruction, shows the squares as the probe draws them, and gives only the hints that apply.
async function directionScenarios({check, scenario}) {
  await scenario('the touch card\'s heading is the instruction, short, and the body is the first block of the card, ahead of the progress, time and Details (WEB-100)', async function leads() {
    for (const [language, , head] of LANGUAGES) {
      const page = await touching(SPI, language);
      check(page.$('cardHead').textContent === head && head.split(' ').length <= 8, language + ': the heading is the instruction: ' + page.$('cardHead').textContent);
      check(!plain(page).join(' ').match(/green square appears|grünes Quadrat erscheint/i) && page.$('unplug').hidden === false && page.$('unplug').textContent.length > 0, language + ': no paragraph of directions below it, and the unplug note stays: ' + plain(page).join(' | '));
    }
    const html = generatePage(), before = (first, second) => html.indexOf(first) > 0 && html.indexOf(first) < html.indexOf(second);
    check(before('id="fpBox"', 'id="progress"') && before('id="flashDetails"', 'id="flashSaid"') && before('id="flashSaid"', 'id="flashLog"'), 'in the page the body comes before the progress block, and the first flash\'s line sits in Details');
    const last = html.replace('<div id="fpBox"></div>', '').replace('<section class="card" id="boardCard"', '<div id="fpBox"></div><section class="card" id="boardCard"');
    check(last.indexOf('id="fpBox"') > last.indexOf('id="progress"'), 'mutation: a body placed after the progress block is what the order check above reads');
  });

  await scenario('the resistive hint shows only for a resistive controller, in both languages (WEB-100)', async function resistive() {
    for (const [language] of LANGUAGES) {
      for (const [command, shows] of [[SPI, true], ['touch spi cs=5 ctrl=STMPE610', true], ['touch i2c sda=1 scl=2 ctrl=XPT2046', true], [GT911, false], ['touch i2c sda=1 scl=2', false]]) {
        const page = await touching(command, language);
        check(inBox(page, 'fpTouchResistive') === shows, language + ' ' + command + ': hint ' + (shows ? 'shown' : 'absent') + ': ' + plain(page).join(' | '));
      }
    }
    const mutant = await touching(GT911, 'en-US', [['RESISTIVE_TOUCH.test(command)', 'true']]);
    check(inBox(mutant, 'fpTouchResistive'), 'mutation: a hint for every controller shows on a capacitive one, so the check above can fail');
  });

  await scenario('the card counts the squares as the probe draws them, and after 10 s without a new one says to press firmly and tap the board (WEB-100)', async function progress() {
    for (const [language] of LANGUAGES) {
      const page = await touching(GT911, language);
      check(states(page) === 'todo,todo,todo,todo' && inBox(page, 'fpTouchCount'), language + ': before the first square: ' + states(page));
      await said(page, ['top-left']);
      check(states(page) === 'now,todo,todo,todo' && plain(page).join(' ').includes(language === 'de-DE' ? '0 von 4 geschafft' : '0 of 4 done'), language + ': the first square: ' + states(page) + ' ' + plain(page).join(' | '));
      await said(page, ['top-right']);
      check(states(page) === 'done,now,todo,todo' && plain(page).join(' ').includes(language === 'de-DE' ? '1 von 4 geschafft' : '1 of 4 done'), language + ': one done: ' + states(page));
      await page.clock.advance(9000);
      check(!inBox(page, 'fpTouchStalled'), language + ': no hint before 10 s');
      await page.clock.advance(1500);
      check(inBox(page, 'fpTouchStalled') && plain(page).join(' ').match(/not this page|nicht auf diese Seite/), language + ': the hint after 10 s: ' + plain(page).join(' | '));
      await said(page, ['bottom-left', 'bottom-right']);
      check(states(page) === 'done,done,done,now' && !inBox(page, 'fpTouchStalled'), language + ': three done, and the next square clears the hint: ' + states(page));
    }
    const frozen = await touching(GT911, 'en-US', [['if (!step.marks.includes(mark)) step.marks.push(mark);', '']]);
    await said(frozen, ['top-left', 'top-right']);
    check(states(frozen) === 'todo,todo,todo,todo', 'mutation: squares that are not recorded leave the card at the start, so the progress check can fail');
    const quiet = await touching(GT911, 'en-US', [['step.stalled = true;', '']]);
    await quiet.clock.advance(12000);
    check(!inBox(quiet, 'fpTouchStalled'), 'mutation: a timer that sets nothing shows no hint, so the hint check can fail');
  });

  await scenario('Try again after a failed test draws the squares afresh, with none of the failure card\'s buttons left (WEB-100)', async function retryFresh() {
    const afterRetry = async mutate => {
      const page = await touchPage([touchStep()], count => (count ? null : failed(2)), {page: {mutate}});
      page.click('fpTouchRetry');
      await page.clock.advance(100);
      return page;
    };
    const page = await afterRetry([]);
    check(states(page) === 'todo,todo,todo,todo' && !inBox(page, 'fpTouchNone') && !page.$('slotSecondary').innerHTML.includes('fpTouchOther'), 'the squares again, no failure buttons: ' + states(page) + ' ' + page.$('slotSecondary').innerHTML);
    const mutant = await afterRetry([['const refresh = !!step.drawn;', 'const refresh = true;']]);
    check(mutant.$('slotSecondary').innerHTML.includes('fpTouchOther'), 'mutation: a retry drawn as a refresh keeps the failure card\'s buttons, so the check above can fail');
  });
}

// @req HW-107
async function missScenarios({check, scenario}) {
  await scenario('a tap off the square is said and drawn where it landed, the count stays, the next square clears it (HW-107)', async function misses() {
    const tap = (id, hit, x, y) => ({t: 'tap', id, hit, x, y, w: 240, h: 320, dx: 0, dy: 0});
    const missed = (page, shown, text) => inBox(page, 'fpTouchMiss') === shown && (!shown || (plain(page).join(' ').includes(text) && page.$('fpTouchDot') && page.step().includes('left:50%;top:50%')));
    for (const [language, text, count] of [['en-US', 'Missed – tap right on the square.', '0 of 4 done'], ['de-DE', 'Daneben – tippe genau auf das Quadrat.', '0 von 4 geschafft']]) {
      const page = await touching(GT911, language);
      await said(page, ['top-left']);
      check(missed(page, false) && !page.step().includes('fpTouchDot'), language + ': no message before a tap');
      page.sim.say(tap('top-left', false, 120, 160));
      await page.clock.advance(50);
      check(missed(page, true, text) && states(page) === 'now,todo,todo,todo' && plain(page).join(' ').includes(count), language + ': a miss is said, drawn at the middle, and counts for nothing: ' + states(page) + ' ' + plain(page).join(' | '));
      page.sim.say(tap('top-left', true, 24, 24));
      await page.clock.advance(50);
      check(!inBox(page, 'fpTouchMiss') && !page.step().includes('fpTouchDot'), language + ': a hit takes the message away');
      page.sim.say(tap('top-left', false, 99999, -50));
      await page.clock.advance(50);
      check(page.step().includes('left:100%;top:0%'), language + ': a tap outside the screen is drawn on its edge');
      await said(page, ['top-right']);
      check(!inBox(page, 'fpTouchMiss') && states(page) === 'done,now,todo,todo', language + ': the next square clears the miss and the first counts: ' + states(page));
    }
    const silent = await touching(GT911, 'en-US', [["step.miss = line.hit === false ? {x: tapPercent(line.x, line.w), y: tapPercent(line.y, line.h)} : null;", 'step.miss = null;']]);
    await said(silent, ['top-left']);
    silent.sim.say(tap('top-left', false, 120, 160));
    await silent.clock.advance(50);
    check(!inBox(silent, 'fpTouchMiss'), 'mutation: a page that ignores the tap line says nothing, so the miss check can fail');
    const stuck = await touching(GT911, 'en-US', [['step.miss = null;', '']]);
    await said(stuck, ['top-left']);
    stuck.sim.say(tap('top-left', false, 120, 160));
    await said(stuck, ['top-right']);
    check(inBox(stuck, 'fpTouchMiss'), 'mutation: a miss left standing on the next square, so the clearing check can fail');
  });

}

module.exports = async tools => { await touchScenarios(tools); await errorScenarios(tools); await clueScenarios(tools); await directionScenarios(tools); await missScenarios(tools); await orientationScenarios(tools); };
