#!/usr/bin/env node
// @req WEB-2
// @req WEB-3
// @req WEB-35
//
// What the flashing page has to do when the person, the browser or the board does not cooperate: the list that draws
// before any request answers, the board card's one install, the card that asks for the person, and a probe that is
// inconvenient (already talking, already stopped on a question, from before the handshake). A simulator that waits to
// be spoken to would pass all of this and would have passed the bug.

'use strict';
const {MERGED_BUILDS, wiped, blankAddresses} = require('./pageharness');
const {loadPage, loadSettled, detectPage, generatePage, fpSession, BOARDS_FIXTURE, API, partsTable} = require('./pageharness');   // namecheck: ok the harness's own exports
const {pressSend} = require('./pageanswer');

let fails = 0, checks = 0;
function check(ok, what) {
  checks++;
  if (!ok) { console.log('  FAIL  ' + what); fails++; }
}
function refusal(action) {
  try { action(); } catch (error) { return error.message; }
  return '';
}
async function scenario(name, fn) {
  process.stdout.write(name + '\n');
  try { await fn(); } catch (e) { fails++; console.log('  THREW ' + (e && e.stack || e)); }
}

// `node tools/test_page.js probefirst touch` runs those suites alone (the whole file is about ten minutes, too slow to
// iterate on); `core` names the groups written in this file. A filtered run says so and is never a green for the page.
const WANTED = process.argv.slice(2).filter(name => !name.startsWith('-'));
const JUDGES_EVERY_CARD = 'test_page_budget';   // it grades the cards every other suite reached, so a filtered run leaves it nothing to grade
const wanted = name => WANTED.length === 0 || (name !== JUDGES_EVERY_CARD && WANTED.some(pick => name === pick || name.endsWith('_' + pick)));
const group = async (name, run) => { if (wanted(name)) await run(); };   // a group written in this file; `core` names them all
const suite = async name => { if (wanted(name)) await require('./' + name)({check, scenario, PARTS, pick, loadSettled, generatePage, refusal}); };

// Every line the page wrote that could have been eaten by a question. `!sync` is the only one it may send on its own
// initiative, and `hello`, which Start detection asks before it decides whether to flash.
const unpromptedCommands = sim =>
  sim.sent.filter(line => line !== '!sync' && line !== '' && line !== 'hello');
// The bring-up console (log, command box, pin map, "just connect") is only in a page built with --debug (WEB-35).
const DEBUG = {debug: true};

// --------------------------------------------------------------------------
// The list (WEB-24, WEB-33, WEB-35) and the board card.

function picks(page) { return page.$('boardList').querySelectorAll('[data-pick]').concat(page.$('pickUnsupported').querySelectorAll('[data-pick]')); }
function sentSetups(sim) { return sim.sent.filter(l => l.indexOf('setup ') === 0); }
function pick(page, id) {
  const button = picks(page).find(x => x.dataset.pick === id);
  if (button) button.click();
  return !!button;
}
// The board's own line, as the update path sends it to the board that answered.
async function lineOf(page, id, chip = 'ESP32-S3') {
  pick(page, id);
  await page.install('panel', {chip});
  page.sim.say({t: 'panel', chip, version: '0.1.0', cfg: 'none', id: 'x', panel: '0x0'});
  await page.clock.advance(50);
  pressSend(page);
  await page.clock.advance(6000);
  return sentSetups(page.sim)[0] || '';
}

async function serviceScenarios() {
await scenario('the first list is drawn before any request answers, then revalidated by one request for the whole index (WEB-33)', async function firstDraw() {
  const cold = loadPage({probe: {mode: 'silent'}});   // nothing awaited: no request has been answered yet
  check(cold.boardRequests.length <= 1 && picks(cold).length === 0, 'a first visit has no board built in to draw: ' + picks(cold).length);
  await cold.ready;
  await new Promise(resolve => setImmediate(resolve));
  check(cold.boardRequests.length === 1 && cold.boardRequests[0].url === API + '/v1/boards?fields=index' && cold.boardRequests[0].method === 'GET',
        'one GET of the whole index: ' + cold.boardRequests.map(request => request.url));
  check(picks(cold).length > 20 && cold.$('pickNote').hidden === true, 'and the list grows with it');
  const kept = [...cold.store.entries()].find(([key]) => key === 'LumiLang:board-index');
  check(kept && JSON.parse(kept[1]).tag && !/"setup"/.test(kept[1]), 'the index is kept with its ETag, and no setup line: ' + (kept ? kept[1].slice(0, 80) : 'nothing'));
  const warm = loadPage({probe: {mode: 'silent'}, seedStore: {'LumiLang:board-index': JSON.parse(kept[1])}});
  check(picks(warm).length === picks(cold).length && warm.boardRequests.every(request => request.url.endsWith('fields=index')),
        'the next visit draws the kept index at once, before its one request answers: ' + picks(warm).length);
  warm.$('pickFilter').value = '480x480 s3';
  warm.$('pickFilter').fire('input');
  const ids = picks(warm).map(button => button.dataset.pick);
  check(ids.includes('esp32-4848s040c') && ids.every(id => BOARDS_FIXTURE.boards.find(card => card.id === id).w === 480),
        'every word must match, a size among them: ' + ids.join(' '));
  await warm.ready;
  await new Promise(resolve => setImmediate(resolve));
  check(warm.boardRequests.length === 1, 'and a search asks the service nothing: ' + warm.boardRequests.length);
});

await scenario('the filter chips and the empty search run in the browser, and an empty search leads to detection (WEB-35)', async function chips() {
  const page = await loadSettled({probe: {mode: 'silent'}});
  check(/ESP32-S3</.test(page.$('chipFilter').innerHTML) && !/\(\d+\)/.test(page.$('chipFilter').innerHTML), 'the chip filter names chips and counts no boards: ' + page.$('chipFilter').innerHTML.slice(0, 120));
  page.$('chipFilter').value = 'ESP32-C3';
  page.$('chipFilter').onchange();
  check(picks(page).every(button => BOARDS_FIXTURE.boards.find(card => card.id === button.dataset.pick).chip === 'ESP32-C3'), 'one chip at a time');
  page.$('chipFilter').value = '';
  page.click('roundChip');
  check(picks(page).length > 0 && picks(page).every(button => BOARDS_FIXTURE.boards.find(card => card.id === button.dataset.pick).shape === 'round') &&
        page.$('roundChip').getAttribute('aria-pressed') === 'true', 'Round shows round panels only');
  page.click('roundChip');
  page.$('pickFilter').value = 'no-such-board-anywhere';
  page.$('pickFilter').fire('input');
  check(/No board matches/.test(page.$('boardList').innerHTML), 'an empty search says so');
  page.click('detectEmpty');
  check(page.$('detectPanel').hidden === false && page.$('boardCard').hidden === true && page.$('cards').dataset.card === 'detect',
        'and its Detect my board opens the detect panel in one click');
  check(page.boardRequests.length === 1, 'all of it without a request');
});

await scenario('with the service down the page says so, counts, and lists no board (WEB-33)', async function pickerService() {
  const down = await loadSettled({probe: {mode: 'silent'}, boards: {state: {down: true}}, builds: ['probe-esp32s3.bin', 'panel-esp32s3.bin', 'panel-ota-esp32s3.bin', 'panel-esp32p4.bin']});
  check(down.$('pickNote').hidden === false && /did not answer/.test(down.$('pickNote').innerHTML) && /1 failed request /.test(down.$('pickNote').innerHTML),
        'said and counted: ' + down.$('pickNote').innerHTML);
  const ids = picks(down).map(button => button.dataset.pick);
  check(ids.length === 0, 'no board is built into the panel, so none is offered: ' + ids);
  check(/No board can be listed/.test(down.$('pickNote').innerHTML) && !/\d+ boards/.test(down.$('pickNote').innerHTML), 'and no count of boards: ' + down.$('pickNote').innerHTML);
  down.boards.state.down = false;
  down.click('serviceRetry');
  await new Promise(resolve => setImmediate(resolve));
  check(down.$('pickNote').hidden === true && picks(down).length > 20, 'the list returns with the service');
});

await scenario('a board’s line is one request, made when Install on this board is pressed (WEB-33)', async function pickerLine() {
  const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
  check(pick(page, 'esp32-4848s040c') && !page.boardRequests.some(request => request.method === 'POST'), 'opening the card asks for no line');
  await page.install('new');
  const posts = page.boardRequests.filter(request => request.method === 'POST');
  check(posts.length === 1 && posts[0].url === API + '/v1/boards/esp32-4848s040c/setup', 'one POST: ' + posts.map(request => request.url));
  const unreachable = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
  pick(unreachable, 'esp32-4848s040c');
  unreachable.boards.state.down = true;
  const written = await unreachable.install('new');
  check(!written && /board service did not answer/.test(unreachable.$('banner').innerHTML) && unreachable.$('serviceAgain'),
        'unreachable, nothing is written and the card says why, with Try again: ' + unreachable.$('banner').innerHTML);
});
}

async function pickerScenarios() {
await scenario('every element the script reaches for is in the page before the script runs, in both builds', async function elements() {
  for (const html of [generatePage(), generatePage(undefined, 'index.html', null, DEBUG)]) {
    const start = html.indexOf('<script>\n(() => {'), script = html.slice(start, html.indexOf('</script>', start));
    const before = new Set([...html.slice(0, start).matchAll(new RegExp('id="([\\w-]+)"', 'g'))].map(match => match[1]));
    const drawn = new Set([...script.matchAll(new RegExp('(?:id=\\\\?"|button\\(\')([\\w-]+)', 'g'))].map(match => match[1]));
    // Each of these is read only where it may be absent, and checked first.
    const optional = new Set(['linkNow', 'probeErase', 'fpLibNote']);
    const missing = [...new Set([...script.matchAll(new RegExp("\\$\\('([\\w-]+)'\\)", 'g'))].map(match => match[1]))]
      .filter(id => !before.has(id) && !drawn.has(id) && !optional.has(id));
    check(start > 0 && missing.length === 0, 'no element is looked up before it exists: ' + missing.join(' '));
  }
});

await scenario('the DMA guards reach NVS as the door stores them (HW-31)', async function dmaGuards() {
  const rows = NVS.panelcfg('id=x ctrl=ST7701 bus=rgb w=480 h=480 dw=16 sig=18,17,16,21,38 rgb=1,1,1,1,1,1,1,0 rgbrst=1 bb=4');
  const v = k => (rows.find(r => r[1] === k) || [])[3];
  check(v('rrst') === 1 && v('rbb') === 4, 'rgbrst=1 bb=4 is stored as rrst 1, rbb 4');
  const off = NVS.panelcfg('id=x bus=rgb w=480 h=480 sig=18,17,16,21,38 rgb=1,1,1,1,1,1,1,0');
  check(off.find(r => r[1] === 'rrst')[3] === 0 && off.find(r => r[1] === 'rbb')[3] === 0, 'and absent is off');
});

await scenario('the list holds every board on file, no photos, and the card says which it cannot drive', async function picker1() {
  const page = await loadSettled({probe: {mode: 'silent'}});
  const ids = picks(page).map(button => button.dataset.pick);
  for (const id of ['esp32-4848s040c', 'dis08070h', 'dlc35010r', 'm5dial', 'nm-epd-420',
                    'trmnl-og-75', 'waveshare-p4-7b', 'dis03024h']) {
    check(ids.includes(id), 'the list should hold ' + id + ': ' + JSON.stringify(ids));
  }
  const list = page.$('boardList').innerHTML;
  check(/480×480/.test(list) && /4″/.test(list), 'with its resolution and diagonal');
  check(!/<img/.test(list) && !list.includes('__probe'), 'no photos, and no detect entry among the boards');
  check(pick(page, 'dis03024h') && /no panel image/.test(page.$('boardNote').innerHTML) && page.$('installRow').hidden === true,
        'the 2.4″ board waits for its 4 MB class image, and offers nothing to flash until it is built (HW-40)');
  check(page.$('cardDetect'), 'and points to detection');
  check(pick(page, 'dis08070h') && /no panel image/.test(page.$('boardNote').innerHTML) && page.$('installRow').hidden === true,
        'the 7.0″ board waits for its 4 MB class image, never the chip’s 16 MB one (HW-40, HW-54)');
});

await scenario('the board card has the Install and Update buttons and Advanced closed; its line comes from the board file', async function picker2() {
  const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
  check(pick(page, 'esp32-4848s040c'), 'the board is in the list');
  const html = generatePage(PARTS);
  check(html.includes('<button class="btn ghost" id="installGo">Install on this board</button>') &&
        html.includes('<button class="btn" id="updateGo">Update the software only</button>') &&
        html.includes('<details id="advanced"><summary id="advancedHead">More</summary>'), 'the update and install buttons, the erasing one secondary, and More closed');
  check(/Untested/.test(page.$('boardNote').innerHTML),
        'an unverified board says so before anything is flashed');
  check(!/ispi=|setup /.test(page.$('boardPick').innerHTML), 'and the card shows no setup line');
  const line = await lineOf(page, 'esp32-4848s040c');
  check(line.indexOf('setup mac=C0:4E:30:00:8B:00 id=esp32-4848s040c ctrl=ST7701 bus=rgb w=480 h=480') === 0,
        'the update sends the line addressed to the board that answered: ' + line);
  check(/\bsig=18,17,16,21,38,-1,-1\b/.test(line) && /\brgb=12500000,8,50,10,8,20,10,0\b/.test(line)
        && /\bispi=39,48,47\b/.test(line) && /\btsda=19 tscl=45 tctrl=GT911\b/.test(line),
        'with pins, timing, init bus and touch from the board file: ' + line);
  check(!page.sim.sent.includes('run') && !/\b(ssid|pass)=/.test(line), 'no probe run, and no Wi-Fi field when none was typed (WEB-16): ' + line);
});

await scenario('the TRMNL e-paper kit’s line carries BUSY last', async function pickerEpd() {
  const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
  const line = await lineOf(page, 'trmnl-og-75');
  check(/ctrl=UC8179/.test(line) && /sig=7,9,-1,44,10,38,-1,4\b/.test(line), 'with BUSY as the eighth pin: ' + line);
});

await scenario('the e-paper boards’ keys travel last on their line and into NVS, in role order (HW-42)', async function pickerKeys() {
  const line = await lineOf(await loadSettled({probe: {mode: 'silent'}, builds: PARTS}), 'nm-epd-420');
  check(/ keys=45,0$/.test(line), 'USER 45 steps, BOOT 0 acts, after every other field: ' + line);
  const stored = key => (NVS.panelcfg(line.replace(new RegExp('^setup mac=\\S+ '), '')).find(row => row[1] === key) || [])[3];
  check(stored('k0') === 45 && stored('k1') === 0 && stored('k2') === -1, 'stored as k0 45, k1 0: ' + line);
  check(!/keys=/.test(await lineOf(await loadSettled({probe: {mode: 'silent'}, builds: PARTS}), 'dlc35010r')), 'a board without keys carries none');
  check(/ keys=2,3,5$/.test(await lineOf(await loadSettled({probe: {mode: 'silent'}, builds: PARTS}), 'trmnl-og-75')), 'TRMNL: K2, K3, K4 are previous, next, act');
});

await scenario('the wrong chip is refused before anything is written, in one sentence with a way on (WEB-35)', async function picker3() {
  const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
  pick(page, 'esp32-4848s040c');
  const written = await page.install('new', {chip: 'ESP32'});
  check(!written && page.writes.length === 0, 'nothing is written to an ESP32');
  check(/This board has an ESP32 chip; .* needs an ESP32-S3/.test(page.$('banner').innerHTML) && page.$('wrongDetect'),
        'the card says which chip it found and which it needs, with Detect it: ' + page.$('banner').innerHTML);
  check(sentSetups(page.sim).length === 0, 'and no line goes anywhere');
});
}

// --------------------------------------------------------------------------
// Install on this board (WEB-24, WEB-39): firmware, configuration and Wi-Fi in one ROM-loader session.

const fs = require('fs');
const path = require('path');
const NVS = require('./nvsimage');
const ROOT = path.resolve(__dirname, '..');
const PARTS = [{name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin'];
// Builds with no probe: nothing can test the board first, so Install writes the panel and NVS as before (WEB-24); the probe-first install is test_page_probefirst.js.
const LEGACY = PARTS.filter(build => build !== 'probe-esp32s3.bin');
const FLASH_ID = {4: 0x1640ef, 8: 0x1740ef, 16: 0x1840ef};
const PASS = 'not-a-real-pass-7Q';

// IDF's page format read back: written entries of every ACTIVE or FULL page, with every CRC checked.
function readNvs(b) {
  const dv = new DataView(b.buffer, b.byteOffset, b.byteLength), dec = new TextDecoder();
  const raw = {}, names = {};
  let bad = 0;
  for (let o = 0; o < b.length; o += 4096) {
    const st = dv.getUint32(o, true);
    if (st !== 0xFFFFFFFE && st !== 0xFFFFFFFC) continue;
    if (dv.getUint32(o + 28, true) !== NVS.crc32(b.subarray(o + 4, o + 28))) bad++;
    for (let i = 0; i < 126; i++) {
      if (((b[o + 32 + (i >> 2)] >> ((i & 3) * 2)) & 3) !== 2) continue;
      const at = o + 64 + i * 32, e = b.subarray(at, at + 32), c = new Uint8Array(28);
      c.set(e.subarray(0, 4)); c.set(e.subarray(8), 4);
      if (dv.getUint32(at + 4, true) !== NVS.crc32(c)) bad++;
      const key = dec.decode(e.subarray(8, 24)).replace(/\0[\s\S]*$/, '');
      let v = {0x01: () => e[24], 0x04: () => dv.getUint32(at + 24, true), 0x14: () => dv.getInt32(at + 24, true)}[e[1]];
      v = v ? v() : null;
      if (e[1] === 0x21) {
        const d = b.subarray(at + 32, at + 32 + dv.getUint16(at + 24, true));
        if (dv.getUint32(at + 28, true) !== NVS.crc32(d)) bad++;
        v = dec.decode(d.subarray(0, d.length - 1));
        i += e[2] - 1;
      }
      if (e[0] === 0) names[v] = key; else raw[e[0] + '/' + key] = v;
    }
  }
  const entries = {};
  for (const k in raw) entries[names[k.split('/')[0]] + '/' + k.split('/')[1]] = raw[k];
  return {entries, bad};
}

// What panel_config_store writes, typed as the per-key layout: the rows of panel_config.c's field table, a list as
// many numbered keys as panel.h gives its array. A VARIANT row (epd, epdopt) is written only with an e-paper option,
// as the page does, so a line without one has none.
function storedKeys() {
  const c = fs.readFileSync(path.join(ROOT, 'panel', 'main', 'panel_config.c'), 'utf8');
  const header = fs.readFileSync(path.join(ROOT, 'panel', 'main', 'panel.h'), 'utf8');
  const table = c.slice(c.indexOf('static const field_t FIELDS[] = {'), c.indexOf('#define FIELD_COUNT'));
  const out = [];
  const types = {NUMBER: 'i32', FLAG: 'u8', TEXT: 'string'};
  for (const match of table.matchAll(new RegExp(String.raw`ROW_(NUMBER|FLAG|TEXT|LIST)\("(\w+)", ([\w.]+)`, 'g'))) {
    if (match[1] !== 'LIST') { out.push(match[2] + ':' + types[match[1]]); continue; }
    const size = header.match(new RegExp('\\bint\\s+' + match[3] + '\\[(\\d+)\\]'));
    for (let item = 0; item < (size ? +size[1] : 0); item++) out.push(match[2] + item + ':i32');
  }
  return out;
}

// The schema's own words: flags bit 1 hsync idles low, 2 vsync idles low, 4 DE idles high, 8 pclk inverted.
function rgbFlagsByName(line) {
  for (const [flags, key] of [[1, 'rhsl'], [2, 'rvsl'], [4, 'rdeh'], [8, 'rpn']]) {
    const set = NVS.panelcfg(line.replace('10,8,20,10,0', '10,8,20,10,' + flags)).filter(([, name, , value]) => ['rhsl', 'rvsl', 'rdeh', 'rpn'].includes(name) && value).map(([, name]) => name);
    check(set.join() === key, 'rgb flags ' + flags + ' set ' + key + ' and nothing else: ' + set);
  }
}
async function nvsScenarios() {
await scenario('the NVS image is the bytes nvs_partition_gen writes, and reads back', async function nvs1() {
  const rows = [];
  let ns = null;
  for (const l of fs.readFileSync(path.join(ROOT, 'tools/testdata/nvs-fixture.csv'), 'utf8').trim().split('\n').slice(1)) {
    const [k, t, e, v] = l.split(',');
    if (t === 'namespace') ns = k; else rows.push([ns, k, e, e === 'string' ? v : +v]);
  }
  const want = fs.readFileSync(path.join(ROOT, 'tools/testdata/nvs-fixture.bin'));
  check(Buffer.compare(Buffer.from(NVS.image(rows, want.length)), want) === 0,
        'byte for byte what ESP-IDF made from nvs-fixture.csv');
  rows[1][3] = 'flash-must-not-erase-mf';
  check(Buffer.compare(Buffer.from(NVS.image(rows, want.length)), want) !== 0, 'and one changed byte is seen');
  const r = readNvs(want);
  check(r.bad === 0 && r.entries['wifi/ssid'] === 'THIS-IS-A-TEST-FIXTURE' && r.entries['panelcfg/w'] === 480,
        'the reader below reads ESP-IDF’s own image: ' + JSON.stringify(r));
  const keys = storedKeys();
  const line = 'id=esp32-4848s040c ctrl=ST7701 bus=rgb w=480 h=480 dw=16 sig=18,17,16,21,38,-1,-1 ' +
               'rgb=12500000,8,50,10,8,20,10,0 ispi=39,48,47 tsda=19 tscl=45 tctrl=GT911 shape=rect';
  const got = NVS.panelcfg(line).map(([, k, t]) => k + ':' + t);
  check(keys.length > 60 && JSON.stringify([...got].sort()) === JSON.stringify([...keys].sort()),
        'panelcfg is every key panel_config_store writes, in its type, from the schema: ' +
        JSON.stringify(got.filter(key => !keys.includes(key)).concat(keys.filter(key => !got.includes(key)))));
  rgbFlagsByName(line);
  let refused = '';
  try { NVS.panelcfg('id=x w=0 h=0'); } catch (e) { refused = e.message; }
  check(/does not describe a panel/.test(refused), 'and a line that is not a panel is refused');
  const power = text => (NVS.panelcfg(line + ' pwr=' + text).find(row => row[1] === 'pwr') || [])[3];   // @req HW-83
  check(power('15:1,48:0') === '15:1,48:0' && ['15:2', '49:1', '15:1,15:0', '015:1', '1:1,2:1,3:1,4:1,5:1', '15:1,']
        .every(text => power(text) === ''), 'pwr is written in the form the panel parses, and nothing else');
  const tab5 = 'id=m5stack-tab5 ctrl=ST7123 bus=dsi w=720 h=1280 sig=-1,22 rgb=70000000,2,40,40,2,8,220,0 dsi=2,1000,3,2500 ' +
               'exp=PI4IOE5V6408 expa=67 expbus=31,32 expio=-1,4,-1,5,-1,-1,-1 expup=2 exhold=0x44:0:1 sdio=12,13,11,10,9,8,15';
  const row = (text, key) => (NVS.panelcfg(text).find(stored => stored[1] === key) || [])[3];   // @req HW-67 @req HW-88
  check(row(tab5, 'exhold') === '0x44:0:1' && row(tab5, 'sdio0') === 12 && row(tab5, 'sdio6') === 15 && row(tab5, 'exup') === 2,
        'a DSI line without a reset pin is a panel, and its holds, pull-up releases and SDIO pins are written');
  check(['0x44:16:1', '0x07:0:1', '0x44:0:1,0x44:0:0', '44:0:1'].every(text => row(tab5.replace('0x44:0:1', text), 'exhold') === ''),
        'exhold is written in the form the panel parses, and nothing else');
  const charge = text => row(`${tab5} chg=${text}`, 'chg');   // @req HW-186
  check(charge('0x44:7:1,0x44:5:0') === '0x44:7:1,0x44:5:0' && ['0x44:16:1', '0x44:7:1,0x44:7:0', '44:7:1'].every(text => charge(text) === '') && row(tab5, 'chg') === '',
        'chg is written in the form the panel parses, and nothing else');
  const parts = 'rx8130:touch:0x32:-,ina226:touch:0x41:-:5000:1:2';   // @req HW-172 @req DEV-43
  check(row(`${tab5} part=${parts}`, 'part') === parts, 'part is written with a clock beside the power monitor');
  check(['rx8130:touch:0x32:-,pcf85063:touch:0x51:-', 'rx8130:touch:0x41:-,ina226:touch:0x41:-:5000:1:2', 'ina226:touch:0x51:-:5000:1:2,pcf8563:touch:0X51:-',
    'rx8130:touch:0x32:-:1'].every(text => row(`${tab5} part=${text}`, 'part') === ''), 'and two clocks, a bus address twice or a clock with a value is not');
  const sensed = 'ina226:touch:0x41:-:5000:1:2,veml7700:touch:0x10:-';   // @req DEV-51
  check(row(`${tab5} part=${sensed}`, 'part') === sensed, 'part is written with a light sensor beside the power monitor');
  check(['veml7700:touch:0x10:-,veml7700:touch:0x11:-', 'veml7700:touch:0x32:-,rx8130:touch:0x32:-', 'veml7700:touch:0x10:-:1'].every(text => row(`${tab5} part=${text}`, 'part') === ''),
        'and two light sensors, a bus address twice or a light sensor with a value is not');
  const ownBus = 'ina226:touch:0x41:-:5000:1:2,veml7700:19.20:0x41:-';
  check(row(`${tab5} part=${ownBus}`, 'part') === ownBus, 'part is written with a light sensor on a bus of its own pins, at an address the touch pair also has');
  check(['veml7700:19.19:0x10:-', 'veml7700:19.49:0x10:-', 'veml7700:19:0x10:-', 'veml7700:19.20:0x10:-,rx8130:19.20:0x10:-'].every(text => row(`${tab5} part=${text}`, 'part') === ''),
        'and one pin for both lines, a pin past 48, half a pair or a bus address twice on that bus is not');
  check(['veml7701', 'VEML7700', 'tmp102'].every(name => /does not drive/.test(refusal(() => NVS.panelcfg(`${tab5} part=${name}:touch:0x10:-`)))),
        'a part name the panel does not know is refused, not dropped');
  check(!('wifi' in NVS) && !JSON.stringify(NVS.panelcfg(`${tab5} ssid=Net pass=secret`)).includes('secret'),
        'and no helper writes a credential into an image at all (WEB-57): the network is asked after the screen test');
});
}

// What boardnvs.py writes for a board: its sealed `setup` line, and its NVS rows [key, type, value] from --csv.
function boardnvs(id, flag) {
  return require('child_process').execFileSync('python3', [path.join(ROOT, 'tools', 'boardnvs.py'), id, flag], {encoding: 'utf8'}).trim();
}
function boardnvsRows(id) {
  return boardnvs(id, '--csv').split('\n').slice(2).map(row => {
    const [key, , type, ...rest] = row.split(','), text = rest.join(',');
    return [key, type, type === 'string' ? (text.startsWith('"') ? text.slice(1, -1) : text) : +text];
  });
}

function checkBoardImage(id) {
  const line = boardnvs(id, '--line').replace(/^setup /, '');
  check(/^len=\d+ id=/.test(line), id + ': the terminal line is sealed: ' + line.slice(0, 40));
  const stored = readNvs(NVS.image(NVS.panelcfg(line), 0x6000)), at = key => stored.entries['panelcfg/' + key];
  const differ = boardnvsRows(id).filter(([key, , value]) => at(key) !== value).map(row => row[0]);
  check(stored.bad === 0 && differ.length === 0, id + ': the page image holds every row boardnvs.py writes: ' + differ);
  check([0, 1, 2, 3, 4, 5, 6].every(pin => at('sdio' + pin) >= 0), id + ': all seven SDIO pins are stored');
  check(at('dmm') > 0 && (at('wmm') > 0) === (at('hmm') > 0) && (at('wmm') === 0 || at('dmm') === Math.round(Math.hypot(at('wmm'), at('hmm')))),
        id + ': the size is stored, dmm whole when the panel states its area: ' + [at('wmm'), at('hmm'), at('dmm')]);
  const refusal = text => { try { NVS.panelcfg(text); } catch (error) { return error.message; } return ''; };
  check(/"bogus"/.test(refusal(line.replace(/^len=\d+ /, '') + ' bogus=1')), id + ': a key the schema lacks is refused by name');
  check(/cut short/.test(refusal(line.replace(/^len=\d+/, 'len=7'))), id + ': a line whose len= does not hold is refused');
}

async function nvsSchemaScenarios() {
  await scenario('the NVS image carries the SDIO pins and the size of the Tab5 and a Waveshare P4, the rows boardnvs.py writes (HW-149)', async function nvsSchema() {
    for (const id of ['m5stack-tab5', 'waveshare-p4-7b']) checkBoardImage(id);
  });
}

async function oneGoScenarios() {

await scenario('Install on this board writes firmware and configuration in one ROM-loader session, and no credential', async function nvs2() {
  const page = await loadSettled({probe: {mode: 'silent'}, builds: LEGACY, rom: {flashId: FLASH_ID[16]}});
  pick(page, 'esp32-4848s040c');
  const base = JSON.parse(page.files.get('install-esp32-4848s040c.json'));
  check(JSON.stringify(base.builds[0].nvs) === JSON.stringify({offset: 0x9000, size: 0x6000}),
        'the board’s manifest names its nvs partition from the build’s own table: ' + JSON.stringify(base.builds[0].nvs));
  check(base.builds[0].parts.every(part => part.offset + 1 <= 0x9000 || part.offset >= 0xf000), 'and its own parts, the update, write nothing there');
  const written = await page.install('new');
  const blanks = blankAddresses(written), addresses = written.addresses.filter(address => !blanks.includes(address));
  check(wiped(written) && written.eraseAll === false, 'the old data is cleared without a whole-chip erase (WEB-39): ' + blanks.map(address => address.toString(16)));
  check(JSON.stringify(addresses.slice(0, -1)) === JSON.stringify(base.builds[0].parts.map(part => part.offset)) &&
        addresses[addresses.length - 1] === 0x9000,
        'bootloader, partition table, otadata and app as published, then NVS at 0x9000: ' + written.addresses.map(address => address.toString(16)));
  const image = written.files.get(0x9000), nvs = readNvs(image);
  check(image.length === 0x6000 && nvs.bad === 0, 'a whole nvs partition, every CRC sound');
  check(nvs.entries['panelcfg/id'] === 'esp32-4848s040c' && nvs.entries['panelcfg/rpclk'] === 12500000 &&
        nvs.entries['panelcfg/ics'] === 39 && nvs.entries['panelcfg/tctrl'] === 'GT911',
        'carrying the board file’s configuration: ' + JSON.stringify(nvs.entries).slice(0, 200));
  check(!('wifi/ssid' in nvs.entries) && !('wifi/pass' in nvs.entries), 'and no credential at all (WEB-57): the network is asked after the screen test');
  const kept = [...page.store.values(), ...page.session.values(), ...page.consoleLines, page.screen(), ...page.sim.sent].join('\n');
  check(kept.indexOf(PASS) < 0, 'the password is in no storage, console line, log or serial line');
  page.sim.say({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored',
             id: 'esp32-4848s040c', panel: '480x480', wifi: true});
  await page.clock.advance(6000);
  check(sentSetups(page.sim).length === 0 && /Wi-Fi stored/.test(page.$('sendBox').innerHTML),
        'the board comes up configured and nothing is sent: ' + page.$('sendBox').innerHTML);
});

}

async function measuredScenarios() {
await scenario('the measured flash and PSRAM pick the image, never an assumed 4 MB (WEB-39)', async function measured() {
  const at = async (rom, id = 'esp32-4848s040c') => {
    const page = await loadSettled({probe: {mode: 'silent'}, builds: LEGACY, rom});
    pick(page, id);
    const written = await page.install('new');
    return {written, said: page.$('installSaid').textContent};
  };
  const sixteen = await at({flashId: FLASH_ID[16], psramCap: 1});
  check(sixteen.written.addresses.includes(0x20000) && /16 MB of flash, oct PSRAM: wrote the 16 MB panel image/.test(sixteen.said),
        'a 16 MB S3 with octal PSRAM gets the 16 MB image: ' + sixteen.said);
  const four = await at({flashId: FLASH_ID[4]});
  check(four.written.addresses.includes(0x10000) && !four.written.addresses.includes(0x20000) && /4 MB panel image/.test(four.said),
        'a board whose flash measures 4 MB gets the 4 MB class, whatever its file says: ' + four.said);
  const fused = await at({flashId: FLASH_ID[16], flashCap: 2});
  check(fused.written.addresses.includes(0x10000), 'the eFuse’s smaller size wins over the flash ID');
  const QUAD = LEGACY.concat([{name: 'panel-esp32s3-4mb-quad', chain: true}]);
  const imageOf = async (rom, id) => {
    const page = await loadSettled({probe: {mode: 'silent'}, builds: QUAD, rom});
    pick(page, id);
    await page.install('new');
    return page.parts.filter(part => part.endsWith('/panel.bin')).join();
  };
  check((await imageOf({flashId: FLASH_ID[16], psramCap: 2}, 'esp32-4848s040c')).includes('panel-esp32s3-4mb-quad/'),
        'the eFuse saying quad PSRAM gets the quad image, whatever the flash (HW-94)');
  check((await imageOf({flashId: FLASH_ID[16], psramCap: 1}, 'esp32-4848s040c')).includes('panel-esp32s3/'), 'and octal the octal one');
  check((await imageOf({flashId: FLASH_ID[16], psramCap: 0}, 'm5dial')).includes('panel-esp32s3-4mb-quad/'),
        'an eFuse that names no PSRAM leaves it to the board file\u2019s stated class');
  // @req HW-208 - the P4's revision picks its image: one built for rev 1 does not boot rev 3, nor the reverse.
  const revisionBuilds = [{name: 'panel-esp32p4', csv: 'panel/partitions.esp32p4.csv'}, {name: 'panel-esp32p4-rev3', csv: 'panel/partitions.esp32p4.csv'}];
  const revisionImage = async revision => {
    const page = await loadSettled({probe: {mode: 'silent'}, builds: revisionBuilds, rom: {chip: 'ESP32-P4', flashId: FLASH_ID[16], revision}});
    pick(page, 'waveshare-p4-7b');
    const written = await page.install('new', {chip: 'ESP32-P4'});
    return (written ? '' : 'nothing written ') + page.parts.filter(part => part.endsWith('/panel.bin')).join();
  };
  const [rev3, rev1, unread] = [await revisionImage(301), await revisionImage(103), await revisionImage(undefined)];
  check(/^firmware/.test(rev3) && rev3.includes('panel-esp32p4-rev3/') && [rev1, unread].every(parts => /^firmware/.test(parts) && !parts.includes('panel-esp32p4-rev3/')),
        'a rev 3.1 P4 gets the rev 3 image, a rev 1.3 one and an unread one the P4\u2019s own: ' + [rev3, rev1, unread].join(' | '));
  const unknown = await at({flashId: 0xffffff});
  check(unknown.written.addresses.includes(0x20000) && /unknown size/.test(unknown.said), 'nothing measured: the board file’s own build: ' + unknown.said);
});

}

async function updateScenarios() {
await scenario('Update the software only writes no NVS, erases nothing, and still hands the configuration over', async function nvs3() {
  const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
  pick(page, 'esp32-4848s040c');
  const written = await page.install('panel');
  check(written && written.eraseAll === false && written.addresses.join() === [0xf000, 0x20000].join(), 'otadata and the application only, nothing erased');
  page.sim.say({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '0x0'});
  await page.clock.advance(50);
  pressSend(page);
  await page.clock.advance(6000);
  check(sentSetups(page.sim).length === 1, 'and the settings are sent to the board as before');
});

await scenario('a build that encrypts flash, or a merged one, installs nothing with settings and says why', async function nvs4() {
  for (const [builds, why] of [[[{name: 'panel-esp32s3', encrypted: true}, 'panel-ota-esp32s3.bin'], /encrypts its flash/],
                               [MERGED_BUILDS, /one merged image/]]) {
    const page = await loadSettled({probe: {mode: 'silent'}, builds});
    pick(page, 'esp32-4848s040c');
    const written = await page.install('new');
    check(!written && why.test(page.$('banner').innerHTML) && /Nothing was written/.test(page.$('banner').innerHTML), 'says why: ' + page.$('banner').innerHTML);
  }
});

}

async function refusalScenarios() {
const SAID = {
  'en-US': {missing: /The flasher did not load\./, small: /Nothing was written\. No panel image of this chip fits 2 MB of flash\./, safe: /This board is in safe mode\./},
  'de-DE': {missing: /Der Flasher wurde nicht geladen\./, small: /Auf 2 MB Flash passt kein Panel-Image dieses Chips\./, safe: /Dieses Board ist im abgesicherten Modus\./},
};
for (const [language, said] of Object.entries(SAID)) {
  // @req WEB-35
  await scenario('no flasher loaded, a flash no image fits and a probe in safe mode each stop on a card that says why, and nothing is written (WEB-35, ' + language + ')', async function refusals() {
    const unloaded = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: null, lang: language});
    pick(unloaded, 'esp32-4848s040c');
    await unloaded.install('new');
    check(said.missing.test(unloaded.$('banner').textContent) && unloaded.writes.length === 0 && unloaded.chooser.calls === 0,
          'no esptool-js: said before a port is asked: ' + unloaded.$('banner').textContent);
    const small = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {flashId: 0x1540ef}, lang: language});
    pick(small, 'esp32-4848s040c');
    await small.install('new');
    check(said.small.test(small.$('banner').textContent) && small.writes.length === 0, 'a 2 MB flash: named, nothing written: ' + small.$('banner').textContent);
    const safe = await detectPage({probe: {mode: 'boot-report'}, lang: language});
    safe.sim.state = function safeState() { this.say({t: 'state', phase: 'idle', asking: null, safe_mode: true, cmd: 'run'}); };
    await safe.install('probe');
    await safe.clock.advance(5000);
    check(said.safe.test(safe.$('banner').textContent) && safe.$('cards').dataset.card === 'detect' && !safe.sim.sent.some(line => /^(fingerprint|run|step|setup)\b/.test(line)),
          'Start detection on a probe in safe mode: the card stays and nothing is driven: ' + safe.$('banner').textContent + ' | ' + safe.sim.sent.join(','));
  });
}
// @req WEB-79
await scenario('a board whose flash holds another layout is told before the write that installing erases what it runs, and Not this board writes nothing (WEB-79)', async function foreign() {
  const other = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {manualGate: true, table: partsTable('panel/partitions.qemu.csv')}});
  pick(other, 'esp32-4848s040c');
  await other.install('new');
  check(/Its current software is not this panel software and cannot be brought back/.test(other.$('banner').textContent) && other.writes.length === 0,
        'the erase is said at the question, before any write: ' + other.$('banner').textContent.slice(0, 200));
  other.click('flashNot');
  await other.clock.advance(3000);
  check(other.writes.length === 0, 'Not this board writes nothing: ' + other.writes.length);
  const own = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {manualGate: true}});
  pick(own, 'esp32-4848s040c');
  await own.install('new');
  check(!/not this panel software/.test(own.$('banner').textContent), 'the board’s own layout is not called foreign: ' + own.$('banner').textContent.slice(0, 200));
});
}

async function failureScenarios() {
await scenario('each way a write fails is one card with a way on: no port, port busy, a silent chip, a broken write (WEB-35)', async function failures() {
  const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
  pick(page, 'esp32-4848s040c');
  const refuse = name => { page.chooser.refuse = name; };
  refuse('NotFoundError');
  check(!(await page.install('new')) && /No port was chosen/.test(page.$('banner').innerHTML) && page.$('portAgain') && page.$('portEmpty'),
        'a dismissed chooser: Choose the port, and the list was empty: ' + page.$('banner').innerHTML);
  page.click('portEmpty');
  check(/USB cable that carries data/.test(page.$('banner').innerHTML) && page.$('pluggedIn'), 'an empty list: plug in, with a data cable');
  refuse('SecurityError');
  await page.install('new');
  check(/may not use USB ports here/.test(page.$('banner').innerHTML), 'serial blocked by the page around it');
  refuse(null);
  const silent = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {unreachable: true}});
  pick(silent, 'esp32-4848s040c');
  await silent.install('new');
  check(/Hold BOOT on the board, tap RESET, then let go of BOOT/.test(silent.$('banner').innerHTML) && silent.$('noBoot'),
        'a chip that stays silent: BOOT first, with the fallback for a board without the button');
  silent.click('bootDone');
  await silent.clock.advance(3000);
  check(/The chip did not answer/.test(silent.$('banner').innerHTML) && silent.writes.length === 0, 'and silent again, said as that');
  const broken = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {failAt: 2}});
  pick(broken, 'esp32-4848s040c');
  await broken.install('new');
  check(/Writing stopped at \d+ %/.test(broken.$('banner').innerHTML) && broken.$('writeAgain'), 'a write that breaks says where: ' + broken.$('banner').innerHTML);
  const busy = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {busy: true}});
  pick(busy, 'esp32-4848s040c');
  await busy.install('new');
  check(/Another program is using this port/.test(busy.$('banner').innerHTML) && busy.$('busyAgain'), 'a port another program holds');
});

// @req WEB-39 @req WEB-35
await scenario('a write that dies before its first block leaves the stub running; Try again writes with it on the same port, and the card says so in both languages', async function stubLeft() {
  const stub = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, seedStore: {'LumiLang:flash-baud:1a86:7523': 115200}, rom: {stubOutlives: true}});
  pick(stub, 'esp32-4848s040c');
  await stub.install('new');
  const card = stub.$('banner').textContent;
  check(/^The write failed at the start\. Timed out waiting for packet header\. Hold BOOT, press RESET, release BOOT, then press Try again\./.test(card) && stub.$('writeAgain'), card);
  stub.click('writeAgain');
  await stub.clock.advance(30000);
  check(stub.writes.length === 2 && !/first block|Writing stopped|Try again/.test(stub.$('banner').textContent) && stub.chooser.calls === 1,
        'the retry wrote: ' + stub.writes.length + ' writes, ' + stub.chooser.calls + ' choosers, ' + stub.$('banner').textContent);
  const german = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, lang: 'de-DE', seedStore: {'LumiLang:flash-baud:1a86:7523': 115200}, rom: {stubOutlives: true}});
  pick(german, 'esp32-4848s040c');
  await german.install('new');
  const text = german.$('banner').textContent;
  check(/^Das Schreiben ist am Anfang ausgefallen\. Timed out waiting for packet header\. Halte BOOT.*„Noch einmal versuchen“\./.test(text)
        && /id="writeAgain">Noch einmal versuchen</.test(german.$('banner').innerHTML), text);
});

await scenario('a chip that answered is not a silent chip, a cable pulled mid-write has its own card, and Try again finds the replugged port (WEB-35)', async function lostCable() {
  const verify = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {failAt: 1, failError: new Error('Unable to verify flash chip connection (Invalid response)')}});
  pick(verify, 'esp32-4848s040c');
  await verify.install('new');
  check(!/Hold BOOT on the board, tap RESET|did not answer/.test(verify.$('banner').textContent) && /Writing stopped at \d+ %\. Unable to verify flash chip connection \(Invalid response\)\. The board may be incomplete/.test(verify.$('banner').textContent),
        verify.$('banner').textContent);
  const lost = await loadSettled({probe: {mode: 'silent'}, builds: PARTS, rom: {failAt: 1, failError: Object.assign(new Error('The device has been lost.'), {name: 'NetworkError'})}});
  pick(lost, 'esp32-4848s040c');
  await lost.install('new');
  await lost.unplug();
  check(/^The cable or USB connection was lost during the write\. The board may be only partly written/.test(lost.$('banner').textContent) && /id="writeAgain"/.test(lost.$('banner').innerHTML) && !/busyAgain/.test(lost.$('banner').innerHTML), lost.$('banner').textContent);
  await lost.replug();
  Object.assign(lost.rom, {failAt: undefined, failError: undefined});
  lost.click('writeAgain');
  await lost.clock.advance(30000);
  check(lost.writes.length === 2 && lost.chooser.calls === 1, 'the replugged port is taken without the chooser: ' + lost.writes.length + ' writes, ' + lost.chooser.calls + ' choosers');
});

await scenario('Chrome’s local network question is said while it asks, and a refusal says where to allow it (WEB-35)', async function localNetwork() {
  const asking = await loadSettled({probe: {mode: 'silent'}, boards: {state: {delay: 3000}}, permission: 'prompt'});
  for (const id of ['boardCard', 'detectPanel']) asking.$(id).hidden = true;   // the markup's `hidden`, which this DOM does not read
  await asking.clock.advance(1600);
  check(/Choose Allow/.test(asking.$('banner').innerHTML), 'while the request waits: ' + asking.$('banner').innerHTML);
  await asking.clock.advance(3000);
  check(asking.$('banner').hidden === true, 'and gone once it answered');
  check(asking.$('cards').dataset.card === 'select', 'and the list is back, not an empty card: ' + asking.$('cards').dataset.card);
  const blocked = await loadSettled({probe: {mode: 'silent'}, boards: {state: {down: true}}, permission: 'denied'});
  check(/set Local network access to Allow/.test(blocked.$('banner').innerHTML), blocked.$('banner').innerHTML);
});
}

// @req WEB-30 @req HW-73: the owner's opt-out, verbatim, and the install put on trial.
const SHARE = 'After the screen test your settings are shared, whether they worked or not, so that others with the same board can benefit. Tick this box if you don’t want to share yours. They never contain your Wi-Fi, broker login, MAC or IP address.';
const SHARE_GERMAN = 'Nach dem Bildschirmtest werden deine Einstellungen geteilt, ob sie funktioniert haben oder nicht, damit andere mit demselben Board davon profitieren. Setze den Haken, wenn du deine nicht teilen möchtest. WLAN, Broker-Zugang, MAC- und IP-Adresse sind nie dabei.';
async function nvsAfter(tick, box, rom) {
  const page = await loadSettled({probe: {mode: 'silent'}, builds: LEGACY, rom});
  pick(page, 'esp32-4848s040c');
  page.$(box).checked = tick;
  const written = await page.install('new');
  return {page, r: readNvs(written.files.get(0x9000))};
}
async function lineAfter(tick, box) {
  const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
  pick(page, 'esp32-4848s040c');
  page.$(box).checked = tick;
  await page.install('panel');
  page.sim.say({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '0x0'});
  await page.clock.advance(50);
  pressSend(page);
  await page.clock.advance(6000);
  return {page, line: sentSetups(page.sim)[0] || ''};
}
// Which browser can install: a computer's other browser is asked to switch, a phone is told it is not supported (WEB-35).
async function browserScenarios() {
await scenario('a browser without Web Serial gets one card naming Chrome or Edge, asking to switch, and the address to copy (WEB-35)', async function browser() {
  const page = await loadSettled({probe: {mode: 'silent'}, noSerial: true});
  check(/Installing works in Chrome and Edge on a computer\..*Please open this page in Chrome or Edge\./.test(page.$('banner').innerHTML) && page.$('copyAddress'), page.$('banner').innerHTML);
  page.click('copyAddress');
  await page.clock.advance(1);
  check(page.copied().length === 1, 'the address is copied');
});

// Android's Chrome may name Web Serial and still writes no board; an iPhone names none. Either is told phones are not supported, and is
// neither sent to another browser nor offered the address to hand on (owner 2026-12-27).
await scenario('a phone is told phones and tablets are not supported, with no advice to switch browsers and nothing to copy (WEB-35)', async function phone() {
  for (const [name, opts] of [['Android Chrome', {userAgent: 'Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/143.0.0.0 Mobile Safari/537.36'}],
                              ['iPhone Safari', {noSerial: true, userAgent: 'Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.2 Mobile/15E148 Safari/604.1'}]]) {
    const page = await loadSettled({probe: {mode: 'silent'}, ...opts});
    const said = page.$('banner').innerHTML;
    check(/Phones and tablets are not supported\..*a computer with Chrome or Edge/.test(said), name + ': ' + said);
    check(!/Please open this page|This browser|copyAddress/.test(said), name + ': no advice to switch browsers and no address to copy: ' + said);
  }
});
}

async function shareScenarios() {
await scenario('the opt-out box carries the agreed words verbatim, unticked, inside Advanced (WEB-30)', async function share1() {
  const html = generatePage(), page = loadPage({probe: {mode: 'silent'}, html});
  check(html.includes('<label><input type="checkbox" id="shareOff"> <span id="shareOffText">' + SHARE + '</span></label>'), 'the label, word for word, beside an unticked box');
  check(html.indexOf('id="shareOff"') > html.indexOf('<details id="advanced">') && html.indexOf('id="shareOff"') < html.indexOf('</details>', html.indexOf('<details id="advanced">')),
        'in the board card’s Advanced section');
  check(require('./i18n/fingerprint.de.json')['share.off'] === SHARE_GERMAN, 'and its German label, word for word');
  check(page.$('shareOff').checked !== true, 'unticked: sharing is on by default');
});

await scenario('a new install puts the configuration on trial; ticked, it also writes prefs/share 0 (HW-73, WEB-30)', async function share2() {
  const off = (await nvsAfter(false, 'shareOff')).r, on = (await nvsAfter(true, 'shareOff')).r;
  check(off.entries['setuprvt/pend'] === 1 && off.entries['setuprvt/boots'] === 0 && off.entries['setuprvt/src'] === 'page',
        'the configuration is on trial at its first boot: ' + JSON.stringify(off.entries).slice(0, 120));
  check(!('prefs/share' in off.entries), 'unticked writes no share key: absent is sharing on');
  check(on.bad === 0 && on.entries['prefs/share'] === 0 && on.entries['panelcfg/id'] === 'esp32-4848s040c', 'ticked writes prefs/share 0');
});

await scenario('an update with the box ticked sends share=0 with the setup line, and nothing without it', async function share3() {
  for (const tick of [false, true]) {
    const {page, line} = await lineAfter(tick, 'shareOff');
    check(line.split(' ').includes('share=0') === tick && line.indexOf('setup mac=C0:4E:30:00:8B:00 id=esp32-4848s040c') === 0,
          (tick ? 'ticked' : 'unticked') + ': ' + line.slice(-40));
    check(page.sim.sent.includes('screen share 0') === tick, 'and ' + (tick ? '' : 'no ') + '`screen share 0` to a panel already set up');
  }
});
}

async function skipNvsScenarios() {
await scenario('"Skip board identification" unticked writes nothing about the fingerprint, ticked writes fp/state skipped (HW-51)', async function skip1() {
  const off = await nvsAfter(false, 'skipIdent'), on = await nvsAfter(true, 'skipIdent');
  check(!Object.keys(off.r.entries).some(k => k.startsWith('fp/')), 'unticked, no fp key: ' + Object.keys(off.r.entries).filter(k => k.startsWith('fp')));
  check(on.r.bad === 0 && on.r.entries['fp/state'] === 'skipped' && on.r.entries['panelcfg/id'] === 'esp32-4848s040c',
        'ticked, fp/state is "skipped" beside the configuration, every CRC sound: ' + JSON.stringify(on.r.entries['fp/state']));
  check(JSON.stringify(NVS.fp(true)) === '[["fp","state","string","skipped"]]' && NVS.fp(false).length === 0, 'and nothing else is written');
  on.page.sim.say({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored',
                id: 'esp32-4848s040c', panel: '480x480', wifi: false});
  await on.page.clock.advance(6000);
  check(sentSetups(on.page.sim).length === 0, 'a new install still sends no setup line');
});

await scenario('an update with "Skip board identification" ticked sends fp=skipped on the setup line', async function skip2() {
  for (const tick of [false, true]) {
    const {line} = await lineAfter(tick, 'skipIdent');
    check(line.split(' ').includes('fp=skipped') === tick && line.indexOf('setup mac=C0:4E:30:00:8B:00 id=esp32-4848s040c') === 0,
          (tick ? 'ticked' : 'unticked') + ': ' + line.slice(0, 120));
    const rows = NVS.panelcfg(line.replace('setup ', ''));
    check(rows.length > 40 && !rows.some(r => r[0] === 'fp'), 'the door-side parse of the line still reads every panelcfg key');
  }
});
}

(async () => {
await scenario('a probe that started on its own and is already mid-question is reset, never joined (DEC-158)', async () => {
  // The probe walks into the guided run at boot; by the time the page has the port it is blocked on a question whose text has gone past.
  const page = await loadSettled({probe: {mode: 'auto-run', answers: {'discover.saw': 'bars', 'panel.corner': 'tl'}}, env: DEBUG});
  await page.clock.advance(2500);
  check(page.sim.pending !== null, 'the probe should be stopped on a question before the page attaches');
  const resets = page.port.resets;

  await page.attach();
  await page.clock.advance(600);
  check(page.port.resets > resets, 'the probe is reset, not joined');
  check(unpromptedCommands(page.sim).length === 0,
        'the page must not send a bare command into a session it has not established: sent ' +
        JSON.stringify(unpromptedCommands(page.sim)));
  check(!page.sim.emitted.some(line => /not one of the options/.test(line)), 'nothing the page sent may be rejected as a wrong answer');
  check(!/part-way/.test(page.$('banner').innerHTML) && !/joined a run/.test(page.progress()), 'no join notice is shown');
  await page.clock.advance(4000);
  check(page.press('bars'), 'the new run asks its own first question');
  await page.clock.advance(50);
  check(page.press('tl'), 'and carries on from there');
});

await scenario('the identity stage\'s own "done" is not the end of the run', async () => {
  const page = await loadSettled({probe: {mode: 'boot-report'}, env: DEBUG});
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(100);
  // stage 3 emits {"t":"done","matched":n}: taken as terminal, the run would be declared over before it drove anything.
  check(!/without a full configuration|did not establish/.test(page.$('banner').innerHTML),
        'a mid-run "done" must not be mistaken for the end of the run');
});

await scenario('a board that does not answer the handshake', async () => {
  const page = await loadSettled({probe: {mode: 'silent'}, env: DEBUG});
  await page.attach();
  await page.clock.advance(30000);
  const tries = page.sim.sent.filter(line => line === '!sync').length;
  check(tries > 1 && tries <= 8, 'the handshake should be retried a bounded number of times, got ' + tries);
  check(unpromptedCommands(page.sim).length === 0, 'and nothing else should be sent');
  check(/does not answer/.test(page.$('banner').innerHTML) && /RESET button/.test(page.$('banner').innerHTML), 'the page says so, with what to do');
});

await scenario('an older board that has never heard of the handshake', async () => {
  // A board flashed from a build before this change. It auto-runs, it is
  // stopped on a question, and it rejects `!sync` as a wrong answer. The page
  // must not make that worse - in particular it must not fall back to `run`.
  const page = await loadSettled({probe: {mode: 'legacy'}, env: DEBUG});
  await page.clock.advance(2500);
  await page.attach();
  await page.clock.advance(30000);
  check(unpromptedCommands(page.sim).length === 0,
        'an unrecognised handshake must not become a guessed command: sent ' +
        JSON.stringify(unpromptedCommands(page.sim)));
  check(/older probe/.test(page.$('banner').innerHTML) && /Start detection/.test(page.$('banner').innerHTML), 'and says what to do instead');
});

await scenario('the handshake is answerable while a question is open', async () => {
  const page = await loadSettled({probe: {mode: 'auto-run'}, env: DEBUG});
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(4000);
  const before = page.sim.pending && page.sim.pending.id;
  check(page.click('resync'), 'the page offers "where is it?"');
  await page.clock.advance(50);
  check(page.sim.pending && page.sim.pending.id === before,
        'asking where it is must not consume the open question');
  check(page.press('bars'), 'and the repeated question must still be answerable');
});

await scenario('every answer is a button, and the ones about the glass show it', async () => {
  // Two things went wrong on a real 7-inch board at the same question. The
  // page put eight options into a drop-down, which hides seven of them behind
  // a click; and the operator - looking at a white panel with a dark band
  // rolling down it - could not tell which of seven sentences described that.
  // Words are a poor way to ask "which of these is on your screen".
  const page = await loadSettled({probe: {mode: 'auto-run', answers: {'discover.saw': 'bars', 'panel.corner': 'tl'}}, env: DEBUG});
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(4000);

  const controls = page.$('qControls');
  check(!controls.children.some(child => child.tagName === 'SELECT'),
        'no question may be drawn as a drop-down, however many options it has');
  const cards = page.optionCards();
  check(cards.length === 8, 'all eight options should be on screen at once, got ' + cards.length);
  check(page.options().join(',') === 'bars,colours,flash,nothing,again,stop,dark,backlight',
        'and in the order the probe offered them: ' + page.options().join(','));

  const card = v => cards.find(c => c.v === v);
  for (const v of ['bars', 'colours', 'flash', 'nothing', 'dark', 'backlight']) {
    check(card(v) && card(v).swatch === 'sw sw-' + v,
          'an answer that describes what is on the panel must show it: ' + v);
  }
  for (const v of ['again', 'stop']) {
    check(card(v) && card(v).swatch === null,
          'an answer that is an instruction, not an appearance, gets no picture: ' + v);
  }
  check(card('flash').animated,
        'a picture that appears and vanishes cannot be shown by a still image');
  check(card('bars').label === 'bars', 'the label survives as the button title');

  check(page.press('bars'), 'and pressing an option still answers the question');
  await page.clock.advance(50);
  check(page.press('tl'), 'including the next one');
});

await scenario('the answer a rolling panel needs is drawn moving', async () => {
  // What the 7-inch board actually did: pins right, frame geometry wrong, so
  // the glass lit white and a dark band crossed it top to bottom. Neither
  // "lit, but blank" nor "a picture that rolls" is that, and a still swatch
  // would not separate them either.
  const page = await loadSettled({probe: {mode: 'boot-report'}, env: DEBUG});
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(100);
  page.sim.ask('rgb.saw', 'Vertical colour stripes have been clocked out to the panel.',
            ['stripes', 'colours', 'rolling', 'band', 'shifted', 'torn', 'flicker',
             'blank', 'nothing', 'again', 'stop']);
  await page.clock.advance(10);

  const cards = page.optionCards();
  check(cards.length === 11, 'eleven options, eleven buttons, got ' + cards.length);
  check(!page.$('qControls').children.some(child => child.tagName === 'SELECT'),
        'eleven options is still not a reason to hide ten of them');
  const card = v => cards.find(c => c.v === v);
  for (const v of ['band', 'rolling', 'flicker']) {
    check(card(v) && card(v).animated, 'an answer about movement must move: ' + v);
  }
  for (const v of ['blank', 'stripes', 'shifted', 'torn']) {
    check(card(v) && card(v).swatch && !card(v).animated,
          'an answer about a still appearance is drawn still: ' + v);
  }
  check(card('band').swatch !== card('blank').swatch,
        'the two answers that were confused on hardware must not look alike');
});

// A board this browser has met before, in the shape a completed run leaves
// behind. Step 4's failures need two of these and only one board on the port.
const record = (mac, id) => ({
  mac, chip: 'ESP32-S3', probed_at: '2026-08-30T10:00:00.000Z', probe_version: '0.1.0',
  board_id: id, controller: 'ILI9488', bus: 'i80', width: 480, height: 320,
  config: {id, controller: 'ILI9488', bus: 'i80', width: 480, height: 320,
           pins: {wr: 18, rd: 48, dc: 45, cs: -2, rst: 46, backlight: -1,
                  data_width: 16, data: [47,21,14,13,12,11,10,9,3,8,16,15,7,6,5,4]},
           panel: {swap_xy: true, mirror_x: false, mirror_y: true, bgr: false,
                   swap_bytes: false, bl_low: false, invert: false},
           touch: {sda: 38, scl: 39}},
});
const setupsSent = sim => sim.sent.filter(l => l.indexOf('setup ') === 0);

await scenario('a board that says it now has a configuration is not written to twice', async () => {
  // What happened on hardware: the write succeeded, the board restarted into
  // it and announced itself with cfg:"stored" - and the page took that as a
  // board waiting to be configured and
  // wrote it again. Every lap of that loop puts an error on screen after a
  // success, which is what the operator reported seeing.
  const mine = 'C0:4E:30:00:8B:00';
  const page = await loadSettled({seed: [record(mine, 'dlc35010r')], probe: {mode: 'boot-report'}, env: DEBUG});
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(100);

  page.sim.say({t: 'setup', stored: true, id: 'dlc35010r', mac: mine, panel: '480x320',
             note: 'saved. Restarting into it.'});
  await page.clock.advance(50);
  check(!/The settings are on the board/.test(page.$('sendBox').innerHTML), 'stored is not yet done: the board has not come back as the panel');
  page.sim.say({t: 'panel', mac: mine, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'dlc35010r', panel: '480x320'});
  await page.clock.advance(50);
  check(/The settings are on the board/.test(page.$('sendBox').innerHTML),
        'a stored configuration should be reported as done');

  // The restart, and the board saying who it is again.
  page.sim.say({t: 'panel', mac: mine, chip: 'ESP32-S3', version: '0.1.0',
             cfg: 'stored', id: 'dlc35010r', panel: '480x320'});
  await page.clock.advance(20000);
  check(setupsSent(page.sim).length === 0,
        'nothing may be written again after a success: sent ' + JSON.stringify(setupsSent(page.sim)));
  check(!/refused/.test(page.screen()), 'and no refusal may appear after a success');
});

await scenario('the wrong board is told so and is never answered from a remembered record (DEC-152)', async () => {
  // Two panels on one bench: the board refuses and says which it is; a record kept from an earlier run must not become the answer.
  const here = 'C0:4E:30:00:8B:00', elsewhere = 'AA:BB:CC:DD:EE:FF';
  const page = await loadSettled({seed: [record(here, 'dlc35010r'), record(elsewhere, 'esp32_8048s070c')],
                      probe: {mode: 'boot-report'}, env: DEBUG});
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(100);

  page.sim.say({t: 'setup', stored: false, err: 'wrong board', addressed_to: elsewhere,
             i_am: here, note: 'refused. This configuration was measured on a different board.'});
  await page.clock.advance(50);
  check(/another board/.test(page.$('banner').innerHTML) && !/its own settings/.test(page.$('banner').innerHTML), 'the page says it was another board');
  check(!/dlc35010r|esp32_8048s070c/.test(page.$('sendBox').innerHTML), 'and offers no remembered configuration');
  check(setupsSent(page.sim).length === 0, 'a refusal must not be answered by sending anything unprompted');
});

await scenario('a board this browser has never probed says so, and stops', async () => {
  const page = await loadSettled({seed: [record('AA:BB:CC:DD:EE:FF', 'esp32_8048s070c')],
                      probe: {mode: 'boot-report'}, env: DEBUG});
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(100);
  page.sim.say({t: 'setup', stored: false, err: 'wrong board',
             addressed_to: 'AA:BB:CC:DD:EE:FF', i_am: 'C0:4E:30:00:8B:00',
             note: 'refused.'});
  await page.clock.advance(50);
  check(/another board/.test(page.$('banner').innerHTML),
        'the page should say plainly that it was another board');
  check(/Nothing was written/.test(page.$('banner').innerHTML),
        'and that the refusal is the board working, not failing');
});

await scenario('a pin the drive check refused is marked, and stays marked', async () => {
  // The safeguard firing is the most important thing that can appear on this
  // map, and it is the one thing a later measurement must not erase: the
  // firmware will not touch that pin again for the rest of the run.
  const page = await loadSettled({probe: {mode: 'boot-report'}, env: DEBUG});
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(100);

  page.sim.say({t: 'contention', pin: 21, drove: 1, read: 0, after_us: 8000,
             msg: 'GPIO 21 was driven high at the weakest drive strength and the pad still read low.'});
  await page.clock.advance(10);
  check(page.pin(21).classes.includes('struck'), 'the refused pin must be marked on the map');
  check(/REFUSED/.test(page.pin(21).title), 'and say so when pointed at');
  check(/GPIO 21 refused/.test(page.$('log').textContent), 'and the refusal is in the log');
  const published = generatePage(), debugBuild = generatePage(undefined, 'index.html', null, DEBUG);
  check(['pinGrid', 'log', 'typed', 'justConnect'].every(id => !published.includes('id="' + id + '"') && debugBuild.includes('id="' + id + '"')) &&
        !published.includes('debugView.message = ') && !published.includes('setupLine(rec)) + \'</code>'),
        'the pin map, the log, the command box and the setup line are in the debug build only, never the published page (WEB-35)');

  // A later observation of the same pin must not quietly un-mark it.
  page.sim.say({t: 'pin', gpio: 21, state: 'free', mv: -1});
  await page.clock.advance(10);
  check(page.pin(21).classes.includes('struck'),
        'a later reading of "free" must not erase the refusal - the firmware still will not drive it');
  check(page.pin(21).classes.includes('free'),
        'while the reading itself is still shown');
});

await scenario('a pulled pin does not look like a driven one', async () => {
  // 73 uA through the chip's own 45k and 5 mA out of a push-pull driver are
  // three orders of magnitude apart, and only one of them can contend with
  // something on the board. That is the difference that decides whether the
  // operator had to be asked, so the map has to keep it.
  const page = await loadSettled({probe: {mode: 'boot-report'}, env: DEBUG});
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(100);

  page.sim.say({t: 'driving', up: [5, 6], down: [7, 8], how: 'pull', ohms: 45000,
             ua: 73, driven: [], ma: 0, period_ms: 900, why: 'colour lines',
             msg: 'pulling 5,6 up and 7,8 down through the internal ~45k'});
  await page.clock.advance(10);
  check(page.pin(5).classes.includes('pulled') && !page.pin(5).classes.includes('driving'),
        'a pulled pin is drawn as pulled, not as driven');
  check(page.pin(7).classes.includes('dn'), 'and which way it is being taken is shown');
  check(/45k/.test(page.$('stageNow').innerHTML) && /µA/.test(page.$('stageNow').innerHTML),
        'the impedance and the current belong on screen: ' + page.$('stageNow').innerHTML);

  // The exception the firmware goes to the trouble of naming.
  page.sim.say({t: 'driving', up: [5, 6], down: [7, 8], how: 'pull', ohms: 45000,
             ua: 73, driven: [5], ma: 5, period_ms: 900, why: 'a pull did not move it',
             msg: 'pulling, except GPIO 5 which is pushed at 5 mA'});
  await page.clock.advance(10);
  check(page.pin(5).classes.includes('driving') && !page.pin(5).classes.includes('pulled'),
        'a line driven inside a pull arrangement is drawn as driven');
  check(page.pin(6).classes.includes('pulled'), 'and the ones still pulled stay pulled');

  page.sim.say({t: 'driving', pins: [2], level: 1, how: 'drive', ma: 5, checked: true,
             why: 'backlight test', msg: 'driving 2 high with about 5 mA'});
  await page.clock.advance(10);
  check(page.pin(2).classes.includes('driving') && !page.pin(2).classes.includes('pulled'),
        'and a plain drive is a plain drive');
  check(/5 mA/.test(page.$('stageNow').innerHTML) && /reading each pad back/.test(page.$('stageNow').innerHTML),
        'which says what it costs the board and that it is being checked');
});

await scenario('an RGB board is carried over as an RGB board', async () => {
  // Everything that is not SPI used to be written out under i80's field
  // names, and an RGB map's seven slots hold different roles: DE went into
  // the slot the panel reads as WR, the pixel clock into CS, and the
  // backlight two places from where the panel looks. Every field present,
  // every one a different pin's number, and nothing downstream able to tell.
  const mac = 'C0:4E:30:00:8B:00';
  const rec = {
    mac, chip: 'ESP32-S3', probed_at: '2026-09-01T10:00:00.000Z',
    board_id: 'esp32_8048s070c', controller: 'ST7262', bus: 'rgb',
    width: 800, height: 480,
    config: {id: 'esp32_8048s070c', controller: 'ST7262', bus: 'rgb',
             width: 800, height: 480,
             pins: {de: 41, vsync: 40, hsync: 39, pclk: 0, backlight: 2,
                    data_width: 16,
                    data: [15,7,6,5,4,9,46,3,8,16,1,14,21,47,48,45]},
             panel: {swap_xy: false, mirror_x: false, mirror_y: false,
                     bgr: false, swap_bytes: false, bl_low: false, invert: false},
             rgb: {pclk_hz: 16000000, hpw: 4, hbp: 43, hfp: 8,
                   vpw: 4, vbp: 12, vfp: 8, hsync_idle_low: false,
                   vsync_idle_low: false, de_idle_high: true, pclk_neg: true},
             touch: {sda: 19, scl: 20, controller: 'GT911'}},
  };
  const page = await loadSettled({seed: [rec], probe: {mode: 'boot-report'}, env: DEBUG});
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(100);

  page.$('fleetBody').querySelectorAll('[data-send]')[0].click();   // the saved-board list is the one reader of a remembered record
  await page.clock.advance(50);
  page.click('sendCfg');
  await page.clock.advance(50);

  const line = setupsSent(page.sim)[0] || '';
  check(/\bbus=rgb\b/.test(line), 'the bus has to survive the trip: ' + line);
  check(/\bsig=41,40,39,0,2,-1,-1\b/.test(line),
        'DE, vsync, hsync, pclk, backlight - in the slots an RGB panel reads: ' + line);
  check(/\brgb=16000000,4,43,8,4,12,8,12\b/.test(line),
        'and the timing, which on this bus is the driver rather than a setting: ' + line);
  check(/\btctrl=GT911\b/.test(line),
        'the touch part that answered has to travel too, or a working panel gets a dead touchscreen');
  check(!/\bwr=|\brd=/.test(line), 'and nothing may be labelled with another bus’s names');
});

// --------------------------------------------------------------------------
// What happens after the write, which is where the operator's afternoon went.
//
// The page flashes an image and then has to get the board running it. It
// cannot see the installer's own reset - that happens with the port closed to
// us - so it sends its own, and until now it sent it and assumed. On a board
// whose bridge has no auto-reset circuit the assumption is wrong in the worst
// possible way: the chip is still in the ROM download mode it was flashed
// through, so it answers nothing, and the page reported "nothing is answering"
// - a restatement of the symptom, to somebody who had just watched it.

await scenario('the board is restarted after a flash, by the page itself', async () => {
  const page = await detectPage({probe: {mode: 'boot-report', answers: {'discover.saw': 'bars'}}});
  await page.install('probe');
  check(page.port.resets - page.port.resetsAtHandover === 1,
        'the page must restart the board once itself after a flash, not lean on ' +
        'the installer having done it: ' + (page.port.resets - page.port.resetsAtHandover));
  check(page.port.downloadBoots === 0,
        'and it must restart it into the application, never into the ROM loader');
  await page.clock.advance(6000);
  const asked = page.sim.sent.filter(line => line !== 'hello');
  check(page.sim.sent[0] === 'hello' && asked[0] === '!sync', 'Start detection asks `hello`; after the flash the handshake comes first: ' + page.sim.sent.slice(0, 3));
  check(!page.sim.sent.includes('run'), 'and no run is asked for: ' + page.sim.sent.join(' | '));
  check(!/did not restart/.test(page.$('banner').innerHTML),
        'a board that came back must not be reported as one that did not');
});

await scenario('a flash that leaves the board in the bootloader is said out loud', async () => {
  // The board this was reported on: DTR and RTS reach nothing, so the
  // installer could not have put it into download mode either - somebody held
  // BOOT - and nothing either the installer or this page sends will take it
  // out again. Every symptom follows: no boot, no answer to the handshake, no
  // answer to a configuration, and a press of RESET fixing all three.
  const page = await detectPage({probe: {mode: 'silent'}, port: {autoReset: false}});
  await page.install('probe', {installerReset: false});
  await page.clock.advance(20000);

  check(page.port.resets === 0, 'the simulated board has no circuit to reset');
  const syncs = page.sim.sent.filter(line => line === '!sync').length;
  check(syncs > 0 && syncs < 8,
        'the page must stop asking once it knows the board never came back, got ' +
        syncs + ' handshakes');
  check(unpromptedCommands(page.sim).length === 0, 'and must send nothing else');
  check(/did not restart/.test(page.$('banner').innerHTML),
        'the page must say the board did not restart: ' + page.$('banner').textContent);
  check(/RESET button/.test(page.$('banner').innerHTML),
        'and ask for the one thing that will fix it');
  check(/download mode|ROM loader/.test(page.$('banner').innerHTML),
        'and say where the chip actually is, which is the part the operator ' +
        'cannot see: ' + page.$('banner').textContent);
  check(page.$('banner').innerHTML.indexOf('id="didReset"') >= 0,
        'and give them a way to say they have done it');
});

await scenario('the second attempt at a reset is a different one', async () => {
  // Repeating the same pulse harder is not a second attempt at anything: if
  // RTS reaches no transistor, no amount of RTS will. The other wiring an ESP
  // is found on - the chip's own USB peripheral - is reached by a sequence
  // that moves DTR as well, which is what makes it worth sending.
  const page = await detectPage({probe: {mode: 'silent'}, port: {autoReset: false}});
  await page.install('probe', {installerReset: false});
  await page.clock.advance(20000);
  check(page.port.signals.some(signal => signal.dataTerminalReady === true),
        'nothing this page sent ever asserted DTR, so it only ever tried one ' +
        'of the two ways an ESP can be reset');
  check(page.port.signals.filter(signal => signal.requestToSend === true).length >= 2,
        'and both attempts should have gone out');
});

await scenario('a port that refuses signals says so, even on a reset nobody asked for', async () => {
  // The quiet flag was for the banner, not for the exception. In quiet mode a
  // setSignals that threw produced no banner, no log line and no change of
  // plan: the page went on as though the board had restarted.
  const page = await detectPage({probe: {mode: 'silent'},
                      port: {refuseSignals: 'setSignals is not supported here'}});
  await page.install('probe', {installerReset: false});
  check(/will not take reset signals/.test(page.$('banner').innerHTML),
        'a refused reset must be reported however it was asked for: ' +
        page.$('banner').textContent);
  check(/not supported here/.test(page.$('banner').innerHTML),
        'and must name what the port said');
  await page.clock.advance(20000);
  check(/refused the reset signals/.test(page.$('banner').innerHTML),
        'and the page must carry that into what it concludes, rather than ' +
        'blaming the board: ' + page.$('banner').textContent);
});

await scenario('opening the port is not a reset', async () => {
  // The page now deasserts DTR and RTS the moment it has a port, because the
  // state after open() belongs to the driver - Linux raises both inside the
  // tty layer with no way to ask it not to. Deasserting must not itself be a
  // pulse: a page that restarts the board every time it attaches would lose
  // the boot report it attached to read.
  const page = await loadSettled({probe: {mode: 'boot-report'}, env: DEBUG});
  await page.attach();
  await page.clock.advance(100);
  check(page.port.signals.length > 0, 'the page should put the lines into a known state');
  check(page.port.resets === 0, 'and doing so must not restart the board');
  check(page.port.signals.every(signal => signal.requestToSend !== true),
        'nothing about attaching should assert RTS');
});

// --------------------------------------------------------------------------
// Losing the port, which used to be the end of the session.
//
// Reported off a real NM-EPD-420 bring-up: "currently I need to reload the
// page when connection was lost". Everything below is one of the three ways
// that happened, and the page reloading is not among the fixes - a reload
// takes the transcript with it, which is the part of the evening that cannot
// be got back.
//
// @req WEB-5

// Every `!sync` the page has sent. The handshake is how a reattached page
// re-establishes where the board is, so a page that reattached and did not
// send one has not actually resumed anything.
const syncs = sim => sim.sent.filter(l => l === '!sync').length;

// Get a page to the point where a run is under way and there is a transcript
// worth losing.
async function midRun(opts = {}) {
  const page = await loadSettled({probe: Object.assign({mode: 'auto-run'}, opts.probe || {}), env: DEBUG});
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(4000);
  return page;
}

await scenario('a port lost mid-run is said on the published page, which has no debug status line (WEB-35)', async () => {
  const page = await fpSession({identify: true});
  await page.unplug();
  await page.clock.advance(500);
  check(/lost the port/i.test(page.progress()), 'the progress line says it: ' + page.progress());
});

await scenario('a port that goes away and comes back needs no reload', async () => {
  const page = await midRun();
  check(page.sim.pending !== null, 'the run should be stopped on a question to start with');
  const before = page.$('log').textContent;
  check(before.length > 0, 'there should be a transcript to lose');
  const syncsBefore = syncs(page.sim);

  await page.unplug();
  await page.clock.advance(500);
  check(/reconnect|lost|looking/i.test(page.$('linkNow').textContent + page.$('banner').innerHTML),
        'the page must say the port went away rather than stalling silently: ' +
        page.$('linkNow').textContent);

  await page.replug({same: true});
  await page.clock.advance(5000);

  check(syncs(page.sim) > syncsBefore,
        'a reattached page must ask the board where it is again, got ' +
        syncs(page.sim) + ' handshakes against ' + syncsBefore + ' before');
  check(!page.win.reloaded, 'and it must not have reloaded itself to do it');
  check(page.$('log').textContent.indexOf(before.trim().split('\n')[0]) >= 0,
        'the transcript must survive the reconnect - losing it is most of why ' +
        'a reload feels bad');
  check(/connect/i.test(page.$('linkNow').textContent) &&
        !/reconnect|lost/i.test(page.$('linkNow').textContent),
        'and the page must say it is connected again: ' + page.$('linkNow').textContent);
  check(page.press('bars'), 'and the question must be answerable again without a reload');
});

await scenario('the board comes back as a different port object', async () => {
  // What the NM-EPD-420 does. The chip re-enumerates, so the port the page
  // was holding is revoked for good and the same physical board arrives as a
  // new object with the same getInfo(). A page that kept a reference and
  // compared by identity finds nothing that === anything and gives up.
  const page = await midRun();
  const syncsBefore = syncs(page.sim);

  await page.unplug();
  await page.clock.advance(500);
  const returned = await page.replug();          // a different object, same getInfo()
  check(returned !== page.port, 'the returned port must be a different object for this to test anything');
  check(returned.getInfo().usbVendorId === page.port.getInfo().usbVendorId,
        'and must describe itself the same way');
  await page.clock.advance(6000);

  check(returned.open_, 'the page must have opened the port that came back');
  check(syncs(page.sim) > syncsBefore,
        'and asked the board where it is on it, got ' + syncs(page.sim));
  check(page.press('bars'), 'and the run must carry on from there');
});

await scenario('a read that fails with no disconnect event is still a disconnect', async () => {
  // A board resetting itself on the chip's own USB peripheral drops the
  // stream without the browser revoking anything, so no `disconnect` is
  // raised at all. A page that only listens for the event sits forever on a
  // reader that will never resolve - which is a silent stall, the exact thing
  // that forced the reload.
  const page = await midRun();
  const syncsBefore = syncs(page.sim);

  await page.dropStream();                 // no event: only the read fails
  await page.clock.advance(1000);
  check(/reconnect|lost|looking/i.test(page.$('linkNow').textContent),
        'a failed read must be treated as the port going away: ' +
        page.$('linkNow').textContent);

  await page.replug({same: true});
  await page.clock.advance(6000);
  check(syncs(page.sim) > syncsBefore,
        'and the page must come back on its own, got ' + syncs(page.sim) + ' handshakes');
});

await scenario('what the page shows after a reconnect comes from the probe', async () => {
  // The principle the page already states about attaching - "the page asks
  // the board where it is rather than assuming" - applied to the case it was
  // not applied to. While the port was gone the board moved on, so the page's
  // memory of the question it last drew is stale, and drawing it again would
  // be the page inventing a state the board is not in.
  const page = await midRun();
  check(page.options().join(',') === 'bars,colours,flash,nothing,again,stop,dark,backlight',
        'the page should be showing the first question to start with');

  await page.unplug();
  await page.clock.advance(500);
  // The board carried on without a listener and is now on a different
  // question entirely.
  page.sim.pending = null;
  page.sim.ask('panel.corner', 'Which corner is the white square actually in?',
            ['tl', 'tr', 'bl', 'br', 'none']);
  await page.replug({same: true});
  await page.clock.advance(6000);

  check(page.options().join(',') === 'tl,tr,bl,br,none',
        'the resumed page must show the question the probe says it is on, not ' +
        'the one the page last drew: ' + page.options().join(','));
  check(page.press('tl'), 'and that question must be the answerable one');
});

await scenario('a board in download mode is reported, and recovers when it leaves', async () => {
  // BOOT held: the port is real and open, the chip is in the ROM loader and
  // answers nothing. The page has to stop asking - an unbounded retry against
  // silence is what made it unusable - without that becoming permanent, which
  // is what it used to be: `probeGone` latched and nothing ever cleared it.
  const page = await loadSettled({probe: {mode: 'silent'}, env: DEBUG});
  await page.attach();
  await page.clock.advance(30000);
  check(/not answering|does not answer|gone|silent/i.test(
          page.$('linkNow').textContent + page.$('banner').innerHTML),
        'the page should say the board is not answering');

  // RESET pressed: the chip leaves the ROM loader and the probe comes up.
  page.sim.mode = 'boot-report';
  page.sim.reset();
  await page.clock.advance(6000);
  check(page.$('log').textContent.indexOf('"t":"board"') >= 0,
        'a board that starts talking again must be heard, not ignored because ' +
        'the page had written it off');
  // The latch, tested where it actually bites. `probeGone` made sync() a
  // no-op for the rest of the page's life, so even the operator pressing
  // "Where is it?" by hand sent nothing at all - on a board that was by then
  // sitting there answering.
  const syncsAfterBoot = syncs(page.sim);
  check(page.click('resync'), 'the handshake button should still be there');
  await page.clock.advance(100);
  check(syncs(page.sim) > syncsAfterBoot,
        'a board written off once must not stay written off - asking where it ' +
        'is has to reach it again, got ' + syncs(page.sim) + ' against ' +
        syncsAfterBoot);
  check(/connect/i.test(page.$('linkNow').textContent),
        'and the page must say it is talking to something again: ' +
        page.$('linkNow').textContent);
});

await group('core', pickerScenarios); await group('core', serviceScenarios); await group('core', nvsScenarios); await group('core', nvsSchemaScenarios); await group('core', oneGoScenarios); await group('core', measuredScenarios); await group('core', updateScenarios); await group('core', failureScenarios); await group('core', browserScenarios); await group('core', refusalScenarios); await group('core', skipNvsScenarios); await group('core', shareScenarios); await suite('test_page_fp'); await suite('test_page_draw'); await suite('test_page_probefirst'); await suite('test_page_secondboard'); await suite('test_page_swap'); await suite('test_page_skip'); await suite('test_page_first'); await suite('test_page_gate'); await suite('test_page_press'); await suite('test_page_baud'); await suite('test_page_port'); await suite('test_page_card'); await suite('test_page_untested'); await suite('test_page_said'); await suite('test_page_update'); await suite('test_page_evidence'); await suite('test_page_hidden'); await suite('test_page_progress'); await suite('test_page_busy'); await suite('test_page_lostcable'); await suite('test_page_awake'); await suite('test_page_double'); await suite('test_page_prefetch'); await suite('test_page_calm'); await suite('test_page_probing'); await suite('test_page_onestep'); await suite('test_page_ask'); await suite('test_page_touch'); await suite('test_page_listen'); await suite('test_page_handover'); await suite('test_page_restart'); await suite('test_page_silence'); await suite('test_page_forget'); await suite('test_page_optout'); await suite('test_page_testmode'); await suite('test_qr_code');  await suite('test_page_wifi');await suite('test_page_waits');
await suite('test_page_inspector'); await suite('test_page_session'); await suite('test_page_harness'); await suite('test_serial_log');
await suite('test_page_cannot');
await suite('test_page_onepath');
await suite('test_page_buttonsnow');
await suite('test_page_strings');
await suite('test_page_twin'); await suite('test_page_cards'); await suite('test_page_colours'); await suite('test_page_steps');
await suite('test_page_line'); await suite('test_lamp_answers'); await suite('test_replytrack'); await suite('test_page_channel'); await suite('test_page_details'); await suite('test_page_escape'); await suite('test_page_folder');
for (const judge of ['test_page_language', JUDGES_EVERY_CARD]) await suite(judge);   // last: they judge every text and every card the suites above reached
console.log(`\n${checks} checks, ${fails} failure(s)` + (WANTED.length ? ' (only ' + WANTED.join(', ') + ')' : ''));
process.exit(fails ? 1 : 0);
})();
