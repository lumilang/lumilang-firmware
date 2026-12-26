#!/usr/bin/env node
// @req WEB-110
// A tab in the background. The pinned esptool-js measures its own read deadline on the wall clock while polling through a
// timer, so a browser that throttles a hidden tab's timers makes it give up with the board's answer already in the
// transport's buffer - shown here against the published bundle itself, for a region read and for a flash block's
// acknowledgement. The page answers with its budget in shown time, a region read again, and a failure that says the tab was
// hidden rather than naming the cable (tools/test_page.js runs this).

'use strict';
const path = require('path');
const {pathToFileURL} = require('url');
const {detectPage} = require('./pageharness');
const {crashedFlash, evidenceRequests, FIRST} = require('./test_page_evidence');

// The pinned package, fetched by its hash as mksite.py publishes it (REG-7): bundle.js is the file the page loads.
const PACKAGE = path.join(require('child_process').execFileSync('python3', [path.join(__dirname, 'fetchdep.py'), path.join(__dirname, 'deps', 'esptool-js.json')],
                                       {encoding: 'utf8'}).trim(), 'package');

// A hidden tab's timers: a browser wakes one about once a second, and about once a minute once the tab has been hidden a
// while. Everything the board does keeps the real clock, because its bytes arrive on the stream reader, which is no timer.
const HIDDEN_WAKE_MS = 1000, DEADLINE_MS = 3000, ANSWER_MS = 2900;
function clampedTimers(floorMs) {
  const real = globalThis.setTimeout;
  globalThis.setTimeout = (run, ms, ...rest) => real(run, Math.max(ms || 0, floorMs), ...rest);
  return () => { globalThis.setTimeout = real; };
}

// A serial port that answers `answer` `afterMs` after the page writes to it, on its own stream.
function answeringDevice(answer, afterMs, timer) {
  let deliver = null;
  return {
    getInfo: () => ({}),
    readable: new ReadableStream({start(controller) { deliver = bytes => controller.enqueue(bytes); }}),
    writable: new WritableStream({write() { timer(() => deliver(answer), afterMs); }}),
  };
}
// The ROM's answer to a compressed flash block: response 1, the same command, two status bytes, both zero, in a SLIP frame.
const COMPRESSED_BLOCK_COMMAND = 0x11;
const blockAnswer = () => Uint8Array.from([0xc0, 1, COMPRESSED_BLOCK_COMMAND, 2, 0, 0, 0, 0, 0, 0, 0, 0xc0]);
const SILENT = 'Serial data stream stopped';

// One region read and one flash block through the published bundle, with the tab's timers clamped or not. The answer lands
// after the last wake a clamped timer allows before the deadline, which is the shape of every background tab's read.
async function throughTheLibrary(clamped) {
  const {Transport, ESPLoader} = await import(pathToFileURL(path.join(PACKAGE, 'bundle.js')).href);
  const timer = globalThis.setTimeout;   // the board's own clock, taken before any clamp
  const answer = blockAnswer();
  const transport = new Transport(answeringDevice(answer, ANSWER_MS, timer));
  transport.readLoop();
  const loader = new ESPLoader({transport, baudrate: 115200, terminal: {clean() {}, writeLine() {}, write() {}}});
  const unclamp = clamped ? clampedTimers(HIDDEN_WAKE_MS) : () => {};
  const out = {};
  try {
    await transport.write(Uint8Array.from([0]));   // the request a read makes; the answer follows ANSWER_MS later
    try { await transport.read(DEADLINE_MS); out.read = 'answered'; } catch (error) { out.read = String(error.message); }
    out.buffered = transport.buffer.length;        // what the stream reader put there while the poll slept
    try { await loader.flashDeflBlock(Uint8Array.from([0, 1, 2, 3]), 0, DEADLINE_MS); out.block = 'acknowledged'; }
    catch (error) { out.block = String(error.message); }
  } finally { unclamp(); }
  return out;
}

// The owner's path, with the tab in the background: Start detection on a board that holds a flash to read. `hideAt` is the
// region whose read the person is away for, `showAfterMs` how long after leaving they come back, `scriptFor` the write.
const NVS_AT = 0x9000, TABLE_AT = 0x8000;
async function hiddenRun({hideAt = NVS_AT, showAfterMs = null, mutate = null, scriptFor = null, rom = {}} = {}) {
  const page = await detectPage({probe: {mode: 'silent'}, builds: FIRST, mutate,
                                 rom: {flashId: 0x1840ef, flash: crashedFlash(), mac: 'c0:4e:30:00:8b:00', throttled: true, ...rom}});
  let left = false;   // the person leaves once; coming back must not send them away again
  page.rom.tabAt = address => {
    if (address !== hideAt || left) return;
    left = true;
    page.tab('hidden');
    if (showAfterMs !== null) page.clock.setTimeout(() => page.tab('visible'), showAfterMs);
  };
  if (scriptFor) page.rom.script = scriptFor(page);
  await page.install('probe');
  await page.clock.advance(20000);
  if (page.$('banner').innerHTML.includes('id="flashUse"')) page.click('flashUse');   // the person's own yes, once the reads are done
  await page.clock.advance(90000);
  return page;
}
const evidenceSaid = page => (page.$('flashLog').textContent.match(/evidence[^\n]*/) || ['none'])[0];
const regionWhy = (page, region) => {
  const sent = evidenceRequests(page);
  return sent.length ? (JSON.parse(sent[0].body).flash[region] || {}).why || '' : 'no report';
};

module.exports = async function hiddenTabScenarios({check, scenario}) {
  await scenario('the pinned esptool-js gives up on a read and on a flash block when a hidden tab clamps its timers, the board\'s answer already in its buffer (WEB-110)', async function library() {
    const hidden = await throughTheLibrary(true);
    check(hidden.read.includes(SILENT), 'the read of a region gives up: ' + hidden.read);
    check(hidden.buffered === blockAnswer().length, 'with the board\'s answer in the transport\'s buffer: ' + hidden.buffered + ' bytes of ' + blockAnswer().length);
    check(!/answered|acknowledged/.test(hidden.block), 'and so does a written block, so a write is abandoned part way: ' + hidden.block);
    const shown = await throughTheLibrary(false);
    check(shown.read === 'answered' && shown.block === 'acknowledged', 'the same board and the same answers pass with the clamp off: ' + JSON.stringify(shown));
  });

  await scenario('a region broken while the tab was hidden is read again when the tab is shown, and the install goes on (WEB-110)', async function resumed() {
    const page = await hiddenRun({showAfterMs: 4000});
    const report = JSON.parse(evidenceRequests(page)[0].body);
    check(report.flash.nvs.entries && report.flash.nvs.entries.length > 0, 'the region whose read broke was read: ' + JSON.stringify(report.flash.nvs).slice(0, 120));
    check(report.flash.table.entries && report.flash.slots.every(slot => slot.header), 'and so was every other: ' + evidenceSaid(page));
    check(page.writes.length === 1 && page.writes.stray.length === 0, 'the install wrote once: ' + page.writes.length + ' ' + page.writes.order.join() + ' ' + page.$('banner').textContent.slice(0, 120));
    const noWait = await hiddenRun({showAfterMs: 4000, mutate: [['    await Promise.race([flasher.shown(), flasher.wait(EVIDENCE_SHOWN_WAIT_MS)]);\n', '']]});
    check(!(JSON.parse(evidenceRequests(noWait)[0].body).flash.nvs.entries), 'mutation: a page that reads again without waiting for the tab loses the region: ' + regionWhy(noWait, 'nvs'));
  });

  await scenario('a read the tab stayed hidden for says the tab was hidden, in the region and in the Details line, and never names the cable (WEB-110)', async function saidHidden() {
    const page = await hiddenRun();
    check(/this tab was hidden/.test(regionWhy(page, 'nvs')), 'the region says it: ' + regionWhy(page, 'nvs'));
    check(!new RegExp(SILENT).test(regionWhy(page, 'nvs')), 'and not the library\'s serial noise: ' + regionWhy(page, 'nvs'));
    check(/evidence partly saved\. Read: table, otadata\./.test(evidenceSaid(page)) && /Not read: .*NVS this tab was hidden/.test(evidenceSaid(page)),
          'the line says what was read and that this region was not: ' + evidenceSaid(page));
    const report = JSON.parse(evidenceRequests(page)[0].body);
    check(report.flash.table.entries && report.flash.otadata.entries.length === 2, 'the regions read before it are still there: ' + evidenceSaid(page));
    const wallClock = await hiddenRun({mutate: [['const left = budget.until - flasher.visibleMs();', 'const left = budget.until - flasher.now();']]});
    check(/the read time was used/.test(regionWhy(wallClock, 'nvs')) || /the read time was used/.test(evidenceSaid(wallClock)),
          'mutation: a budget on the wall clock is spent by the time the tab was away: ' + evidenceSaid(wallClock));
  });

  await scenario('a write that failed while the tab was hidden says so instead of naming the cable (WEB-110)', async function hiddenWrite() {
    const away = page => fileArray => [{wait: 100, index: 0, written: 1024, total: fileArray[0].data.length, look: () => page.tab('hidden')}, {wait: 100}];
    const page = await hiddenRun({hideAt: -1, scriptFor: away});
    check(page.writes.length >= 1, 'the write was begun: ' + page.writes.length);
    check(/was in the background/.test(page.$('banner').innerHTML), 'the card says where the page was: ' + page.$('banner').textContent.slice(0, 200));
    check(!new RegExp(SILENT).test(page.$('banner').innerHTML), 'and not the library\'s serial noise');
    const blamed = await hiddenRun({hideAt: -1, scriptFor: away, mutate: [['tabHidden: tabWasHidden(flasher, since)', 'tabHidden: false']]});
    check(new RegExp(SILENT).test(blamed.$('banner').innerHTML), 'mutation: without that the card quotes serial noise again: ' + blamed.$('banner').textContent.slice(0, 200));
  });

  await scenario('a tab glanced away from before the last confirmed block does not take the blame for a later failure (WEB-110)', async function glance() {
    const REASON = 'Unable to verify flash chip connection';
    const script = page => fileArray => {
      const block = {index: 0, written: 1024, total: fileArray[0].data.length};
      return [{wait: 100, ...block, look: () => { page.tab('hidden'); page.clock.setTimeout(() => page.tab('visible'), 400); }},
              {wait: 1000, ...block}, {wait: 100, look: () => { throw new Error(REASON); }}];
    };
    const page = await hiddenRun({hideAt: -1, scriptFor: script, rom: {throttled: false}});
    check(page.$('banner').textContent.includes(REASON) && !/in the background/.test(page.$('banner').textContent),
          'the card keeps the true reason: ' + page.$('banner').textContent.slice(0, 200));
    const spanned = await hiddenRun({hideAt: -1, scriptFor: script, rom: {throttled: false}, mutate: [['confirmedBlocks++; since = tabClock(flasher); }', 'confirmedBlocks++; }']]});
    check(/in the background/.test(spanned.$('banner').textContent), 'mutation: counted over the whole write, the glance is blamed: ' + spanned.$('banner').textContent.slice(0, 200));
  });

  await scenario('a cable lost while the tab was hidden says both (WEB-110)', async function lostHidden() {
    const lost = () => { throw Object.assign(new Error('The device has been lost.'), {name: 'NetworkError'}); };
    const script = page => () => [{wait: 100, look: () => page.tab('hidden')}, {wait: 1000, look: lost}];
    const page = await hiddenRun({hideAt: -1, scriptFor: script, rom: {throttled: false}});
    const card = page.$('banner').textContent;
    check(/connection was lost/.test(card) && /in the background/.test(card), 'both facts: ' + card.slice(0, 300));
  });

  await scenario('a tab that stays hidden over regions that never answer still ends the evidence read on the wall clock (WEB-75)', async function bounded() {
    const stuck = {hideAt: TABLE_AT, rom: {throttled: false, hangFrom: NVS_AT}};
    const page = await hiddenRun(stuck);
    check(evidenceRequests(page).length === 1 && /the read time was used/.test(evidenceSaid(page)), 'the read ended and said why: ' + evidenceSaid(page));
    const unbounded = await hiddenRun({...stuck, mutate: [['EVIDENCE_WALL_MS = 90000', 'EVIDENCE_WALL_MS = 3600000']]});
    check(evidenceRequests(unbounded).length === 0, 'mutation: without the wall bound it is still reading: ' + evidenceSaid(unbounded));
  });
};

if (require.main === module) {
  console.log('usage: node tools/test_page.js hidden\n  the flashing page with its tab in the background (WEB-110)');
  process.exit(process.argv.includes('--help') || process.argv.includes('-h') ? 0 : 2);
}
