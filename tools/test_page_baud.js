// @req WEB-39
// The flash baud: a UART bridge is raised to 460800 (921600 for the families that hold it), a native USB port is left alone, one failure
// after the raise runs the session once more at 115200, and the baud that worked is kept per USB id (tools/test_page.js runs this).

'use strict';
const {detectPage} = require('./pageharness');

const BUILDS = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, 'panel-ota-esp32s3.bin'];
const KEY = 'LumiLang:flash-baud:';
const BRIDGES = {ch340: [0x1a86, 0x7523], cp210x: [0x10c4, 0xea60], ftdi: [0x0403, 0x6001], ch343: [0x1a86, 0x55d3]};

async function flashed({ids = BRIDGES.ch340, rom = {}, language, store, noStorage}) {
  const seen = [];
  let page = null;
  const script = () => [{wait: 500, index: 0, written: 10, total: 100, look: () => seen.push(page.progress())}, {wait: 1500, index: 0, written: 100, total: 100}];
  page = await detectPage({probe: {mode: 'boot-report'}, builds: BUILDS, lang: language, noStorage, seedStore: store,
    port: {info: {usbVendorId: ids[0], usbProductId: ids[1]}}, rom: Object.assign({chip: 'ESP32-S3', flashId: 0x1740ef}, rom.failAt === undefined ? {script} : {}, rom)});
  await page.install('probe', {chip: 'ESP32-S3'});
  await page.clock.advance(30000);
  return {page, seen, bauds: page.writes.bauds.join(' '), kept: page.store.get(KEY + ids.map(id => id.toString(16).padStart(4, '0')).join(':'))};
}

module.exports = async function baudScenarios({check, scenario}) {
  await scenario('a UART bridge is raised to 460800, a CH343 or FTDI to 921600, and the baud that worked is kept for the next flash (WEB-39)', async function raised() {
    const ch340 = await flashed({});
    check(ch340.bauds === 'loader@115200 changeBaud@460800' && ch340.page.writes.length === 1 && ch340.kept === '460800', 'CH340: ' + ch340.bauds + ' kept ' + ch340.kept);
    check((await flashed({ids: BRIDGES.cp210x})).bauds === 'loader@115200 changeBaud@460800', 'CP210x: 460800, since CP2102 and CP2102N share an id');
    for (const name of ['ftdi', 'ch343']) {
      const fast = await flashed({ids: BRIDGES[name]});
      check(fast.bauds === 'loader@115200 changeBaud@921600' && fast.kept === '921600', name + ': ' + fast.bauds + ' kept ' + fast.kept);
    }
  });

  await scenario('a native USB port has no baud: no change, nothing kept', async function native() {
    const native = await flashed({ids: [0x303a, 0x1001]});
    check(native.bauds === 'loader@115200' && native.page.writes.length === 1 && native.kept === undefined, 'native: ' + native.bauds + ' kept ' + native.kept);
    const stale = await flashed({ids: [0x303a, 0x1001], store: {[KEY + '303a:1001']: 921600}});
    check(stale.bauds === 'loader@115200', 'a kept baud does not move a native port: ' + stale.bauds);
  });

  await scenario('each failure after the raise runs the whole session once at 115200, says so in both languages, and keeps 115200', async function fallback() {
    for (const [name, rom] of [['the change itself', {changeBaudFails: true}], ['a chip that stops answering', {silentWhenRaised: true}], ['a first block that times out', {writeFailsWhenRaised: true}]]) {
      const slow = await flashed({rom});
      check(slow.page.writes.length === 1 && slow.kept === '115200' && slow.bauds.startsWith('loader@115200 changeBaud@460800 loader@115200'),
            name + ': ' + slow.bauds + ' writes ' + slow.page.writes.length + ' kept ' + slow.kept);
      check(slow.seen.length && slow.seen.every(line => /Fast connection failed, using a slower one \(115200 baud\)/.test(line) && /KB\/s|Part 1 of/.test(line)), name + ' says it: ' + slow.seen);
    }
    const german = await flashed({rom: {changeBaudFails: true}, language: 'de-DE'});
    check(german.seen.every(line => /Schnelle Verbindung fehlgeschlagen, es geht langsamer weiter \(115200 Baud\)/.test(line)) && german.seen.length, 'German: ' + german.seen);
    const next = await flashed({rom: {changeBaudFails: true}, store: {[KEY + '1a86:7523']: 115200}});
    check(next.bauds === 'loader@115200' && !next.seen.some(line => /Fast connection/.test(line)), 'the next flash starts at the kept baud, with no change and no note: ' + next.bauds);
  });

  await scenario('a failure at both bauds is tried once more only, and keeps nothing', async function twice() {
    const both = await flashed({rom: {failAt: 1}});
    check(both.bauds === 'loader@115200 changeBaud@460800 loader@115200' && both.kept === undefined && both.page.writes.length === 2 && both.page.$('writeAgain'),
          'two sessions, no third: ' + both.bauds + ' writes ' + both.page.writes.length);
    check(/The board may be incomplete/.test(both.page.$('banner').textContent), 'the board is reported as touched: ' + both.page.$('banner').textContent);
    const silent = await flashed({rom: {unreachable: true}});
    check(silent.bauds === 'loader@115200' && silent.page.writes.length === 0, 'a board that never answered has no baud to blame: ' + silent.bauds);
  });

  await scenario('a kept baud starts the next flash; an unknown or unreadable one is ignored and a blocked store changes nothing', async function kept() {
    check((await flashed({ids: BRIDGES.ftdi, store: {[KEY + '0403:6001']: 460800}})).bauds === 'loader@115200 changeBaud@460800', 'a kept 460800 beats the family default');
    check((await flashed({store: {[KEY + '1a86:7523']: 777}})).bauds === 'loader@115200 changeBaud@460800', 'a baud nobody offers is ignored');
    const blocked = await flashed({noStorage: true});
    check(blocked.bauds === 'loader@115200 changeBaud@460800' && blocked.page.writes.length === 1, 'site data blocked: still flashes fast: ' + blocked.bauds);
  });
};
