// @req WEB-105 @req WEB-104 @req WEB-24 @req WEB-39 @req WEB-57 @req WEB-94
// One setup path after the probe (tools/test_page.js runs this): the owner's detect run writes the board once, the probe
// beside the panel and no credential anywhere in the image; after the pass `boot panel` and the settings line follow, as on a
// board picked from the list, and only then is the network asked and sent as its own line (WEB-57). Production and Development
// alike, with no broker: the harness has none, and every step completes over the serial port and the page's own service.

'use strict';
const {detectPage, fpSession, confirmOnGlass, HELLO} = require('./pageharness');   // namecheck: ok the harness's own exports
const {BOARD} = require('./test_page_fp');
const {panelDoor, inOrder, writtenWifi, sendWhenOffered} = require('./test_page_probefirst');

const SSID = 'Owner Net 5', PASS = 'not-a-real-pass-7K';
const CANDIDATE = {board: 'esp32-4848s040c', line: 'id=esp32-4848s040c', why: 'bench sample', source: 'builtin'};
const BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-dev'}, 'panel-ota-esp32s3.bin'];
const FLASH_16_MB = {chip: 'ESP32-S3', flashId: 0x1840ef};

// The detect panel opened, the channel picked, Start detection on a board with nothing on it, the candidate accepted,
// and the network answered in the step the glass hands over to (WEB-57) - or skipped there.
async function ownersDetectRun({dev = false, wifi = true, restart = false, mutate} = {}) {
  let page = null;
  const door = {up: false, cfg: 'none', wifi: false};
  page = await detectPage({builds: BUILDS, rom: FLASH_16_MB, mutate,
    probe: {mode: 'boot-report', fp: BOARD, hello: HELLO, helloSilent: true, steps: panelDoor(door)}, service: fpSession.service({candidates: [CANDIDATE]})});
  await page.clock.advance(60);
  page.$('detectOpen').click();
  await page.clock.advance(60);
  if (dev) { page.$('detectDev').click(); page.$('detectAgree').checked = true; page.$('detectAgree').click(); }
  await page.install('probe');
  page.sim.helloSilent = false;   // the probe just written answers `hello`
  await page.clock.advance(20000);
  if (restart) {   // Stop, then Start detection again on the held port: the probe answers, and the person keeps it
    page.click('cardBack'); page.$('detectOpen').click();
    await page.clock.advance(100);
    page.click('fpIdentify');
    await page.clock.advance(3000);
    if (page.$('banner').innerHTML.includes('probeContinue')) page.click('probeContinue');
    await page.clock.advance(20000);
  }
  const offered = page.step();
  page.click('fpUse');
  await sendWhenOffered(page);
  await page.clock.advance(15000);
  await confirmOnGlass(page, undefined, 'wait');
  if (wifi) {
    page.$('wifiSsid').value = SSID;
    page.$('wifiPass').value = PASS;
    page.click('wifiSend');
  } else page.click('wifiSkip');
  await page.clock.advance(500);
  const sent = page.sim.sent;
  return {page, door, offered, writes: page.writes.length, parts: page.parts, sent,
          ordered: inOrder(sent, ['boot panel', 'setup mac=']), wifiLine: sent.some(line => line.startsWith('setup ssid=')), asked: sent.includes('wifi scan')};
}
// A page opened afresh on a board whose probe already runs, beside the published first flash's panel when `named`; the
// person takes the detected board, or with `fromList` picks it from the list and presses the card's button.
async function reloadRun(named = true, fromList = false) {
  const looked = await detectPage({builds: BUILDS, rom: FLASH_16_MB, probe: {mode: 'boot-report', fp: BOARD, hello: HELLO}, service: fpSession.service({candidates: [CANDIDATE]})});
  const first = JSON.parse(looked.files.get('first-manifest.json')).builds.find(build => build.chipFamily === 'ESP32-S3');
  const hello = Object.assign({}, HELLO, named ? {beside: {slot: 'ota_0', version: '0.1.0', build: first.panelBuild}} : {});
  const door = {up: false, cfg: 'none', wifi: false};
  const page = await fpSession({fp: BOARD, identify: true, hello, steps: panelDoor(door), page: {builds: BUILDS, rom: FLASH_16_MB}, svc: fpSession.service({candidates: [CANDIDATE]})});
  let offered = page.step();
  if (fromList) {
    page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === CANDIDATE.board).click();
    await page.clock.advance(3000);
    offered = page.$('installGo').textContent;
    page.$('installGo').click();
    for (let tick = 0; tick < 50; tick++) {   // the person skips the display and touch tests (WEB-61)
      await page.clock.advance(100);
      for (const id of ['testSkip', 'touchSkip']) if (page.choice().includes('id="' + id + '"')) page.click(id);
    }
  } else page.click('fpUse');
  await sendWhenOffered(page);
  await page.clock.advance(15000);
  return {writes: page.writes.length, offered, booted: page.sim.sent.includes('boot panel'), door};
}
const problems = run => [].concat(run.writes === 1 ? [] : ['writes: ' + run.writes], run.ordered ? [] : ['no boot panel then settings: ' + run.sent.slice(-6).join(' | ')],
  run.door.wifi && run.wifiLine ? [] : ['the panel holds no Wi-Fi from the step (wifi ' + run.door.wifi + ', a line ' + run.wifiLine + ')'],
  run.door.cfg === 'stored' ? [] : ['no settings stored'], run.asked ? [] : ['the Wi-Fi step never asked the panel what it hears'],
  writtenWifi(run.page, SSID) ? ['a write carried the credential'] : [],
  /Apply the settings/.test(run.offered) ? [] : ['the pass offers a flash: ' + run.offered.replace(/<[^>]*>/g, ' ').replace(/\s+/g, ' ').slice(0, 160)]);

module.exports = async function onePathScenarios({check, scenario}) {
  await scenario('the owner’s detect run, Production: one write with no credential, `boot panel`, the settings, then the Wi-Fi asked and sent (WEB-57)', async function production() {
    const run = await ownersDetectRun();
    check(!problems(run).length, 'one path: ' + problems(run).join('; '));
    check(run.parts.some(part => part.startsWith('firmware/panel-esp32s3/')) && !run.parts.some(part => /-dev\//.test(part)), 'the release panel beside the probe');
    check([...run.page.store.values(), ...run.page.session.values(), ...run.page.consoleLines].join('\n').indexOf(PASS) < 0 &&
          !run.page.requests.some(request => String(request.body || '').includes(PASS)), 'the password reaches no log, storage or request');
  });
  await scenario('the owner’s detect run, Development: the probe beside the dev panel in the same one write, then the same steps (WEB-94)', async function development() {
    const run = await ownersDetectRun({dev: true});
    check(!problems(run).length, 'one path: ' + problems(run).join('; '));
    check(run.parts.some(part => part.startsWith('firmware/panel-esp32s3-dev/')) && !run.parts.some(part => part.startsWith('firmware/panel-esp32s3/')), 'the dev panel, never the release one: ' + run.parts.filter(part => /panel/.test(part)));
  });
  await scenario('skipped in the step: one write, no Wi-Fi line, and the board is left showing its own screen (WEB-57)', async function skipped() {
    const run = await ownersDetectRun({wifi: false});
    check(run.writes === 1 && !run.door.wifi && !run.wifiLine && run.asked, 'one write, nothing sent, the step still asked: ' + run.writes + ' ' + run.door.wifi + ' ' + run.wifiLine);
  });
  await scenario('mutation: a first write that bakes the network back into the NVS image fails this run', async function mutation() {
    const run = await ownersDetectRun({mutate: [["const rows = [].concat(NVS.share(shareOff()), NVS.fp(skipFp()));",
                                                "const rows = [].concat(NVS.share(shareOff()), NVS.fp(skipFp()), [['wifi', 'ssid', 'string', '" + SSID + "']]);"]]});
    check(problems(run).length > 0, 'the mutant is caught: ' + problems(run).join('; '));
  });
  await scenario('a restart of detection on the port this visit wrote still offers Apply and runs the same steps: the panel beside the probe is not forgotten (WEB-39)', async function restart() {
    const run = await ownersDetectRun({restart: true});
    check(!problems(run).length, 'one path after a restart: ' + problems(run).join('; '));
  });
  await scenario('a reloaded page meets a probe that names the panel beside it: Apply, `boot panel`, nothing written (WEB-105)', async function reload() {
    const probe = await reloadRun();
    check(probe.writes === 0 && /Apply the settings/.test(probe.offered) && probe.booted && probe.door.cfg === 'stored',
          'no write, Apply, the panel started with its settings: ' + probe.writes + ' ' + probe.booted + ' ' + probe.door.cfg + ' | ' + probe.offered.replace(/<[^>]*>/g, ' ').replace(/\s+/g, ' ').slice(0, 120));
    const silent = await reloadRun(false);
    check(!/Apply the settings/.test(silent.offered), 'a probe that names nothing beside it keeps Install');
  });
  await scenario('a reloaded page, mid-setup, where the person picks the board from the list and skips the tests: Use this board starts the panel beside the probe, nothing written (WEB-105)', async function reloadList() {
    const listed = await reloadRun(true, true);
    check(listed.writes === 0 && /Use this board/.test(listed.offered) && listed.booted && listed.door.cfg === 'stored',
          'no write, Use this board, the panel started with its settings: ' + listed.writes + ' ' + listed.booted + ' ' + listed.door.cfg + ' | ' + listed.offered);
    const unnamed = await reloadRun(false, true);
    check(unnamed.writes === 1 && !/Use this board/.test(unnamed.offered), 'a probe that names nothing beside it keeps the install, one write: ' + unnamed.writes + ' | ' + unnamed.offered);
  });
};

if (require.main === module) {
  let fails = 0;
  const check = (ok, what) => { if (!ok) fails++; console.log((ok ? '  ok    ' : '  FAIL  ') + what); };
  const scenario = async (name, run) => { console.log(name); try { await run(); } catch (error) { fails++; console.log('  THREW ' + (error && error.stack || error)); } };
  module.exports({check, scenario}).then(() => { console.log(fails ? fails + ' failed' : 'all passed'); process.exit(fails ? 1 : 0); });
}
