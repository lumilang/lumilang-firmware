// @req WEB-35
// A restart of detection asks before it flashes a probe that already answers hello: the current one gets "Continue" first and
// writes nothing, an older or unreadable one gets the flash first, a board that does not answer is flashed behind the DEC-131
// question with one line saying why (tools/test_page.js runs this).

'use strict';
const {fpSession, standInImage, HELLO, API} = require('./pageharness');   // namecheck: ok the harness's own exports
const {BOARD} = require('./test_page_fp');

const CURRENT = 'a1b2c3d4e5f60718', OLDER = '1111111111111111';
const BUILDS = ['probe-esp32.bin', {file: 'probe-esp32s3.bin', text: standInImage('0.9.0+probe', 'probe', CURRENT)}, {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const FLASHER = {manualGate: true, chip: 'ESP32-S3', flashId: 0x1740ef};
const text = html => html.replace(new RegExp('<[^>]*>', 'g'), ' ').replace(new RegExp('\\s+', 'g'), ' ').trim();
const card = page => text(page.$('banner').innerHTML);
const sessions = page => page.requests.filter(request => request.method === 'POST' && request.url === API + '/v1/identify').length;
const writtenCalls = page => page.writes.calls.filter(call => call !== 'main');
const MAC_OR_IP = new RegExp('[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}|\\b\\d{1,3}(\\.\\d{1,3}){3}\\b');

// A first detection that ran (the probe answered `hello` and was used), then Start detection pressed again with `hello` as the probe now answers.
async function restarted(hello, language = 'en') {
  const page = await fpSession({fp: BOARD, identify: true, hello: HELLO, page: {lang: language, builds: BUILDS, rom: FLASHER}});
  if (hello === null) page.sim.helloSilent = true; else page.sim.hello = hello;
  page.click('fpIdentify');
  await page.clock.advance(7000);   // a silent board is asked for 6 s before it is flashed
  return page;
}
const hello = (build, fw) => Object.assign({}, HELLO, {build, fw});

module.exports = async function cardScenarios({check, scenario}) {
  await scenario('a restart on a probe that is the current image shows the card; Continue writes nothing and opens a fresh session', async function equal() {
    const page = await restarted(hello(CURRENT, '0.9.0+probe'));
    check(card(page) === 'This board already runs the current probe It has version 0.9.0+probe. You can continue with it or flash it again. Continue with this probe Flash it again', card(page));
    check(/class="btn" id="probeContinue"/.test(page.$('banner').innerHTML) && /class="link" id="probeFlash"/.test(page.$('banner').innerHTML), 'Continue is the default');
    const before = sessions(page), silicon = page.sim.sent.filter(line => line === 'fingerprint silicon').length;
    page.click('probeContinue');
    await page.clock.advance(20000);
    check(page.writes.calls.length === 0 && page.writes.length === 0, 'the flasher was not called: ' + page.writes.calls);
    check(sessions(page) === before + 1 && page.sim.sent.filter(line => line === 'fingerprint silicon').length === silicon + 1, 'a fresh session with the fingerprint sections');
    check(card(page) === '' && page.chooser.calls === 1, 'the card is gone, no chooser');
  });

  await scenario('Flash it again goes through the question: no erase or write before "Use this board", one run after', async function flashAgain() {
    const page = await restarted(hello(CURRENT, '0.9.0+probe'));
    page.click('probeFlash');
    await page.clock.advance(5000);
    check(/I found a board in flash mode/.test(card(page)) && writtenCalls(page).length === 0, 'the question is open, nothing written: ' + writtenCalls(page));
    page.$('flashUse').click();
    await page.clock.advance(5000);
    check(page.writes.length === 1 && page.writes.stray.length === 0, 'one write after the answer: ' + page.writes.length);
  });

  await scenario('an older probe, or one whose version cannot be read, gets the card with the flash first', async function older() {
    for (const [answer, version] of [[hello(OLDER, '0.8.0'), '0.8.0'], [Object.assign({}, HELLO, {build: undefined, fw: undefined}), 'unknown'], [hello('not-hex', '0.8.1'), '0.8.1']]) {
      const page = await restarted(answer);
      check(card(page) === 'This board runs an older probe (' + version + '). Flashing the current one is recommended. Flash the current probe Continue with this probe', version + ': ' + card(page));
      check(/class="btn" id="probeFlash"/.test(page.$('banner').innerHTML) && page.writes.calls.length === 0, 'the flash is the default and nothing is written');
      page.click('probeContinue');
      await page.clock.advance(20000);
      check(page.writes.calls.length === 0 && card(page) === '', 'Continue keeps the older probe and writes nothing');
    }
  });

  await scenario('a board that does not answer hello gets no card: the question comes with one line saying why', async function silent() {
    const page = await restarted(null);
    check(!page.$('banner').innerHTML.includes('probeContinue') && /I found a board in flash mode/.test(card(page)), 'no card, the question: ' + card(page));
    check(/did not answer as a probe, so the current probe is written\./.test(card(page)) && writtenCalls(page).length === 0, 'and why, nothing written: ' + card(page));
  });

  await scenario('both languages say the same cards, and no card carries a MAC or an IP address', async function german() {
    const equal = await restarted(hello(CURRENT, '0.9.0+probe'), 'de');
    check(card(equal) === 'Auf diesem Board läuft bereits die aktuelle Probe Version 0.9.0+probe. Du kannst mit ihr weitermachen oder sie neu flashen. Mit dieser Probe weitermachen Neu flashen', card(equal));
    const older = await restarted(hello(OLDER, '0.8.0'), 'de');
    check(card(older) === 'Die Probe auf diesem Board ist älter (0.8.0). Das Flashen der aktuellen Probe wird empfohlen. Aktuelle Probe flashen Mit dieser Probe weitermachen', card(older));
    const english = await restarted(hello(CURRENT, '0.9.0+probe'));
    for (const page of [equal, older, english]) check(!MAC_OR_IP.test(page.$('banner').innerHTML), 'no MAC or IP: ' + card(page));
  });

  await scenario('the first detection on a probe that answers hello asks nothing and writes nothing', async function first() {
    const page = await fpSession({fp: BOARD, identify: true, hello: hello(CURRENT, '0.9.0+probe'), page: {builds: BUILDS, rom: FLASHER}});
    check(!page.$('banner').innerHTML.includes('probeContinue') && page.writes.calls.length === 0 && sessions(page) === 1, 'used as it is: ' + card(page));
  });

  await scenario('the first detection on an older or unreadable probe replaces it with the served probe, saying so in one line', async function firstOlder() {
    const unreadable = Object.assign({}, HELLO, {build: undefined, fw: undefined});
    const cases = [[hello(OLDER, '0.8.0'), 'en', 'The probe on this board (0.8.0) is not the one this page carries, so the current probe is written.'],
      [unreadable, 'de', 'Die Probe auf diesem Board (unbekannt) ist nicht die dieser Seite, deshalb wird die aktuelle Probe geschrieben.']];
    for (const [answer, language, line] of cases) {
      const page = await fpSession({fp: BOARD, identify: true, hello: answer, page: {lang: language, builds: BUILDS, rom: FLASHER}});
      await page.clock.advance(7000);
      check(card(page).includes(line) && !page.$('banner').innerHTML.includes('probeContinue') && writtenCalls(page).length === 0, language + ': the line, no card, nothing written before the answer: ' + card(page));
      page.$('flashUse').click();
      await page.clock.advance(5000);
      check(page.writes.length === 1 && page.writes.stray.length === 0, language + ': one write after the answer: ' + page.writes.length);
    }
  });
};
