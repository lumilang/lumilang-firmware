// @req WEB-46
// A page that loads while a probe run is in progress resets the probe and begins a new run; it never joins (DEC-158). A board being written
// speaks no `state`, so it is never reset (tools/test_page.js runs this; `node tools/test_page_restart.js` alone takes a few seconds).
'use strict';
const {fpSession, HELLO, API} = require('./pageharness');   // namecheck: ok the harness's own export
const {BOARD} = require('./test_page_fp');

const BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const GRANTED = {builds: BUILDS, granted: true, session: new Map([['LumiLang:port-sig', '6790:29987']])};
const sessions = page => page.requests.filter(request => request.method === 'POST' && request.url === API + '/v1/identify').length;
const FRESH_MS = 8000;
const JOINED = /part-way|joined a run|Weiterlauf|Lauf bereits|bereits mitten/;
const screen = page => page.progress() + ' | ' + page.$('banner').textContent + ' | ' + page.$('fpBox').textContent;

// A reload in front of a probe that replays its open question when asked `hello`; `pending` false is the control.
async function reloaded(pending, language, mutate) {
  let base = 0;
  const page = await fpSession({fp: BOARD, identify: true, wait: 0, page: Object.assign({lang: language, mutate: mutate || []}, GRANTED),
    before: async loaded => {
      await loaded.clock.advance(5000);
      loaded.sim.hello = HELLO;
      base = loaded.port.resets;
      if (!pending) return;
      loaded.sim.ask('lamp.lit', 'Is it lit?', ['lit', 'dark']);
      const line = loaded.sim.line.bind(loaded.sim);
      loaded.sim.line = text => { if (text === 'hello') { loaded.sim.say(Object.assign({t: 'hello'}, HELLO)); loaded.sim.state(); } else line(text); };
    }});
  if (page.$('banner').innerHTML.includes('probeContinue')) page.click('probeContinue');
  page.resetsMade = page.port.resets - base;
  return page;
}
// Virtual milliseconds until the run's first session request; -1 when none comes.
async function firstSession(page) {
  for (let spent = 0; spent < 20000; spent += 250) { if (sessions(page) > 0) return spent; await page.clock.advance(250); }
  return -1;
}

// What a fresh run after a reload looks like; every entry is one way the page failed to restart.
async function failures(page) {
  const took = await firstSession(page), bad = [];
  if (took < 0 || took > FRESH_MS) bad.push('no new run within ' + FRESH_MS + ' ms (' + took + ')');
  if (page.resetsMade < 1 || page.sim.pending !== null) bad.push('the probe was not reset, its earlier question is open');
  if (JOINED.test(screen(page)) || page.$('banner').innerHTML.includes('lit')) bad.push('join notice or earlier question shown: ' + screen(page));
  if (/waiting on a question|Frage/.test(page.progress())) bad.push('stale progress about a question: ' + page.progress());
  return bad;
}

module.exports = async function restartScenarios({check, scenario}) {
  await scenario('a reload in front of a probe that repeats its open question resets it and starts a new run, in both languages (DEC-158)', async function restart() {
    for (const language of ['en', 'de']) {
      const bad = await failures(await reloaded(true, language));
      check(bad.length === 0, language + ': ' + bad.join('; '));
    }
  });

  await scenario('mutation: without the restart the same checks fail', async function mutation() {
    const bad = await failures(await reloaded(true, 'en', [['        rerun();\n', '']]));
    check(bad.length > 0, 'the mutant is caught: ' + bad.join('; ').slice(0, 120));
  });
};

if (require.main === module) {
  let fails = 0;
  const check = (ok, what) => { if (!ok) fails++; console.log((ok ? '  ok    ' : '  FAIL  ') + what); };
  const scenario = async (name, run) => { console.log(name); try { await run(); } catch (error) { fails++; console.log('  THREW ' + (error && error.stack || error)); } };
  module.exports({check, scenario}).then(() => { console.log(fails ? fails + ' failed' : 'all passed'); process.exit(fails ? 1 : 0); });
}
