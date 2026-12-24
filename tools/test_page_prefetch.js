// @req WEB-39
// Every firmware part a run writes is downloaded whole and size-checked before the board is asked or touched: a 5xx, 429 or dropped
// connection is retried after 0.5, 1.5 and 4 s (Retry-After wins), another status fails at once, and a failed download leaves the
// fake flasher's call log empty (tools/test_page.js runs this).

'use strict';
const {detectPage} = require('./pageharness');

const BUILDS = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const FIRST = 'firmware/first-esp32s3/bootloader-8mb.bin';   // the part whose 503 the owner saw: written before any other
const MEGABYTE = 1048576;

async function run({reply, rom, language, settle = 30000}) {
  const times = [];
  let page;
  page = await detectPage({probe: {mode: 'boot-report'}, builds: BUILDS, lang: language, rom: Object.assign({chip: 'ESP32-S3', flashId: 0x1740ef, manualGate: true}, rom),
    partReply: (name, count) => { times.push([name, page.clock.now]); return reply ? reply(name, count, page) : null; }});
  await page.install('probe', {chip: 'ESP32-S3'});
  await page.clock.advance(5000);
  const asked = page.$('banner').innerHTML.includes('id="flashUse"');   // the question comes first, the downloads after the answer
  if (asked) page.$('flashUse').click();
  await page.clock.advance(settle);
  const untouched = page.writes.length === 0 && page.writes.stray.length === 0;
  const text = page.$('banner').textContent;
  return {page, text, untouched, asked, attempts: times.filter(([name]) => name === FIRST).map(([, at]) => at)};
}
const gaps = attempts => attempts.slice(1).map((at, index) => at - attempts[index]);

module.exports = async function prefetchScenarios({check, scenario}) {
  await scenario('a 503 then a 200 is retried: one download of the rest, one write (WEB-39)', async function retried() {
    const {page, attempts} = await run({reply: (name, count) => (name === FIRST && count === 1 ? {status: 503} : null)});
    check(attempts.length === 2 && gaps(attempts)[0] === 500, 'two attempts 500 ms apart: ' + gaps(attempts));
    check(page.writes.length === 1 && page.writes.stray.length === 0, 'one write: ' + page.writes.length);
    check(page.parts.filter(name => name !== FIRST).every((name, index, rest) => rest.indexOf(name) === index), 'no other part fetched twice: ' + page.parts);
  });

  await scenario('a dropped connection is retried like a 5xx, and three failures still leave room for a fourth attempt', async function dropped() {
    const {page, attempts} = await run({reply: (name, count) => { if (name === FIRST && count < 4) throw new TypeError('Failed to fetch'); return null; }});
    check(attempts.length === 4 && gaps(attempts).join() === '500,1500,4000', 'backoff 0.5, 1.5, 4 s: ' + gaps(attempts));
    check(page.writes.length === 1, 'and the fourth attempt wrote');
  });

  await scenario('a 503 that stays fails before anything is erased or written, in plain words with the file and the status', async function persistent() {
    const {page, text, untouched, attempts} = await run({reply: name => (name === FIRST ? {status: 503} : null)});
    check(attempts.length === 4 && untouched, 'four attempts, the fake flasher call log is empty: ' + attempts.length);
    check(text.includes('The firmware file ' + FIRST + ' could not be downloaded (HTTP 503). Nothing was changed on your board; try again in a minute.'), text);
    check(!/Writing stopped/.test(text) && page.$('writeAgain'), 'not a write failure, and Try again is offered');
    const german = await run({language: 'de', reply: name => (name === FIRST ? {status: 503} : null)});
    check(/konnte nicht geladen werden \(HTTP 503\)\. Auf deinem Board wurde nichts geändert/.test(german.text) && german.untouched, german.text);
  });

  await scenario('a 404 fails at once with no retry, a 403 and a 429 are told apart', async function permanent() {
    const missing = await run({reply: name => (name === FIRST ? {status: 404} : null)});
    check(missing.attempts.length === 1 && missing.untouched && /is not available \(HTTP 404\)\. Nothing was changed on your board/.test(missing.text), missing.text);
    const forbidden = await run({reply: name => (name === FIRST ? {status: 403} : null)});
    check(forbidden.attempts.length === 1 && forbidden.untouched, 'a 403 is not retried: ' + forbidden.attempts.length);
    const limited = await run({reply: (name, count) => (name === FIRST && count === 1 ? {status: 429} : null)});
    check(limited.attempts.length === 2 && limited.page.writes.length === 1, 'a 429 is');
  });

  await scenario('Retry-After sets the wait, capped at 30 s', async function retryAfter() {
    const told = await run({reply: (name, count) => (name === FIRST && count === 1 ? {status: 503, headers: {'retry-after': '7'}} : null)});
    check(gaps(told.attempts).join() === '7000' && told.page.writes.length === 1, 'waited what it said: ' + gaps(told.attempts));
    const long = await run({reply: (name, count) => (name === FIRST && count === 1 ? {status: 503, headers: {'retry-after': '3600'}} : null), settle: 40000});
    check(gaps(long.attempts).join() === '30000', 'an hour is cut to 30 s: ' + gaps(long.attempts));
  });

  await scenario('a part whose size is not the published one is refused before any write', async function size() {
    const {untouched, text, attempts} = await run({reply: name => (name === FIRST ? {bytes: 7} : null)});
    check(attempts.length === 1 && untouched && /bootloader-8mb\.bin is 7 bytes, not the \d+ the page expects\. Nothing was changed/.test(text), text);
  });

  await scenario('a part whose bytes are not the published ones (same size, another sha256) is refused before any write and not retried (WEB-39)', async function hash() {
    const {untouched, text, attempts} = await run({reply: name => (name === FIRST ? {flip: true} : null)});
    check(attempts.length === 1 && untouched && /bootloader-8mb\.bin is not the one this page published \(its checksum differs\)\. Nothing was changed/.test(text), text);
    const german = await run({language: 'de', reply: name => (name === FIRST ? {flip: true} : null)});
    check(german.untouched && /ist nicht die, die diese Seite veröffentlicht hat/.test(german.text), german.text);
    const fine = await run({});
    check(fine.page.writes.length === 1, 'the published bytes pass: ' + fine.page.writes.length);
  });

  await scenario('a set larger than the memory cap is refused before it is downloaded', async function cap() {
    const {page, untouched, text} = await run({rom: {partBytes: 12 * MEGABYTE}});
    check(page.parts.length === 0 && untouched && /more than this page holds in memory \(32 MB\)/.test(text), page.parts.length + ' ' + text);
  });

  await scenario('a download shows no progress of its own, and a write that breaks offers Try again with the parts already held', async function again() {
    const lines = [];
    const {page, text} = await run({rom: {failAt: 1}, reply: (name, count, page) => { lines.push(page.$('progress').querySelector('.msg').textContent); return null; }});
    check(lines.length >= 5 && lines.every(line => !/download/i.test(line)), 'no download progress line: ' + lines);
    check(/Writing stopped/.test(text) && /The board may be incomplete/.test(text) && page.$('writeAgain'), text);
    const fetched = page.parts.length, attempts = page.writes.length;
    page.rom.failAt = undefined;
    page.$('writeAgain').click();
    await page.clock.advance(30000);
    check(page.parts.length === fetched && page.writes.length === attempts + 1, 'no second download: ' + fetched + ' / ' + page.parts.length + ', writes ' + page.writes.length);
  });
};
