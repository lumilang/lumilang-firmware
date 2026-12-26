// @req WEB-35
// @req WEB-39
// The USB port is granted once per page visit and reused by every later action while it is the same device: the chooser is asked
// once, a re-enumerated board is picked up through getPorts, two matches or a port that will not open fall back to the chooser,
// and a restart of detection after a failed run opens a fresh session (tools/test_page.js runs this).

'use strict';
const fs = require('fs');
const path = require('path');
const {fpSession, loadPage, detectPage, FakePort, HELLO, API} = require('./pageharness');   // namecheck: ok the harness's own exported name
const FIRST = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const {BOARD} = require('./test_page_fp');
const fakeService = fpSession.service;

const asked = page => page.$('banner').textContent;
const hellos = page => page.sim.sent.filter(line => line === 'hello').length;
const NATIVE = {usbVendorId: 0x303a, usbProductId: 0x1001};

// Start detection pressed again, as the owner presses it, and the board given time to answer.
async function again(page) {
  page.detectAgain();
  await page.clock.advance(16000);
}

// The probe is kept and its board refused, which is where the page offers to run the probe again.
async function declined(page) {
  page.click('probeContinue');
  await page.clock.advance(16000);
  page.click('fpNo');
  await page.clock.advance(500);
}

module.exports = async function portScenarios({check, scenario}) {
  await scenario('the first action asks for the port once; detection again, the probe again and the console reuse it without the chooser', async function once() {
    const page = await fpSession({fp: BOARD, identify: true});
    check(page.chooser.calls === 1, 'one chooser for the first detection: ' + page.chooser.calls);
    const before = hellos(page);
    await again(page);
    check(page.chooser.calls === 1 && hellos(page) > before, 'Start detection again asks the probe and not the chooser: ' + page.chooser.calls);
    await declined(page);
    const resets = page.port.resets;
    page.click('fpRun');
    await page.clock.advance(16000);
    check(page.chooser.calls === 1 && page.port.resets > resets, 'the probe again restarts the board over the held port: ' + page.chooser.calls);
    check(page.port.open_, 'and the port is open again');
  });

  await scenario('a board that re-enumerates as a new object is reused through getPorts, an Espressif product change included', async function reenumerated() {
    const page = await fpSession({fp: BOARD, identify: true, page: {port: {info: NATIVE}}});
    await page.dropStream();
    const moved = await page.replug({info: {usbVendorId: 0x303a, usbProductId: 0x0002}});
    await page.clock.advance(5000);
    check(page.chooser.calls === 1 && page.sim.sent.length > 0, 'found again by the relink, no chooser: ' + page.chooser.calls);
    await page.dropStream(moved);
    await page.replug({info: NATIVE});
    await page.clock.advance(70000);   // past the relink: only the next action looks
    const calls = hellos(page);
    await again(page);
    check(page.chooser.calls === 1 && hellos(page) > calls, 'Start detection takes the one matching port: ' + page.chooser.calls);
  });

  await scenario('a reload keeps the port ids for the visit: one granted match is reused, two matches or none show the chooser', async function reload() {
    const first = await fpSession({fp: BOARD, identify: true});
    const kept = first.session;
    check(kept.get('LumiLang:port-sig') === '6790:29987' && ![...kept.values()].some(value => /[0-9A-F]{2}(:[0-9A-F]{2}){5}/.test(value)), 'only the vendor and product are kept: ' + [...kept.entries()]);
    const one = loadPage({probe: {mode: 'boot-report', hello: HELLO}, env: {DF_SETUP_API: API}, service: fakeService(), session: kept, granted: true});
    await one.ready;
    await one.clock.advance(60);
    one.click('detectOpen');
    one.click('fpIdentify');
    await one.clock.advance(3000);
    check(one.chooser.calls === 0 && hellos(one) >= 1, 'the one granted match is used without the chooser: ' + one.chooser.calls);
    const two = loadPage({probe: {mode: 'boot-report', hello: HELLO}, env: {DF_SETUP_API: API}, service: fakeService(), session: kept, granted: true});
    await two.ready;
    two.ports.push(new FakePort(two.sim, {}));
    await two.clock.advance(60);
    two.click('detectOpen');
    two.click('fpIdentify');
    await two.clock.advance(3000);
    check(two.chooser.calls === 1, 'two matching ports ask: ' + two.chooser.calls);
    const none = loadPage({probe: {mode: 'boot-report', hello: HELLO}, env: {DF_SETUP_API: API}, service: fakeService(), session: new Map(), granted: true});
    await none.ready;
    await none.clock.advance(60);
    none.click('detectOpen');
    none.click('fpIdentify');
    await none.clock.advance(3000);
    check(none.chooser.calls === 1, 'a visit that never granted a port asks: ' + none.chooser.calls);
  });

  await scenario('a port that will not open falls back to the chooser and says why in one line', async function wontOpen() {
    const page = await fpSession({fp: BOARD, identify: true});
    page.port.gone = true;   // dead under the page, yet still listed
    let said = '';
    page.chooser.pick = new FakePort(page.sim, {});
    page.chooser.during = () => { said = asked(page); };
    await again(page);
    check(page.chooser.calls === 2, 'the chooser is the fallback: ' + page.chooser.calls);
    check(/The port from before would not open \(The device has been lost\.\)/.test(said), 'and says why while it is open: ' + said);
    check(hellos(page) >= 3, 'the new grant is used: ' + hellos(page));
  });

  await scenario('a reused port is not a confirmation: a new press, a new port object or another chip asks before any write (DEC-131)', async function confirmation() {
    const source = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8');
    const confirmed = new Function(source.slice(source.indexOf('async function ownerConfirmed'), source.indexOf('// An update writes only app slots')) + '; return ownerConfirmed;')();
    let questions = 0, address = 'C0:4E:30:00:8B:00';
    const run = {}, first = {}, moved = {};   // `moved`: the same device after it re-enumerated, a new object
    const ask = (port, chip) => confirmed({run, port, evidence: {mac: () => address}, confirm: async () => { questions++; return true; }}, {chip});
    await ask(first, 'ESP32-S3'); await ask(first, 'ESP32-S3');
    check(questions === 1, 'the same port object and chip is asked once: ' + questions);
    await ask(moved, 'ESP32-S3');
    check(questions === 2, 'a re-enumerated device is a new port and is asked again: ' + questions);
    await ask(moved, 'ESP32');
    check(questions === 3, 'another chip is asked again: ' + questions);
    address = 'C0:4E:30:00:99:11'; await ask(moved, 'ESP32'); check(questions === 4, 'another board of the same chip on the same port is asked again: ' + questions);
    const page = await detectPage({probe: {mode: 'silent'}, builds: FIRST, rom: {manualGate: true, chip: 'ESP32-S3', flashId: 0x1740ef}});
    await page.install('probe', {chip: 'ESP32-S3'});
    page.$('flashNot').click();
    await page.clock.advance(5000);
    page.$('declinedAgain').click();
    await page.clock.advance(7000);
    check(page.chooser.calls === 1 && /Use this board/.test(asked(page)) && page.writes.length === 0, 'a reused port asks again and writes nothing: ' + page.chooser.calls + ' ' + asked(page));
  });

  await scenario('a port that goes away is said at once, and a later action finds it again without the chooser', async function lost() {
    const page = await fpSession({fp: BOARD, identify: true});
    await page.unplug();
    check(/lost the port/.test(page.progress()), 'said on the progress line: ' + page.progress());
    await page.replug();
    await page.clock.advance(3000);
    check(page.chooser.calls === 1, 'back on the new object with no chooser: ' + page.chooser.calls);
  });
};
