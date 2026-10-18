// @req HW-147
// A setup line leaves the page in pieces of at most 64 bytes behind a `len=` count, and a piece that never arrives comes back named (tools/test_page.js runs this).

'use strict';
const {loadSettled} = require('./pageharness');

const sentSetups = simulator => simulator.sent.filter(line => line.startsWith('setup '));
const MAC = 'C0:4E:30:00:8B:01';

module.exports = async function lineScenarios({check, scenario, PARTS}) {
await scenario('a setup line goes out in pieces of at most 64 bytes behind a len= count, and a piece that never arrives is named (HW-147)', async function lineInPieces() {
  const sent = async lose => {
    const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
    page.$('boardList').querySelectorAll('[data-pick]').concat(page.$('pickUnsupported').querySelectorAll('[data-pick]')).find(button => button.dataset.pick === 'esp32-4848s040c').click();
    await page.install('panel', {chip: 'ESP32-S3'});
    page.sim.say({t: 'panel', mac: '7C:DF:A1:00:48:48', chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '0x0'});
    page.sim.chunks.length = 0;
    page.sim.lose = lose;
    await page.clock.advance(6000);
    return page;
  };
  const whole = await sent(0);
  const counted = whole.sim.written.find(line => line.startsWith('setup len=')) || '';
  const bytes = new TextEncoder().encode(counted + '\n').length;
  check(/^setup len=\d+ mac=7C:DF:A1:00:48:48 id=esp32-4848s040c /.test(counted) && counted.length > 256, 'the line leads with its count: ' + counted);
  const sizes = whole.sim.chunks;
  check(Math.max(...sizes) <= 64 && sizes.reduce((total, size) => total + size, 0) >= bytes && sizes.filter(size => size === 64).length >= 4,
        'and goes in pieces of at most 64 bytes: ' + sizes);
  check(sentSetups(whole.sim).length === 1 && !/cut short/.test(whole.progress()), 'which the panel takes whole');
  const holed = await sent(3);
  check(sentSetups(holed.sim).length === 0 && /arrived cut short/.test(holed.progress()), 'a lost piece reaches the panel as a refusal that names the loss: ' + holed.progress());
});

// @req WEB-24 @req HW-149 - a probed DSI or QSPI configuration used to be written as i80. Each bus keeps its own name and slots; one the composer
// cannot complete (a DSI panel without its link) is refused by field and nothing goes out.
const probedBus = async (bus, pins) => {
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
  page.click('sendCfg');
  await page.clock.advance(50);
  return page;
};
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
};
