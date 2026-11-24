// @req WEB-25
// The first fingerprint record never arrives (silence, a probe restart, a USB-Serial-JTAG port that drops and returns, an err line): the page asks
// again and then says so with a button; it never stays on "reading the board's fingerprint" with no request and no card (tools/test_page.js runs this).
'use strict';
const {fpSession, API} = require('./pageharness');   // namecheck: ok the harness's own exports
const {BOARD} = require('./test_page_fp');

const BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const GRANTED = {builds: BUILDS, granted: true, session: new Map([['LumiLang:port-sig', '6790:29987']])};
const sessions = page => page.requests.filter(request => request.method === 'POST' && request.url === API + '/v1/identify').length;
// The probe does `fn` the first time it hears a line that starts with `verb`, and does not answer that line.
const once = (page, verb, action) => { const heard = page.sim.heard.bind(page.sim); let done = false; page.sim.heard = text => { if (!done && text.startsWith(verb)) { done = true; action(text); return; } heard(text); }; };

async function after(before, seconds = 120) {
  const page = await fpSession({fp: BOARD, identify: true, wait: 0, page: GRANTED, before: async loaded => before(loaded)});
  for (let second = 0; second < seconds; second++) await page.clock.advance(1000);
  return page;
}
// A run that ended: the service has its session, or a card with the button to read again stands; the waiting label is gone.
const ended = page => sessions(page) > 0 || (page.step().includes('id="fpReadAgain"') && !/reading the board/.test(page.progress()));
const why = page => page.progress() + ' | ' + page.stepText().slice(0, 100) + ' | identify posts ' + sessions(page);

module.exports = async function silenceScenarios({check, scenario}) {
  await scenario('a probe that restarts on the first fingerprint request is asked again and the run goes on', async function restart() {
    const page = await after(loaded => once(loaded, 'fingerprint silicon', () => loaded.sim.reset()));
    check(sessions(page) === 1, 'the service has the session: ' + why(page));
  });
  await scenario('a USB-Serial-JTAG port that drops on the first request and returns is asked again and the run goes on', async function usj() {
    const page = await after(loaded => once(loaded, 'fingerprint silicon', async () => { await loaded.dropStream(); await loaded.clock.advance(3000); loaded.sim.reset(); await loaded.replug(); }));
    check(sessions(page) === 1, 'the service has the session: ' + why(page));
  });
  await scenario('a USB-Serial-JTAG port that returns after every wait has run out resumes the run when the page re-attaches', async function usjLate() {
    const page = await after(loaded => once(loaded, 'fingerprint silicon', async () => { await loaded.dropStream(); await loaded.clock.advance(45000); loaded.sim.reset(); await loaded.replug(); }));
    check(sessions(page) === 1, 'the service has the session: ' + why(page));
  });
  await scenario('a probe that never gives the first record, or answers it with an err, ends on a card with a button to read again', async function silent() {
    for (const [name, mute] of [['silence', loaded => { loaded.sim.fingerprint = () => {}; }],
                                ['err', loaded => { loaded.sim.fingerprint = () => loaded.sim.say({t: 'err', msg: 'fingerprint: no record - over 1500 bytes, or the chip or flash size unread'}); }]]) {
      const page = await after(mute);
      check(ended(page) && page.step().includes('id="fpReadAgain"'), name + ': ' + why(page));
    }
  });
  await scenario('every fingerprint step that goes silent ends: a card with a button, or the service has the session', async function everyStep() {
    for (const section of ['silicon', 'pins', 'decay', 'race', 'i2c']) {
      const page = await after(loaded => { const f = loaded.sim.fingerprint.bind(loaded.sim); loaded.sim.fingerprint = step => (step === section ? undefined : f(step)); });
      check(ended(page), section + ' silent: ' + why(page));
    }
  });
};

if (require.main === module) {
  let fails = 0;
  const check = (ok, what) => { if (!ok) fails++; console.log((ok ? '  ok    ' : '  FAIL  ') + what); };
  const scenario = async (name, run) => { console.log(name); try { await run(); } catch (error) { fails++; console.log('  THREW ' + (error && error.stack || error)); } };
  module.exports({check, scenario}).then(() => { console.log(fails ? fails + ' failed' : 'all passed'); process.exit(fails ? 1 : 0); });
}
