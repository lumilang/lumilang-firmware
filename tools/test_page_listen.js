// @req WEB-73
// @req WEB-69
// The button listen card: offered on an e-paper shortlist before any pin is driven, the pins as they arrive, no timeout while the person takes their time,
// a RESET press that restarts the probe under it, and the trace row the result becomes. `node tools/test_page_listen.js` runs it alone.

'use strict';
const {fpSession, probeSteps, API} = require('./pageharness');   // namecheck: ok the harness's own exports
const {BOARD} = require('./test_page_fp');

const EPAPER = {board: 'nm-epd-420', line: 'id=nm-epd-420 ctrl=SSD1683 bus=spi w=400 h=300 sig=2,1,-1,46,4,5,-1,6', why: 'pins match', source: 'shortlist'};
const COLOUR = {board: 'dlc35010r', line: 'id=dlc35010r ctrl=ST7796 bus=spi w=320 h=480 sig=14,13,12,15,2,-1,21', why: 'pins match', source: 'shortlist'};
const ASK_TECH = {kind: 'ask', id: 'ask.tech', question_key: 'step.ask.tech', options: ['epaper', 'colour'], why: ''};
const LISTEN = 'listen pins=auto ms=4000';
const BANNER = 'rst:0x1 (POWERON),boot:0x8 (SPI_FAST_FLASH_BOOT)';

// The DOM stand-in keeps an element's own text, so the card is read part by part.
const plain = page => ['fpListenNote', 'fpListenPins'].map(id => (page.$(id) || {textContent: ''}).textContent).concat(page.step().replace(/<[^>]+>/g, ' ')).join(' ').replace(/\s+/g, ' ').trim();
const inBox = (page, id) => page.step().includes('id="' + id + '"');
const listens = page => page.sim.sent.filter(line => line === LISTEN).length;
const rows = page => page.requests.filter(request => request.url.endsWith('/candidates')).flatMap(request => JSON.parse(request.body).probe || []);
const buttons = page => rows(page).filter(row => row.t === 'buttons');

// A probe that answers `listen` the way a person-driven board would: `chunk(count, sim)` says what the count-th command hears.
function listenProbe(chunk) {
  const base = probeSteps();
  let count = 0;
  return (text, sim) => {
    if (text.startsWith('listen ')) { chunk(count++, sim, text); return true; }
    return base(text, sim);
  };
}
const after = (sim, milliseconds, line) => sim.clock.setTimeout(() => sim.say(line), milliseconds);
const closing = (pressed, encoder = []) => ({t: 'listen', pins: [2, 12, 14], pressed, encoder, ms: 4000});
const press = pin => ({t: 'press', pin, level: 0, ms: 300});
const restart = sim => { sim.say({t: 'board', chip: 'ESP32-S3', cores: 2}); sim.raw(BANNER); };

const session = (chunk, options = {}) => fpSession(Object.assign({fp: BOARD, identify: true, agree: false, steps: listenProbe(chunk),
  svc: fpSession.service({candidates: [options.candidate || EPAPER, EPAPER], steps: options.steps}), page: {lang: options.lang || 'en', mutate: options.mutate || []}}, options.session || {}));

// One person pressing pin 14, then RESET, then pin 12: the facts a run of the card shows, each a way it can fail.
async function resetRun(options = {}) {
  const problems = [];
  const page = await session((count, sim) => {
    if (count === 0) { after(sim, 400, press(14)); sim.clock.setTimeout(() => restart(sim), 1500); } else { after(sim, 300, press(12)); after(sim, 4000, closing([12])); }
  }, options);
  await page.clock.advance(3000);
  if (!page.shows('fpListenDone')) return ['the card left before Done was pressed'];
  const note = page.$('fpListenNote').textContent, pins = page.$('fpListenPins').textContent;
  if (note !== (options.lang === 'de' ? 'Das war RESET, drücke die anderen' : 'That was RESET, press the others')) problems.push('no RESET note: ' + note);
  if (!page.sim.sent.includes('hello') || listens(page) < 2) problems.push('the probe was not asked again: ' + listens(page) + ' listens');
  if (!/12/.test(pins) || !/14/.test(pins)) problems.push('pins lost across the restart: ' + pins);
  page.click('fpListenDone');
  await page.clock.advance(100);
  page.click('fpNo');
  await page.clock.advance(16000);
  const row = buttons(page)[0];
  if (!row || JSON.stringify(row.buttons) !== '[12,14]' || row.reset !== true || 'pin' in row) problems.push('trace row: ' + JSON.stringify(row));
  return problems;
}

module.exports = async function listenScenarios({check, scenario}) {
  await scenario('an e-paper shortlist gets the card before anything is driven; pins show as they arrive and the card waits without a timeout (WEB-73)', async function arrives() {
    const page = await session((count, sim) => { if (count === 0) after(sim, 400, press(14)); after(sim, 4000, closing(count === 0 ? [14] : [])); });
    check(page.$('cards').dataset.card === 'listen' && inBox(page, 'fpListen') && inBox(page, 'fpListenDone') && inBox(page, 'fpListenNone'), 'the listen card: ' + plain(page));
    check(page.sim.sent.indexOf(LISTEN) >= 0 && !page.sim.sent.some(line => /^(lamp|draw|touch|step|rail) /.test(line)), 'listen was sent and nothing was driven: ' + page.sim.sent.slice(-4));
    await page.clock.advance(1000);
    check(page.$('fpListenPins').textContent === 'pin 14', 'the pin shows as it arrives: ' + page.$('fpListenPins').textContent);
    await page.clock.advance(600000);
    check(page.$('cards').dataset.card === 'listen' && listens(page) > 100 && !/fail|stall|time|gave up/i.test(plain(page)), 'ten minutes later the card stands, asking again: ' + listens(page) + ' listens, ' + plain(page));
    page.click('fpListenDone');
    await page.clock.advance(100);
    page.click('fpNo');
    await page.clock.advance(16000);
    check(JSON.stringify(buttons(page)) === '[{"t":"buttons","buttons":[14]}]', 'Done: one trace row with the pins, nothing else: ' + JSON.stringify(buttons(page)));
    check(JSON.stringify(page.requests.filter(request => request.url.endsWith('/evidence') || request.url === API + '/v1/identify').map(request => request.body)).indexOf('buttons') < 0, 'the identify record carries no buttons field');
    const again = await session(() => {}, {steps: [{kind: 'confirm', board: 'nm-epd-420', line: EPAPER.line, why: 'x'}]});
    again.click('fpListenNone');
    await again.clock.advance(100);
    again.click('fpNo');
    await again.clock.advance(16000);
    check(JSON.stringify(buttons(again)) === '[{"t":"buttons","buttons":[],"none":true}]' && listens(again) === 1 && again.$('cards').dataset.card !== 'listen', 'There are none: the row says so, and the card is not offered a second time: ' + JSON.stringify(buttons(again)));
  });

  await scenario('a RESET press shows its note and keeps the pins; the probe is asked hello, then listen again, and the result merges both runs (WEB-73)', async function resets() {
    for (const lang of ['en', 'de']) { const problems = await resetRun({lang}); check(problems.length === 0, lang + ': ' + problems.join('; ')); }
    const sources = [[["else if (parsed.t === 'board' || parsed.t === 'state') restarted();", 'else if (false) restarted();'], ["strap: parseInt(banner[2], 16)}; Listen.restarted(); }", 'strap: parseInt(banner[2], 16)}; }']],
                     [["const wanted = (reply, hello, loop) => stepOf(reply).kind !== 'ask' && !now", "const wanted = (reply, hello, loop) => false && !now"]], [["lines().push(compact({t: 'buttons'", "void (compact({t: 'buttons'"]]];
    for (const mutate of sources) check((await resetRun({mutate})).length > 0, 'mutation: ' + mutate[0][1].slice(0, 50) + ' is caught');
    const link = await session((count, sim) => { if (count === 0) after(sim, 400, press(14)); }, {});
    await link.clock.advance(1000);
    link.sim.say({t: 'state', phase: 'idle'});
    await link.clock.advance(1000);
    check(link.$('fpListenNote').textContent.includes('That was RESET') && link.sim.sent.includes('hello'), 'a state line after the link came back is a restart too: ' + link.$('fpListenNote').textContent);
  });

  await scenario('the card is offered only on an e-paper shortlist, once, with a probe; the technology answer opens it; a refusing probe ends it (WEB-73)', async function offered() {
    const colour = await session(() => {}, {candidate: COLOUR});
    check(colour.$('cards').dataset.card !== 'listen' && listens(colour) === 0, 'a colour shortlist: no card, no command: ' + colour.$('cards').dataset.card);
    const asked = await session(() => {}, {candidate: COLOUR, steps: [ASK_TECH], session: {agree: false}});
    check(asked.$('cards').dataset.card === 'ask' && listens(asked) === 0, 'the technology question comes first, nothing listened: ' + asked.$('cards').dataset.card);
    asked.click('fpAskSize0');
    await asked.clock.advance(2000);
    check(asked.$('cards').dataset.card === 'listen' && listens(asked) === 1, 'answered epaper on a colour shortlist: the card follows: ' + asked.$('cards').dataset.card + ' ' + plain(asked));
    const refused = await session((count, sim) => sim.say({t: 'err', msg: 'unknown command', cmd: LISTEN}));
    await refused.clock.advance(2000);
    check(refused.$('cards').dataset.card !== 'listen' && listens(refused) === 1, 'a probe that does not know listen: the card ends, no loop: ' + refused.$('cards').dataset.card);
    refused.click('fpNo');
    await refused.clock.advance(16000);
    check(JSON.stringify(buttons(refused)) === '[{"t":"buttons","buttons":[],"unavailable":true}]', 'the row says unavailable: ' + JSON.stringify(buttons(refused)));
  });

  await scenario('the card stays inside the information budget of WEB-69, in both languages', async function budget() {
    for (const lang of ['en', 'de']) {
      const page = await session((count, sim) => { if (count === 0) { after(sim, 400, press(14)); sim.clock.setTimeout(() => restart(sim), 1200); } }, {lang});
      await page.clock.advance(2500);
      const head = page.$('cardHead').textContent, body = plain(page);
      const sentences = body.split(/[.!?]\s|[.!?]$/).filter(Boolean).length;
      check(head.split(' ').length <= 8 && body.split(' ').length <= 35 && sentences <= 2 && !page.$('fpBox').innerHTML.includes('<button'), lang + ': ' + head + ' | ' + body + ' | ' + sentences + ' sentences');
    }
  });
};

if (require.main === module) {
  let fails = 0;
  const check = (ok, what) => { if (!ok) fails++; console.log((ok ? '  ok    ' : '  FAIL  ') + what); };
  const scenario = async (name, run) => { console.log(name); try { await run(); } catch (error) { fails++; console.log('  THREW ' + (error && error.stack || error)); } };
  module.exports({check, scenario}).then(() => { console.log(fails ? fails + ' failed' : 'all passed'); process.exit(fails ? 1 : 0); });
}
