// @req HW-147
// A setup line leaves the page in pieces of at most 64 bytes behind a `len=` count, and a piece that never arrives comes back named (tools/test_page.js runs this).

'use strict';
const {loadSettled} = require('./pageharness');

const sentSetups = simulator => simulator.sent.filter(line => line.startsWith('setup '));

module.exports = async function lineScenarios({check, scenario, PARTS}) {
await scenario('a setup line goes out in pieces of at most 64 bytes behind a len= count, and a piece that never arrives is named (HW-147)', async function lineInPieces() {
  const sent = async lose => {
    const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
    page.$('boardList').querySelectorAll('[data-pick]').concat(page.$('pickUnsupported').querySelectorAll('[data-pick]')).find(button => button.dataset.pick === 'esp32-4848s040c').click();
    await page.install('panel', {chip: 'ESP32-S3'});
    page.sim.say({t: 'panel', mac: '7C:DF:A1:00:48:48', chip: 'ESP32-S3', version: '0.1.0', cfg: 'fallback', id: 'x', panel: '0x0'});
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
};
