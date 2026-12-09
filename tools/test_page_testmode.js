// @req WEB-66
// The test of the method on a known board (debug build only): a run that starts like an unknown board's, labelled test_for, its result on the
// done card, and not a trace of it in the published page (tools/test_page.js runs this).
'use strict';
const {fpSession, fpFinish, probeSteps, generatePage, BOARDS_FIXTURE, API} = require('./pageharness');   // namecheck: ok the harness's own export
const {BOARD, STRONG, SCAN, SIGNED} = require('./test_page_fp');

const LISTED = 'esp32-4848s040c';
const BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const TRACES = ['test_for', 'testFor', 'testMethod', 'testResult', 'Test the method', 'Test of the method'];
const strong = Object.assign({}, STRONG, {weak: false, why: 'library sample'});
const RESULT = {test_for: LISTED, rank: 2, line: {equal: false}};
const identifyBody = page => page.requests.filter(request => request.method === 'POST' && request.url === API + '/v1/identify').map(request => JSON.parse(request.body))[0];
const strip = body => { const rest = Object.assign({}, body); delete rest.client_id; delete rest.session_key; delete rest.test_for; return rest; };
const hasButton = page => page.$('boardPick').children.some(child => child.id === 'testMethod');
const pickListed = page => page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === LISTED).click();

// A debug page, a listed board's card opened, then either the test button or Start detection.
async function run(press) {
  const svc = fpSession.service({candidates: [strong], steps: [SCAN, SIGNED(strong.board, '2,1')]});
  return fpSession({fp: BOARD, identify: true, env: {debug: true}, wait: 16000, steps: probeSteps(), page: {builds: BUILDS},
    svc: async (url, init) => (url.endsWith('/outcome') && init.method === 'POST' ? {status: 200, body: {experimental: true, state: 'test', test: RESULT}} : svc(url, init)),
    before: async page => { pickListed(page); await page.clock.advance(50); press(page); }});
}

module.exports = async function testModeScenarios({check, scenario}) {
  await scenario('the debug build offers the test on a known board and starts a run with an unknown board’s start information, labelled test_for (WEB-66)', async function started() {
    const test = await run(page => { check(hasButton(page), 'the card has the test button'); page.$('testMethod').click(); });
    const plain = await run(page => page.$('fpIdentify').click());
    const body = identifyBody(test);
    check(body && body.test_for === LISTED, 'the session carries test_for: ' + (body && body.test_for));
    check(JSON.stringify(strip(body)) === JSON.stringify(strip(identifyBody(plain))), 'apart from the label the start information is that of a run with no board chosen');
    check(!test.requests.some(request => /claimed_board/.test(request.body || '')) && !JSON.stringify(strip(body)).includes(LISTED), 'no claimed board and no fact of the board is sent');
    check(identifyBody(plain).test_for === undefined, 'a run started by Start detection carries no label');
    check(test.sim.sent.includes('fingerprint silicon'), 'the probe-first run started');
  });

  await scenario('the result of the test is shown on the debug page’s done card (WEB-66)', async function shown() {
    const page = await run(page => page.$('testMethod').click());
    page.$('boardPick').innerHTML = '';   // the person ends the run by choosing a board and installing it
    await fpFinish(page);
    check(page.$('testResult') && page.$('testResult').textContent.includes('"rank": 2'), 'the done card shows the result: ' + (page.$('testResult') && page.$('testResult').innerHTML));
  });

  await scenario('the published page has no test button, label or code, and the scan fails on a planted trace (WEB-66)', async function published() {
    const debugBuild = generatePage(undefined, 'index.html', null, {debug: true});
    check(TRACES.every(trace => debugBuild.includes(trace)), 'the debug build holds every trace, so the scan can see them: ' + TRACES.filter(trace => !debugBuild.includes(trace)));
    for (const name of ['index.html', 'install.html']) {
      const text = generatePage(undefined, name);
      check(TRACES.every(trace => !text.includes(trace)), name + ' holds none: ' + TRACES.filter(trace => text.includes(trace)));
      check(TRACES.some(trace => (text + '\n// testFor').includes(trace)), 'a planted trace in ' + name + ' is caught');
    }
    const page = await fpSession({fp: BOARD, identify: true, page: {builds: BUILDS}});
    pickListed(page);
    check(page.$('boardPick').children.length === 0 || !hasButton(page), 'no test button on the published card');
  });
};

if (require.main === module) {
  let fails = 0;
  const check = (ok, what) => { if (!ok) fails++; console.log((ok ? '  ok    ' : '  FAIL  ') + what); };
  const scenario = async (name, body) => { console.log(name); try { await body(); } catch (error) { fails++; console.log('  THREW ' + (error && error.stack || error)); } };
  module.exports({check, scenario}).then(() => { console.log(fails ? fails + ' failed' : 'all passed'); process.exit(fails ? 1 : 0); });
}
