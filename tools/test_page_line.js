// @req HW-147
// @req SEC-33
// A setup line leaves the page in pieces of at most 64 bytes behind a `len=` count, and a piece that never arrives comes back named; one call is one
// console line, and a setup line from outside holds only a board's own fields (tools/test_page.js runs this).

'use strict';
const {loadSettled, fpSession, BOARDS_FIXTURE} = require('./pageharness');   // namecheck: ok the harness's own exports
const {pressSend} = require('./pageanswer');
const {BOARD} = require('./test_page_fp');

const sentSetups = simulator => simulator.sent.filter(line => line.startsWith('setup '));
const MAC = 'C0:4E:30:00:8B:01';

module.exports = async function lineScenarios({check, scenario, PARTS}) {
await scenario('a setup line goes out in pieces of at most 64 bytes behind a len= count, and a piece that never arrives is named (HW-147)', async function lineInPieces() {
  const sent = async lose => {
    const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
    page.$('boardList').querySelectorAll('[data-pick]').concat(page.$('pickUnsupported').querySelectorAll('[data-pick]')).find(button => button.dataset.pick === 'esp32-4848s040c').click();
    await page.install('panel', {chip: 'ESP32-S3'});
    page.sim.chunks.length = 0;
    page.sim.lose = lose;
    page.sim.say({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '0x0'});
    await page.clock.advance(6000);
    return page;
  };
  const whole = await sent(0);
  const counted = whole.sim.written.find(line => line.startsWith('setup len=')) || '';
  const bytes = new TextEncoder().encode(counted + '\n').length;
  check(/^setup len=\d+ mac=C0:4E:30:00:8B:00 id=esp32-4848s040c /.test(counted) && counted.length > 256, 'the line leads with its count: ' + counted);
  const sizes = whole.sim.chunks;
  check(Math.max(...sizes) <= 64 && sizes.reduce((total, size) => total + size, 0) >= bytes && sizes.filter(size => size === 64).length >= 4,
        'and goes in pieces of at most 64 bytes: ' + sizes);
  check(sentSetups(whole.sim).length === 1 && !/cut short/.test(whole.progress()), 'which the panel takes whole');
  const holed = await sent(3);
  check(sentSetups(holed.sim).length === 0 && /arrived cut short/.test(holed.progress()), 'a lost piece reaches the panel as a refusal that names the loss: ' + holed.progress());
});

// @req WEB-24 @req HW-149 - a probed DSI or QSPI configuration used to be written as i80. Each bus keeps its own name and slots; one the composer
// cannot complete (a DSI panel without its link) is refused by field and nothing goes out.
const probedBus = async (bus, pins, options = {}) => {
  const saved = {
    mac: MAC, chip: 'ESP32-S3', probed_at: '2026-09-01T10:00:00.000Z', board_id: 'probed_' + bus, controller: 'AXS15231B', bus, width: 320, height: 480,
    config: {id: 'probed_' + bus, controller: 'AXS15231B', bus, width: 320, height: 480, pins,
             panel: {swap_xy: false, mirror_x: false, mirror_y: false, bgr: false, swap_bytes: false, bl_low: false, invert: false}},
  };
  const page = await loadSettled({seed: [saved], probe: {mode: 'boot-report'}, env: {debug: true}});
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(100);
  page.$('fleetBody').querySelectorAll('[data-send]')[0].click();
  await page.clock.advance(50);
  if (options.press === false) return page;   // the caller presses itself, to see what the page does before the press
  if (page.shows('sendCfg')) page.click('sendCfg');   // a refused record offers no Send
  await page.clock.advance(50);
  return page;
};
// @req WEB-57 - a record this page did not write to the board on the port waits for the press: a panel answering with no
// settings must not start a send, or settings measured on another board go out with nobody having pressed.
await scenario('a remembered board\u2019s settings wait for the press, however the panel on the port answers (WEB-57)', async function waitsForPress() {
  const page = await probedBus('qspi', {sck: 47, d0: 21, d1: 48, d2: 40, d3: 39, cs: 45, rst: -1, backlight: 1}, {press: false});
  page.sim.say({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '0x0'});
  await page.clock.advance(5000);
  check(sentSetups(page.sim).length === 0, 'nothing goes by itself to a board this page did not write or start: ' + sentSetups(page.sim).join(' | '));
  page.click('sendCfg');
  await page.clock.advance(50);
  check(sentSetups(page.sim).length === 1, 'and the press sends it: ' + sentSetups(page.sim).join(' | '));
});

await scenario('a probed QSPI configuration is written as qspi, in its own slots', async function probedQspi() {
  const page = await probedBus('qspi', {sck: 47, d0: 21, d1: 48, d2: 40, d3: 39, cs: 45, rst: -1, backlight: 1});
  const line = sentSetups(page.sim)[0] || '';
  check(/\bbus=qspi\b/.test(line) && !/\bbus=i80\b/.test(line), 'the bus survives the trip: ' + line);
  check(/\bsig=47,21,48,40,39,45,-1,1\b/.test(line), 'with the clock, four data lines, chip select, reset and backlight where the panel reads them: ' + line);
  const sealed = page.sim.written.find(written => written.startsWith('setup len=')) || '';
  check(sealed.startsWith('setup len=') && sealed.includes(' mac=' + MAC + ' id=probed_qspi '), 'sealed by the composer, the MAC after the count: ' + sealed);
});
await scenario('a probed DSI configuration without its link is refused by field and never written as i80', async function probedDsi() {
  const page = await probedBus('dsi', {rst: -1, backlight: 22});
  check(sentSetups(page.sim).length === 0, 'nothing went out: ' + page.sim.sent);
  const refusal = page.$('banner').textContent;
  check(/line\.rgb:required/.test(refusal) && /line\.dsi:required/.test(refusal), 'the refusal names the missing timing and link: ' + refusal);
});

await outsideLineScenarios({check, scenario, PARTS});
};

// @req SEC-33 - what the service and an imported record may not bring to a board.
async function outsideLineScenarios({check, scenario, PARTS}) {
await scenario('a probe command of the service that holds a control character reaches no board, and the log says so (SEC-33)', async function twoCommands() {
  const candidate = {board: 'dlc35010r', line: BOARDS_FIXTURE.lines.dlc35010r.setup, why: 'pins match the bench sample', source: 'verified'};
  for (const between of ['\n', '\r', '\u0000', '\u007f']) {
    const steps = [{kind: 'scan', commands: ['i2cscan 1 2' + between + 'wifi theirs secret'], why: 'x'}];
    const page = await fpSession({fp: BOARD, identify: true, svc: fpSession.service({candidates: [candidate], steps})});
    check(!page.sim.written.some(line => line.includes('theirs')), JSON.stringify(between) + ': nothing of it was written: ' + page.sim.written.filter(line => line.includes('theirs')));
    page.click('flashLogCopy');
    check(/a line holding a control character was not sent/.test(page.$('flashLog').textContent), JSON.stringify(between) + ': the log says it: ' + page.$('flashLog').textContent.slice(-300));
  }
});

const BOARD_ID = 'esp32-4848s040c', FIXTURE_LINE = BOARDS_FIXTURE.lines[BOARD_ID].setup;
// What a board's setup line may not bring: a network, a MAC, a person's choice, a secret's name, a second line.
const SMUGGLED = [' ssid=theirs pass=secret', ' mac=AA:BB:CC:DD:EE:FF', ' devpy=60', ' share=1', ' token=x', '\nwifi theirs secret'];
// What the panel's grammar does not hold: a key outside the setup table, a bare verb, a value of the wrong kind, a line past the panel's
// 510 bytes, a byte outside printable ASCII. The line is refused whole, never trimmed to what fits.
const UNGRAMMATICAL = [' boot=panel', ' ota', ' w=wide', ' bus=spi', ' ' + 'x'.repeat(600), ' note=caf\u00e9'];
await scenario('a picked board whose line from the service brings a network or more is not set up, and the page says so (SEC-33)', async function smuggledPick() {
  for (const added of SMUGGLED) {
    const lines = Object.assign({}, BOARDS_FIXTURE.lines, {[BOARD_ID]: {setup: FIXTURE_LINE + added, source: 'verified'}});
    const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, boards: {lines}});
    page.$('boardList').querySelectorAll('[data-pick]').concat(page.$('pickUnsupported').querySelectorAll('[data-pick]')).find(button => button.dataset.pick === BOARD_ID).click();
    await page.install('panel', {chip: 'ESP32-S3'});
    page.sim.say({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '0x0'});
    await page.clock.advance(50);
    pressSend(page);
    await page.clock.advance(6000);
    const smuggled = page.sim.written.filter(line => line.includes('theirs') || line.startsWith('setup ') && line.includes(added.trim().split(' ')[0]) && !added.startsWith(' mac='));
    check(smuggled.length === 0 && !page.sim.written.some(line => line.includes('AA:BB:CC')), JSON.stringify(added) + ' reached the board: ' + smuggled);
    check(page.screen().includes('no usable setup line') || page.$('flashLog').textContent.includes('no usable setup line'), JSON.stringify(added) + ' is said: ' + page.$('banner').textContent);
  }
});

await scenario('a detection answer whose line brings a network is a failed answer: nothing of it is offered (SEC-33)', async function smuggledCandidate() {
  const candidate = {board: 'dlc35010r', line: BOARDS_FIXTURE.lines.dlc35010r.setup + ' ssid=theirs pass=secret', why: 'pins match the bench sample', source: 'verified'};
  for (const steps of [[], [{kind: 'confirm', line: candidate.line, why: 'x'}]]) {
    const page = await fpSession({fp: BOARD, identify: true, svc: fpSession.service({candidates: [candidate], steps})});
    check(page.step().includes('id="fpLoopDown"') && !page.step().includes('id="fpUse"') && !page.step().includes('id="fpTry"'), 'said as a failed answer: ' + page.step().slice(0, 300));
    check(!page.sim.written.some(line => line.includes('theirs')), 'nothing of it was written');
  }
});

await scenario('a service line outside the panel\'s grammar, picked or detected, reaches no board and is said (SEC-33)', async function ungrammatical() {
  for (const added of UNGRAMMATICAL) {
    const lines = Object.assign({}, BOARDS_FIXTURE.lines, {[BOARD_ID]: {setup: FIXTURE_LINE + added, source: 'verified'}});
    const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, boards: {lines}});
    page.$('boardList').querySelectorAll('[data-pick]').concat(page.$('pickUnsupported').querySelectorAll('[data-pick]')).find(button => button.dataset.pick === BOARD_ID).click();
    await page.install('panel', {chip: 'ESP32-S3'});
    page.sim.say({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '0x0'});
    await page.clock.advance(50);
    pressSend(page);
    await page.clock.advance(6000);
    check(sentSetups(page.sim).length === 0 && !page.sim.written.some(line => line.startsWith('setup ')), JSON.stringify(added.slice(0, 20)) + ' picked: no setup line reached the board: ' + sentSetups(page.sim).map(line => line.slice(-40)));
    check(page.screen().includes('no usable setup line') || page.$('flashLog').textContent.includes('no usable setup line'), JSON.stringify(added.slice(0, 20)) + ' picked: said');
    const candidate = {board: 'dlc35010r', line: BOARDS_FIXTURE.lines.dlc35010r.setup + added, why: 'pins match the bench sample', source: 'verified'};
    const detected = await fpSession({fp: BOARD, identify: true, svc: fpSession.service({candidates: [candidate], steps: []})});
    check(detected.step().includes('id="fpLoopDown"') && !detected.step().includes('id="fpUse"') && !detected.sim.written.some(line => line.startsWith('setup ')),
      JSON.stringify(added.slice(0, 20)) + ' detected: a failed answer, nothing offered or written: ' + detected.step().slice(0, 200));
  }
});

await scenario('a detection answer whose line brings the owner\'s confirm choice is a failed answer: nothing of it is offered (SEC-33)', async function smuggledChoice() {
  const candidate = {board: 'dlc35010r', line: BOARDS_FIXTURE.lines.dlc35010r.setup + ' confirm=skip', why: 'pins match the bench sample', source: 'verified'};
  const page = await fpSession({fp: BOARD, identify: true, svc: fpSession.service({candidates: [candidate], steps: []})});
  check(page.step().includes('id="fpLoopDown"') && !page.step().includes('id="fpUse"'), 'said as a failed answer: ' + page.step().slice(0, 300));
  check(!page.sim.written.some(line => line.includes('confirm=')), 'nothing of it was written');
});

await scenario('a board record saved before the check whose line brings a network is not sent, and the page says why in its language (SEC-33, WEB-117)', async function savedBeforeCheck() {
  for (const [lang, said] of [['en-US', /not the board/], ['de-DE', /ein Wort, das nicht zum Board gehört/]]) {
    const saved = {mac: MAC, chip: 'ESP32-S3', preset: true, presetLine: FIXTURE_LINE + ' ssid=theirs pass=secret', board_id: BOARD_ID,
                   probed_at: '2026-09-01T10:00:00.000Z', config: {width: 480, height: 480}};
    const page = await loadSettled({seed: [saved], probe: {mode: 'boot-report'}, env: {debug: true}, lang});
    await page.clock.advance(2000);
    await page.attach();
    await page.clock.advance(100);
    page.$('fleetBody').querySelectorAll('[data-send]')[0].click();
    await page.clock.advance(50);
    if (page.shows('sendCfg')) page.click('sendCfg');
    await page.clock.advance(50);
    check(!page.sim.written.some(line => line.includes('theirs')), 'nothing of it was written: ' + page.sim.written.filter(line => line.includes('theirs')));
    check(said.test(page.$('banner').textContent), 'the refusal is said: ' + page.$('banner').textContent);
  }
});

await scenario('an imported board record whose setup line brings a network is not taken (SEC-33)', async function smuggledImport() {
  const record = (mac, presetLine) => ({mac, chip: 'ESP32-S3', preset: true, presetLine, config: {}, board_id: BOARD_ID, probed_at: '2026-09-01T10:00:00.000Z'});
  const page = await loadSettled({env: {debug: true}});
  page.$('io').value = JSON.stringify([record('C0:4E:30:00:8B:01', FIXTURE_LINE), record('C0:4E:30:00:8B:02', FIXTURE_LINE + ' ssid=theirs pass=secret')]);
  page.$('io').hidden = false;
  page.click('impBtn');
  await page.clock.advance(100);
  const kept = [...page.store.values()].join(' ');
  check(kept.includes('C0:4E:30:00:8B:01') && !kept.includes('C0:4E:30:00:8B:02') && !kept.includes('theirs'), 'only the plain one is kept: ' + page.$('ioMsg').textContent);
});
}
