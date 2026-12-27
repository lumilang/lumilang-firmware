// @req WEB-24
// @req WEB-34
// @req WEB-39
// @req WEB-106
// @req HW-164
// A board a tester chose installs probe first (DEC-136): one flash lays the probe beside the panel, the probe tests the board's setup line on
// the glass with a tester's answers, and only a passed test lets `boot panel` and the setup line follow. A fake probe and a fake service
// (tools/test_page.js runs this).

'use strict';
const fs = require('fs'), path = require('path');
const {detectPage, fpSession, confirmOnGlass, HELLO, BOARDS_FIXTURE, wiped, blankAddresses} = require('./pageharness');   // namecheck: ok the harness's own export
const {clickValue, offersSend, pressSend} = require('./pageanswer');

const BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const BOARD = 'esp32-4848s040c', LINE = BOARDS_FIXTURE.lines[BOARD].setup;
const NAMES = ['black', 'white', 'grey', 'red', 'green', 'blue', 'cyan', 'magenta', 'yellow', 'other', 'unknown'], WORDS = {blue: 31, red: 63488, green: 2016, white: 65535};
const OPTIONS = {stripes: ['ok', 'garbled', 'dark', 'again', 'unknown'], blue: NAMES, red: NAMES, green: NAMES, white: NAMES, corner: ['tl', 'tr', 'bl', 'br', 'none', 'unknown'], letter: ['ok', 'mirror_x', 'upside_down', 'mirror_y', 'turn_cw', 'turn_ccw', 'transpose', 'transpose_anti', 'none', 'unknown']};
// The test's pictures in the order the page draws them, with the colour a person names for each fill.
const colours = (...named) => [['stripes', 'ok'], ['blue', named[0]], ['white', named[3]], ['red', named[1]], ['green', named[2]], ['corner', 'tl']];
const PICTURE_COMMANDS = ['stripes', 'blue', 'white', 'red', 'green', 'corner'].map(picture => 'draw ' + picture + ' hold=60000').join();
const PICTURE_COUNT = 6;
const GOOD = colours('blue', 'red', 'green', 'white'), SWAPPED = colours('red', 'blue', 'green', 'white'), INVERTED = colours('yellow', 'cyan', 'magenta', 'black');
const PASS = 'not-a-real-pass-4Q';
// A probe from before `draw letter`: its hello has no letter, so the corner square is asked (the page keeps that flow, @req WEB-91).
const CORNER_HELLO = Object.assign({}, HELLO, {letter: false});

// The panel application's door as the page meets it, line for line as panel_setup.c prints them: no console line of any
// firmware carries a MAC (SEC-24), an unconfigured board's `id` is empty, and it repeats `needcfg` while it waits.
// `boot panel` starts it with no settings (with the Wi-Fi of `fromNvs`); a Wi-Fi line and a setup line each store and restart it.
const NO_CONFIGURATION_EVERY_MS = 5000;
function panelDoor(state) {
  // `claims`: a board line carrying a MAC, which no firmware prints - the page must never address its settings with it.
  const announce = simulator => simulator.say(Object.assign({t: 'panel', chip: 'chip' in state ? state.chip : 'ESP32-S3', version: '0.1.0', cfg: state.cfg,
    id: state.cfg === 'stored' ? 'fallback' : '', panel: '0x0', wifi: state.wifi}, state.claims ? {mac: state.claims} : {}));
  const unset = simulator => {
    if (state.cfg === 'stored' || !state.up || state.mute) return;   // `mute`: it says nothing at all until it is asked
    simulator.say(Object.assign({t: 'needcfg', why: 'no stored configuration', note: "no board is known, so no pin is driven and Wi-Fi is off. Send one with 'setup ...' and it will restart into it."}, state.claims ? {mac: state.claims} : {}));
    simulator.clock.setTimeout(() => unset(simulator), NO_CONFIGURATION_EVERY_MS);
  };
  // `quiet`: the port was still closed when the panel came up, so the page hears nothing until it asks - a tester's run.
  const restart = simulator => simulator.clock.setTimeout(() => { if (!state.quiet) announce(simulator); unset(simulator); }, 1500);
  return (text, simulator) => {
    if (text === 'boot panel') {
      simulator.say({t: 'boot', to: 'panel', slot: 'ota_0', at: 0x20000});
      state.up = true;
      restart(simulator);
      return true;
    }
    if (!state.up) return false;
    if (text === 'id') announce(simulator);
    else if (text === 'hello') simulator.say({t: 'hello', fwk: 'panel', fw: '0.1.0', build: '0123456789abcdef'});
    else if (text.startsWith('setup ')) {
      if (text.startsWith('setup ssid=')) state.wifi = true; else state.cfg = 'stored';
      simulator.say({t: 'setup', stored: true, note: 'saved'});
      if (state.rollback) {   // an unconfirmed image: the reset boots the probe again, and nothing that boot stored is in force
        state.up = false;
        state.cfg = 'none';   // the panel that took the line never confirmed, so the next start is as unconfigured as the first
        simulator.clock.setTimeout(() => simulator.say({t: 'board', chip: 'ESP32-S3'}), 1500);
      } else restart(simulator);
    } else return false;
    return true;
  };
}

// The probe's side: `lamp map` stages, `draw` asks its question, `boot panel` starts the panel beside it (`door`: a panelDoor that takes the later lines).
function probe(door) {
  return (text, simulator) => {
    const words = text.split(' ');
    if (door && door(text, simulator)) return true;
    if (text === 'boot panel') {
      simulator.say({t: 'boot', to: 'panel', slot: 'ota_0', at: 0x20000});
      simulator.mode = 'panel';
      simulator.clock.setTimeout(() => simulator.say({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: '', panel: '0x0'}), 1500);
    } else if (words[0] === 'lamp' && words[1] === 'map') simulator.say({t: 'lamp_map', id: BOARD, ready: text !== 'lamp map clear'});
    else if (words[0] === 'touch') simulator.say(Object.assign({t: 'touch', bus: words[1], outcome: 'passed', hits: []}, simulator.touchRecord));   // a planted record: a test sets sim.touchRecord
    else if (words[0] === 'draw') {
      simulator.say({t: 'panel', board: 'map', up: true});
      simulator.ask('draw.' + words[1], 'What do you see?', OPTIONS[words[1]], value => simulator.say({t: 'draw', pattern: words[1], drawn: true, answer: value, rgb565: WORDS[words[1]] || 0, swap_applied: 0}));
    } else return false;
    return true;
  };
}

const flip = (line, key) => line.replace(new RegExp(key + '=([01])'), (whole, value) => key + '=' + (value === '0' ? '1' : '0'));
const REPAIRED = flip(LINE, 'bgr');
// The fleet API's answer to an attempt: the heuristic candidate, `line` as given.
const service = (line, source = 'heuristic') => {
  const base = fpSession.service();
  return async (url, init) => (url.endsWith('/candidates') ? {status: 200, body: {experimental: true, step: {kind: 'none', why: ''},
    candidates: line ? [{board: BOARD, line, source, why: 'the last attempt showed colour.swapped: bgr flipped'}] : []}} : base(url, init));
};

const inBox = (page, id) => page.step().includes('id="' + id + '"');
const inBanner = (page, id) => page.$('banner').innerHTML.includes('id="' + id + '"');
const words = page => page.stepText().replace(/\s+/g, ' ').trim();
const driven = page => page.sim.sent.filter(line => /^draw /.test(line));
const mapped = page => page.sim.sent.filter(line => /^lamp map /.test(line));
const started = page => page.sim.sent.includes('boot panel');
// @req WEB-111. The panel was started and the card says why: a start alone passed while a skipped test was called a pass.
const PASSED = /The test passed/, UNTESTED = /The panel software checks the screen itself/;
const startedSaying = (page, sentence) => started(page) && sentence.test(words(page)) && (sentence === PASSED || !PASSED.test(words(page)));
const setups = page => page.sim.sent.filter(line => line.startsWith('setup '));
const pick = (page, id) => page.$('boardList').querySelectorAll('[data-pick]').concat(page.$('pickUnsupported').querySelectorAll('[data-pick]')).find(button => button.dataset.pick === id).click();

async function until(page, id, where = inBox, limit = 120) {
  for (let spent = 0; spent < limit && !where(page, id); spent++) await page.clock.advance(250);
  return where(page, id);
}
async function answer(page, pattern, value) {
  await until(page, 'fpAnswer0');
  clickValue(page, value);
  await page.clock.advance(300);
}
// A page with a board picked and Install pressed: the flash is done and the probe is up.
async function installed(options = {}) {
  const page = await detectPage(Object.assign({probe: {mode: 'boot-report', hello: options.hello || CORNER_HELLO, steps: probe()}, builds: BUILDS, service: service(options.repaired)}, options.page));
  pick(page, options.board || BOARD);
  await page.install('new', {chip: (options.page && options.page.rom && options.page.rom.chip) || 'ESP32-S3'});
  return page;
}
async function consented(options) {
  const page = await installed(options);
  await until(page, 'testTry');
  return page;
}
async function drawn(page, ...answers) {
  page.click('testTry');
  await page.clock.advance(300);
  for (const [pattern, value] of answers) await answer(page, pattern, value);
  await page.clock.advance(500);
  if (inBox(page, 'touchTry') && !page.holdTouch) { page.click('touchTry'); await page.clock.advance(800); }   // the touch test after the picture, its taps the fake's
}
// Keep on the keep card, then the touch test the fake's taps pass.
async function kept(page) {
  page.click('testKeep');
  await page.clock.advance(300);
  if (inBox(page, 'touchTry')) { page.click('touchTry'); await page.clock.advance(800); }
}
// The panel is up: its settings go by themselves, and where the page asks first the person presses Send, once.
async function sendWhenOffered(page) {
  if (await until(page, 'sendCfg', shown => offersSend(shown) || setups(shown).length > 0, 60)) pressSend(page);
  await page.clock.advance(5000);
}
const requested = (page, tail) => page.requests.filter(request => request.method === 'POST' && request.url.endsWith(tail));

async function passScenarios({check, scenario}) {
  await scenario('a picked board is flashed with the probe beside its panel, the test passes on a tester’s answers, then `boot panel` and the line (DEC-136)', async function passes() {
    const page = await installed();
    check(page.writes.length === 1 && wiped(page.writes[0]), 'one write, the old data cleared: ' + page.writes.length);
    const addresses = page.writes[0].addresses.filter(address => !blankAddresses(page.writes[0]).includes(address));
    check(addresses.length === 5 && !addresses.some(address => address >= 0x9000 && address < 0xf000) && page.parts.some(part => /first-esp32s3\/probe\.bin$/.test(part)) && !page.parts.some(part => /nvs/.test(part)),
          'the first-flash layout, the probe beside the panel, no NVS: ' + addresses.map(address => address.toString(16)) + ' ' + page.parts.join(' '));
    check(await until(page, 'testTry') && words(page).includes("Testing your board's settings first."), 'the board is asked about before anything is driven: ' + words(page));
    check(driven(page).length === 0 && !started(page), 'nothing is driven and no panel starts before a tester agrees');
    check(/These pins|drives pins .*18.*21.*38/.test(words(page)) && /4, 5, 6, 7/.test(words(page)), 'the card names the pins, the data lines too: ' + words(page));
    await drawn(page, ...GOOD);
    const sent = page.sim.sent;
    check(driven(page).join() === PICTURE_COMMANDS && mapped(page)[0] === 'lamp map clear' && mapped(page)[1].startsWith('lamp map id=' + BOARD + ' ') &&
          sent.indexOf(mapped(page)[1]) < sent.indexOf(driven(page)[0]), 'the map is staged, then the stripes, the four fills and the corner: ' + driven(page).join());
    check(startedSaying(page, PASSED) && sent.indexOf('boot panel') > sent.indexOf('draw corner hold=60000'), '`boot panel` comes after the last answer');
    await page.clock.advance(8000);
    check(!offersSend(page), 'the board whose address was read is asked for no further press (WEB-115)');
    check(setups(page).length === 1 && setups(page)[0].startsWith('setup mac=' + page.sim.mac + ' ' + LINE) && !/ ssid=| pass=/.test(setups(page)[0]),
          'then the board’s line, with no Wi-Fi on it (WEB-57): ' + setups(page).map(line => line.replace(/pass=\S+/, 'pass=*')));
    check(page.writes.length === 1, 'and nothing is flashed again');
  });

  await scenario('a borrowed board stages borrow=1 for the probe, and a board that borrows nothing never does (HW-164)', async function borrows() {
    const cards = BOARDS_FIXTURE.boards.map(card => (card.id === BOARD ? Object.assign({}, card, {borrowed: true}) : card));
    const lent = await installed({page: {boards: {cards, lines: BOARDS_FIXTURE.lines}}});
    await until(lent, 'testTry');
    await drawn(lent, ...GOOD);
    check(mapped(lent).slice(1).join(' ').split(' ').includes('borrow=1') && mapped(lent).every(line => line.length <= 95), 'the staged map carries borrow=1: ' + mapped(lent).join(' | '));
    const plain = await installed();
    await until(plain, 'testTry');
    await drawn(plain, ...GOOD);
    check(!mapped(plain).join(' ').includes('borrow'), 'an ordinary board stages no borrow word: ' + mapped(plain).join(' | '));
    check(pure.mapLines(LINE + ' borrow=1').join(' ').includes(' borrow=1') && !pure.mapLines(LINE).join(' ').includes('borrow'), 'only a line that says borrow stages it');
  });

  await scenario('the question before the write says the probe runs first and what is erased (DEC-131), in German too', async function asks() {
    for (const [language, head, erased] of [['en', "Testing your board's settings first.", /are erased/], ['de-DE', 'Wir prüfen zuerst die Einstellungen deines Boards.', /werden gelöscht/]]) {
      const page = await detectPage({lang: language, probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: probe()}, builds: BUILDS, rom: {chip: 'ESP32-S3', flashId: 0x1740ef, manualGate: true}, service: service()});
      pick(page, BOARD);
      await page.install('new');
      await page.clock.advance(5000);
      const text = page.$('banner').textContent;
      check(page.writes.length === 0 && text.includes(head) && erased.test(text), language + ': asked, nothing written, probe first: ' + text);
      page.$('flashNot').click();
      await page.clock.advance(5000);
      check(page.writes.length === 0 && !started(page), language + ': Not this board writes nothing');
    }
  });

  await scenario('a failed test installs nothing: no `boot panel`, no line, and the card offers the test again, the list or stop', async function fails() {
    for (const [pattern, value, pictures] of [['colours', 'all black', colours('black', 'black', 'black', 'black')], ['colours', 'a dead channel', colours('black', 'red', 'green', 'yellow')], ['corner', 'none', GOOD.slice(0, 5).concat([['corner', 'none']])]]) {
      const page = await consented();
      await drawn(page, ...pictures);
      await page.clock.advance(60000);
      check(inBox(page, 'fpTestFailed') && inBox(page, 'testAgain') && inBox(page, 'testPicker') && page.$('cardBack').textContent === '‹ Stop' && !started(page) && setups(page).length === 0,
            pattern + ' ' + value + ': the card, no panel, no line: ' + words(page));
      check(pattern !== 'colours' || words(page).includes('The colours you named do not fit'), value + ': the colour failure says so');
      check(!inBox(page, 'fpUse') && !page.sim.sent.some(line => line === 'boot panel') && page.writes.length === 1, 'and no install button, no second write');
    }
  });

  await scenario('Test again asks for consent again before it drives anything', async function again() {
    const page = await consented();
    await drawn(page, ...colours('other', 'other', 'other', 'other'));
    const before = driven(page).length;
    page.click('testAgain');
    await page.clock.advance(2000);
    check(inBox(page, 'testTry') && driven(page).length === before, 'a new consent card, nothing driven yet');
    await drawn(page, ...GOOD);
    check(startedSaying(page, PASSED), 'and a pass starts the panel');
  });

  await scenario('a board that does not answer as the probe is not tested and not started', async function noHello() {
    const page = await installed({page: {probe: {mode: 'boot-report', hello: null, steps: probe()}}});
    await page.clock.advance(30000);
    check(inBox(page, 'fpTestFailed') && /did not answer as the probe/.test(words(page)) && !started(page) && driven(page).length === 0, words(page));
  });

  await scenario('Stop at the consent card writes and drives nothing more, and busy lifts', async function stopConsent() {
    const page = await consented();
    check(page.$('installGo').disabled === true, 'while the test waits, Install is disabled');
    page.click('cardBack');
    await page.clock.advance(20000);
    check(driven(page).length === 0 && !started(page) && setups(page).length === 0 && page.writes.length === 1 && page.$('installGo').disabled === false, 'nothing more, Install usable again');
  });

}

// What a held pass is worth: the board that passed is installed, not written and tested again, and a page that holds no
// pass for it says so instead of stopping with a log line.
async function passHeldScenarios({check, scenario}) {
  // @req WEB-24 @req HW-107 - an install on 2026-12-25 answered six pictures and passed all four touch corners, and the page
  // then put the same pictures again. A pass was held as the setup line it passed with and recognised by comparing whole
  // strings, so the touch keys those passing taps write into the line (HW-107) made the board that passed look like one
  // that had not: the next press wrote the probe beside the panel again, to test what the person had already answered.
  await scenario('a board that passed with its touch keys corrected is not written and tested a second time (WEB-24, HW-107)', async function passedOnce() {
    const probeParts = run => run.parts.filter(part => /first-esp32s3\/probe\.bin$/.test(part)).length;
    const page = await installed();
    await until(page, 'testTry');
    page.sim.touchRecord = {corrected: {tswap_xy: 0, tmirror_x: 1, tmirror_y: 0}};
    await drawn(page, ...GOOD);
    if (inBox(page, 'fpTouchFixed')) page.click('fpTouchGo');
    await sendWhenOffered(page);
    check(driven(page).length === PICTURE_COUNT && startedSaying(page, PASSED) && probeParts(page) === 1 && setups(page).length === 1,
          'the pictures and the taps passed once, on one write of the probe: ' + driven(page).length + ' pictures, ' + probeParts(page) + ' probe images, ' + setups(page).length + ' lines');
    check(setups(page)[0].includes('tmirror_x=1'), 'and the line the board was given carries the key its taps called for: ' + setups(page)[0]);
    page.click('installGo');
    await page.clock.advance(40000);
    check(probeParts(page) === 1, 'pressing Install again does not write the probe back to test the same board again: ' + probeParts(page) + ' probe images');
    check(setups(page).every(line => line.includes('tmirror_x=1')), 'and every line it is given still carries that key: ' + setups(page).join(' | '));
  });

  // The guard that holds `boot panel` back used to stop with a log line and nothing on the screen, which is a dead end: the
  // person is left on a card whose buttons look like the way on and are not. Recreated here by a page that recognises no
  // pass, as the published page did for a board whose taps had corrected its line.
  await scenario('a page that recognises no pass says which board it has no pass for, instead of stopping silently', async function saysNoPass() {
    const page = await installed({page: {mutate: [['passed: (board, line) =>', 'passed: (board, line) => false && ']]}});
    await until(page, 'testTry');
    await drawn(page, ...GOOD);
    await page.clock.advance(8000);
    check(!started(page) && setups(page).length === 0, 'nothing is started and nothing is sent: ' + page.sim.sent.filter(line => line === 'boot panel').length + ' starts');
    check(/has not passed Guition ESP32-4848S040/.test(page.$('banner').textContent), 'and the page says which board it has no pass for: ' + page.$('banner').textContent.slice(0, 200));
  });
}

async function pickScenarios({check, scenario}) {
  // @req WEB-98
  await scenario('a retry after a pick asks for the line in the one session the first pick opened, and the test goes on in it (WEB-98)', async function oneSession() {
    const page = await consented();
    const asks = () => page.boardRequests.filter(request => request.method === 'POST');
    check(asks().length === 1 && page.boards.sessions.length === 1 && !('session' in JSON.parse(asks()[0].body)), 'the first pick opens one session: ' + asks().map(request => request.body));
    page.click('cardBack');
    await page.clock.advance(20000);
    await page.install('new');
    await until(page, 'testTry');
    const [first, second] = asks();
    check(asks().length === 2 && page.boards.sessions.length === 1 && JSON.parse(second.body).session === page.boards.sessions[0].id && second.headers.authorization === 'Bearer ' + page.boards.sessions[0].key,
          'the retry names that session with its key and opens no other: ' + asks().length + ' asks, ' + page.boards.sessions.length + ' sessions');
    await drawn(page, ...GOOD);
    check(startedSaying(page, PASSED) && mapped(page)[1].startsWith('lamp map id=' + BOARD + ' ') && requested(page, '/v1/setups').length === 0, 'the screen test ran with the board\'s line and no other session was made');
  });

  await scenario('a session the service no longer knows does not stall the pick: the line is asked once more without it (WEB-98)', async function forgotten() {
    const page = await consented();
    page.boards.sessions.length = 0;
    page.click('cardBack');
    await page.clock.advance(20000);
    await page.install('new');
    await until(page, 'testTry');
    check(page.boardRequests.filter(request => request.method === 'POST').length === 3 && inBox(page, 'testTry') && page.boards.sessions.length === 1, 'refused once, asked again, the card is up: ' + page.boardRequests.map(request => request.method));
  });
}

// The CrowPanel 1.28 rotary as a tester's install of 2026-11-26 met it: the line the service gave it then (no invert, bgr or mirror), its card
// in the list, and a fake service that answers with the fleet API's own rule table (lumilang-tools nextLine).
const ROTARY = 'elecrow_crowpanel_128_rotary', ROTARY_LINE = 'id=' + ROTARY + ' ctrl=GC9A01 bus=spi w=240 h=240 dw=0 sig=10,11,-1,9,3,14,46 tsda=6 tscl=7 trst=13 tctrl=CST816 dmm=46 pwr=1:1';

// A rotary board whose shipped line needs every repair, and its touch test taken to the point where the taps have been answered.
const shipped = ROTARY_LINE.replace(' tsda=', ' mirror_x=1 bgr=1 invert=1 tsda=') + ' tmirror_x=1';
const shippedOptions = async lang => { const options = await rotaryOptions(lang); options.page.boards.lines[ROTARY].setup = shipped; return options; };
const touched = async (record, skip) => {
  const page = await consented(await shippedOptions());
  page.holdTouch = true;
  await drawn(page, ...GOOD.slice(0, 5).concat([['letter', 'ok']]));
  const card = inBox(page, 'touchTry') && inBox(page, 'touchSkip') && !started(page);
  page.sim.touchRecord = record;
  page.click(skip ? 'touchSkip' : 'touchTry');
  await page.clock.advance(800);
  return {page, card};
};
async function rotaryOptions(lang) {
  const rules = await import(require('url').pathToFileURL(path.join(__dirname, '..', 'lumilang-tools', 'packages', 'board-fingerprint', 'setup.js')).href);
  const ruled = async (url, init) => {
    if (!url.endsWith('/candidates')) return fpSession.service()(url, init);
    const attempt = JSON.parse(init.body).attempts[0], next = rules.nextLine(attempt.line, attempt.observations);
    return {status: 200, body: {experimental: true, step: {kind: 'none', why: ''}, candidates: next.ok && next.line ? [{board: ROTARY, line: next.line, source: 'heuristic', why: next.flip.join(', ')}] : []}};
  };
  const card = {id: ROTARY, name: 'Elecrow CrowPanel 1.28 Rotary', maker: 'Elecrow', chip: 'ESP32-S3', controller: 'GC9A01', bus: 'spi', w: 240, h: 240, inch: 1.28, touch: true,
                tier: 'experimental', shape: 'round', status: 'ready', reason: null, confirmations: 0, attribution: {source: 'https://elecrow.com/wiki/CrowPanel_1.28inch-HMI_ESP32_Rotary_Display.html', sources: []}};
  const boards = {cards: BOARDS_FIXTURE.boards.concat([card]), lines: Object.assign({}, BOARDS_FIXTURE.lines, {[ROTARY]: {setup: ROTARY_LINE, source: card.attribution.source, experimental: true}})};
  return {board: ROTARY, hello: HELLO, page: Object.assign({boards, service: ruled}, lang ? {lang} : {})};
}
const rotaryFills = named => colours(...named).slice(1, 5);
// One fault on the rotary's glass, from the pick to the panel started on the flags the rule table flipped.
async function rotaryRepair(check, [fault, seenFills, letter, changed]) {
  const page = await consented(await rotaryOptions());
  await drawn(page, ...[['stripes', 'garbled']].concat(seenFills, [['letter', letter]]));
  check(inBox(page, 'fpRepairAsk') && requested(page, '/candidates').length === 0 && !started(page), fault + ': the repair is offered, not a failed test: ' + words(page));
  page.click('repairYes');
  await page.clock.advance(500);
  check(requested(page, '/candidates').length === 1 && JSON.parse(requested(page, '/candidates')[0].body).attempts[0].line === ROTARY_LINE, fault + ': asked of the service for the chosen line');
  check(inBox(page, 'testTry') && words(page).includes('We changed ' + changed + '.'), fault + ': the flipped flags get their own consent card: ' + words(page));
  await drawn(page, ...GOOD.slice(0, 5).concat([['letter', 'ok']]));
  check(inBox(page, 'testKeep') && words(page).includes('We changed ' + changed + '. Keep this?') && !started(page), fault + ': kept only on a tester’s word: ' + words(page));
  await kept(page);
  await sendWhenOffered(page);
  const sent = (setups(page)[0] || '').split(' ');
  check(startedSaying(page, PASSED) && setups(page).length === 1 && sent.includes('id=' + ROTARY) && sent.includes('sig=10,11,-1,9,3,14,46') && changed.split(', ').every(word => sent.includes(word)) && page.writes.length === 1,
        fault + ': the panel starts on the flipped line, the pins as chosen, one flash: ' + sent.join(' '));
}

// @req WEB-106 @req HW-107 - the touch test the install runs after the picture, on the rotary's shipped line (its touch mirrored alone).
async function touchScenarios({check, scenario}) {
  const keysOf = page => (setups(page)[0] || '').split(' ').filter(word => /^t(swap_xy|mirror_x|mirror_y)=/.test(word)).join(' ');
  await scenario('after the picture the touch test runs by default: its taps set the touch-only keys, a correction is said, the line follows (WEB-106)', async function touchByDefault() {
    for (const [name, corrected, keys] of [['as the board file says', {tmirror_x: 1}, 'tmirror_x=1'], ['swapped', {tswap_xy: 1}, 'tswap_xy=1'], ['mirrored up-down', {tmirror_y: 1}, 'tmirror_y=1'],
                                           ['swapped and mirrored', {tswap_xy: 1, tmirror_x: 1}, 'tswap_xy=1 tmirror_x=1'], ['upright after all', null, '']]) {
      const {page, card} = await touched(Object.assign({outcome: 'passed'}, corrected ? {corrected: Object.assign({tswap_xy: 0, tmirror_x: 0, tmirror_y: 0}, corrected)} : {}));
      check(card && page.sim.sent.includes('touch i2c sda=6 scl=7 ctrl=CST816 rst=13'), name + ': asked first, then the line’s own touch part is tapped: ' + page.sim.sent.filter(line => line.startsWith('touch')));
      if (corrected) {
        check(inBox(page, 'fpTouchFixed') && words(page).includes('Touch was mirrored – corrected.') && !started(page), name + ': the correction is said: ' + words(page));
        page.click('fpTouchGo');
      }
      await sendWhenOffered(page);
      check(startedSaying(page, PASSED) && keysOf(page) === keys, name + ': the panel gets the keys the taps call for: ' + keysOf(page) + ' in ' + setups(page)[0]);
    }
  });
  await scenario('touch that misses offers again or skip; skipping either test starts the panel, which checks itself (WEB-106)', async function touchSkips() {
    const {page} = await touched({outcome: 'failed', hits: [{id: 'top-left', hit: false, x: 5, y: 5, dx: 40, dy: 40, misses: 1}]});
    check(inBox(page, 'fpTouchTrialFailed') && !started(page), 'a failed touch test says so: ' + words(page));
    // R67: no tap at all is no answer: the card says no touch arrived and offers the test again, never a touch fault.
    const untouched = (await touched({outcome: 'failed', hits: []})).page;
    check(inBox(untouched, 'fpTouchTrialFailed') && words(untouched).includes('No touch arrived') && !/missed/.test(words(untouched)) && inBox(untouched, 'touchTry') && inBox(untouched, 'touchSkip') && !started(untouched),
          'no tap at all: no touch arrived, try again or skip: ' + words(untouched));
    const silent = (await touched({outcome: 'untestable', cause: 'no_driver'})).page;
    check(inBox(silent, 'fpTouchTrialFailed') && words(silent).includes('could not run') && !started(silent), 'a touch test that could not run says that, not a miss: ' + words(silent));
    page.click('touchSkip');
    await sendWhenOffered(page);
    check(startedSaying(page, /The pictures passed, but touch did not/) && keysOf(page) === 'tmirror_x=1', 'skipped after a failure: the board file’s keys stay: ' + setups(page)[0]);
    const skipped = (await touched(null, true)).page;
    await skipped.clock.advance(8000);
    check(startedSaying(skipped, /Touch was not tested/) && !skipped.sim.sent.some(line => line.startsWith('touch ')), 'skipped touch: nothing tapped, the panel starts');
    const noPicture = await consented(await shippedOptions());
    check(inBox(noPicture, 'testSkip'), 'the picture test offers Skip');
    noPicture.click('testSkip');
    await sendWhenOffered(noPicture);
    check(startedSaying(noPicture, UNTESTED) && driven(noPicture).length === 0 && setups(noPicture)[0].includes(' invert=1 '), 'skipped picture: nothing drawn, the panel starts on the shipped line: ' + setups(noPicture)[0]);
    const german = await consented(await shippedOptions('de-DE'));
    german.holdTouch = true;
    check(/Diesen Test überspringen/.test(words(german)), 'Skip in German: ' + words(german));
    await drawn(german, ...GOOD.slice(0, 5).concat([['letter', 'ok']]));
    check(/Tippe auf jedes Quadrat/.test(words(german)) && /Diesen Test überspringen/.test(words(german)), 'the touch card in German: ' + words(german));
  });
}

// The run a tester hit on 2026-12-25: an Elecrow CrowPanel ESP32 Terminal 3.5" picked from the list and flashed
// without a detection run. Its panel came up while the port was still closed, so the page only ever heard it answer
// `id`, with `cfg":"none"`, an empty id and - as no firmware prints one (SEC-24) - no MAC. The page gated every
// identity path on that field, waited 9 s, and told him the board had not said who it is; he reset twice and stayed stuck.
const USER_RUN = {board: 'dlc35010r', page: {rom: {chip: 'ESP32-S3', flashId: 0x1640ef}}};
// `asks`: the ROM loader gave no address, the one case where the page asks before it sends.
async function handedOver(options = {}) {
  const door = {up: false, cfg: 'none', wifi: false, quiet: options.quiet !== false, mute: !!options.mute, claims: options.claims || null};
  const page = await installed(Object.assign({}, USER_RUN, options, {page: Object.assign({}, USER_RUN.page, options.page,
    options.asks ? {rom: Object.assign({}, USER_RUN.page.rom, {macUnreadable: true})} : {}, {probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: probe(panelDoor(door))}})}));
  await until(page, 'testTry');
  await drawn(page, ...GOOD);
  await until(page, 'sendCfg', shown => offersSend(shown) || setups(shown).length > 0);
  // The card is two elements: `sendNote` holds what the board said, `sendBox` the buttons.
  return {page, door, said: page.$('sendNote').innerHTML, card: page.$('sendBox').innerHTML, note: page.$('progress').querySelector('.msg').textContent};
}

// The one MAC the page may use is the chip's own, read by the esptool loader over the wire (SEC-24 leaves that read alone).
async function addressScenarios({check, scenario}) {
  // @req SEC-24 @req WEB-24 - the panel compares a `setup mac=` with its own and refuses a line addressed to another
  // board, so the only MAC that may reach that word is the one the loader read off this chip over the wire.
  await scenario('the settings are addressed with the MAC read off this chip, never one a board line claims, and go unaddressed when the chip does not answer (WEB-24)', async function addressed() {
    const claimed = await handedOver({claims: '7C:DF:A1:00:48:48'});
    await sendWhenOffered(claimed.page);
    const line = setups(claimed.page)[0] || '';
    check(line.startsWith('setup mac=' + claimed.page.sim.mac + ' '), 'the chip the loader read addresses it: ' + line.slice(0, 60));
    check(!line.includes('7C:DF:A1:00:48:48'), 'and the MAC a line claimed never reaches that word: ' + line.slice(0, 80));
    const unread = await handedOver({page: {rom: {chip: 'ESP32-S3', flashId: 0x1640ef, macUnreadable: true}}});
    await sendWhenOffered(unread.page);
    const blind = setups(unread.page)[0] || '';
    check(blind.startsWith('setup id=') && !/\bmac=/.test(blind), 'a chip that does not answer gets its settings unaddressed, which the panel accepts: ' + blind.slice(0, 60));
    check(unread.page.$('flashLog').textContent.includes('mac ending unknown'), 'and the report says the page has no MAC rather than borrowing one');
  });
}

async function handoverScenarios({check, scenario}) {
  await scenario('a tester’s run: a panel answering `id` with no settings and no MAC is heard, named here and working, and set up (WEB-57, WEB-105)', async function here() {
    const run = await handedOver();
    const report = run.page.$('flashLog').textContent, tail = run.page.sim.mac.split(':').slice(-3).join(':');
    const before = run.page.sim.sent.slice(0, run.page.sim.sent.findIndex(line => line.startsWith('setup mac=')));
    check(before.length > 0 && !before.slice(before.indexOf('boot panel')).includes('id'), 'the panel’s own `needcfg` was enough: the page never had to poll: ' + before.slice(-3).join(' | '));
    check(report.includes('mac ending ' + tail) && !report.includes(run.page.sim.mac),
          'and the report ties the run to the board by the MAC the ROM loader read, never the whole one: ' + report.split('\n').find(line => /mac ending/.test(line)));
    check(!/did not say who it is|has not said who it is/.test(run.said + ' ' + run.note), 'nothing calls the board silent: ' + run.note + ' | ' + run.said.slice(0, 400));
    check(!offersSend(run.page), 'and the board whose address was read is not asked about again (WEB-115): ' + run.card.slice(0, 200));
    await run.page.clock.advance(60000);
    check(setups(run.page).length === 1 && setups(run.page)[0].startsWith('setup mac=' + run.page.sim.mac + ' ') && run.door.cfg === 'stored',
          'the line goes once, addressed to the board the ROM read, and the panel stores it: ' + setups(run.page).join(' | ') + ' ' + run.door.cfg);
  });

  await scenario('a board whose address the loader did not give: the page says why it asks, and nothing goes before the press (WEB-115)', async function unread() {
    const run = await handedOver({asks: true});
    check(/Your board is here and working/.test(run.said) && /could not read this board&#39;s address/.test(run.said), 'the reason stands on the card: ' + run.said.slice(0, 500));
    check(/Your panel is running, with no settings yet/.test(run.note), 'and the progress line says what is true: ' + run.note);
    await run.page.clock.advance(60000);
    check(setups(run.page).length === 0, 'a minute later nothing has gone by itself: ' + setups(run.page).join(' | '));
    await sendWhenOffered(run.page);
    check(setups(run.page).length === 1 && run.door.cfg === 'stored', 'the press sends it: ' + setups(run.page).length + ' ' + run.door.cfg);
  });

  await scenario('a tester’s run in German, and a page that gates the panel on a MAC no firmware prints is caught', async function hereGerman() {
    const german = await handedOver({asks: true, page: {lang: 'de'}});
    check(/Dein Board ist da und funktioniert/.test(german.said) && /konnte die Adresse dieses Boards nicht lesen/.test(german.said) && !/nicht gesagt, wer es ist/.test(german.said), 'in German: ' + german.said.slice(0, 400));
    const gated = await handedOver({page: {mutate: [['          onPanelIdentity(msg);', '          if (msg.mac) onPanelIdentity(msg);'],
      ["        onPanelIdentity(Object.assign({chip: S.chip, id: ''}, S.lastPanel, {t: 'needcfg', cfg: 'none'}));",
       "        if (msg.mac) onPanelIdentity(Object.assign({chip: S.chip, id: ''}, S.lastPanel, {t: 'needcfg', cfg: 'none'}));"]]}});
    check(!/here and working/.test(gated.said) && setups(gated.page).length === 0,
          'mutation: a page waiting for that field never hears the board and sends nothing, which is what he was stuck on: ' + gated.said.slice(0, 300) + ' | ' + gated.note);
  });

  await scenario('a panel that says nothing until it is asked is still heard: the answer to `id` is the announcement (WEB-105)', async function polled() {
    const run = await handedOver({mute: true, asks: true});
    check(run.page.sim.sent.filter(line => line === 'id').length >= 1, 'the page asked: ' + run.page.sim.sent.filter(line => line === 'id').length + ' `id` polls');
    check(/Your board is here and working/.test(run.said) && !/did not say who it is/.test(run.said), 'and the answer to one poll is enough: ' + run.said.slice(0, 300));
    await sendWhenOffered(run.page);
    check(setups(run.page).length === 1 && run.door.cfg === 'stored', 'the line goes and the panel stores it: ' + setups(run.page).length + ' ' + run.door.cfg);
  });

  await scenario('the panel repeating `needcfg` every five seconds changes nothing the person is looking at (WEB-57)', async function repeats() {
    const run = await handedOver({asks: true});
    const send = run.page.$('sendCfg');
    await run.page.clock.advance(11000);   // two more `needcfg` lines
    check(run.page.$('sendCfg') === send, 'the button is the same element, so More stays open and a press still reaches it');
    check(setups(run.page).length === 0, 'and no repeat sends anything: ' + setups(run.page).join(' | '));
    run.page.click('sendStop');
    await run.page.clock.advance(11000);
    check(/Stopped/.test(run.page.$('progress').querySelector('.msg').textContent) && run.page.$('sendBox').innerHTML === '',
          'and Stop stays stopped, with no warning drawn over it every five seconds: ' + run.page.$('progress').querySelector('.msg').textContent + ' | ' + run.page.$('sendBox').innerHTML.slice(0, 200));
  });

  await scenario('Listen again asks a board that answers only when asked, instead of waiting on a page that heard it once (WEB-105)', async function listenAgain() {
    const run = await handedOver({mute: true, asks: true});
    const asked = run.page.sim.sent.filter(line => line === 'id').length;
    run.page.click('listenAgain');
    await run.page.clock.advance(4000);
    check(run.page.sim.sent.filter(line => line === 'id').length > asked, 'it polls again: ' + asked + ' then ' + run.page.sim.sent.filter(line => line === 'id').length);
    check(/Your board is here and working/.test(run.page.$('sendNote').innerHTML), 'and the card comes back: ' + run.page.$('sendNote').innerHTML.slice(0, 200));
  });

  await scenario('Where the page asks, Send is the one press, and Listen again waits inside More where listening cannot help (WEB-57, WEB-108)', async function onePress() {
    const run = await handedOver({asks: true});
    const beforeMore = run.card.slice(0, run.card.indexOf('<details'));
    check(beforeMore.includes('id="sendCfg"') && !beforeMore.includes('id="listenAgain"') && run.card.includes('id="listenAgain"'),
          'Listen again is not an equal-looking alternative: ' + run.card.slice(0, 600));
    run.page.click('sendCfg');
    await run.page.clock.advance(5000);
    check(setups(run.page).length === 1 && run.door.cfg === 'stored', 'and the press sends it: ' + setups(run.page).length + ' ' + run.door.cfg);
  });
}

async function repairUnsharedScenario({check, scenario}) {
  await scenario('with the sharing box ticked a repair says so, and its session is deleted at the next visit (WEB-119)', async function repairUnshared() {
    const page = await consented({repaired: REPAIRED});
    page.$('shareOff').checked = true;
    page.$('shareOff').fire('change');
    await drawn(page, ...SWAPPED);
    page.click('repairYes');
    await page.clock.advance(500);
    const [session] = JSON.parse(page.store.get('df.identify'));
    check(JSON.parse(requested(page, '/candidates')[0].body).share === false && session.unshared === true, 'marked: ' + JSON.stringify(session));
    const next = await detectPage({builds: BUILDS, service: service(), seedStore: {'df.identify': [session]}});
    await next.clock.advance(500);
    check(next.requests.some(request => request.method === 'DELETE' && request.url.endsWith('/' + session.id)), 'and deleted: ' + next.store.get('df.identify'));
  });
}

async function repairScenarios({check, scenario}) {
  await repairUnsharedScenario({check, scenario});
  await scenario('"colours wrong" is repaired by the service’s flag flip, asked first, tested again, kept after confirmation (WEB-26)', async function repairs() {
    const page = await consented({repaired: REPAIRED});
    await drawn(page, ...SWAPPED);
    check(inBox(page, 'fpRepairAsk') && requested(page, '/v1/setups').length === 0 && requested(page, '/candidates').length === 0 && !started(page),
          'a tester is asked before anything is sent: ' + words(page));
    page.click('repairYes');
    await page.clock.advance(500);
    const asked = JSON.parse(requested(page, '/candidates')[0].body);
    check(requested(page, '/v1/setups').length === 0 && requested(page, '/candidates')[0].url.includes('/v1/setups/' + page.boards.sessions[0].id + '/') && !JSON.stringify(asked).includes(page.sim.mac),
          'the pick\'s own session carries it, no second one, no fingerprint: ' + requested(page, '/candidates')[0].url);
    const [attempt] = asked.attempts;
    check(JSON.stringify([attempt.line, attempt.verdict, attempt.observations]) === JSON.stringify([LINE, 'reverted', [{kind: 'colour.swapped', value: true, origin: 'user'}]]),
          'the attempt on the chosen line with what was seen: ' + JSON.stringify(asked));
    check(inBox(page, 'testTry') && /We changed bgr=1\./.test(words(page)), 'the changed setting gets its own consent card: ' + words(page));
    check(driven(page).length === PICTURE_COUNT, 'and nothing is drawn before a tester agrees');
    await drawn(page, ...GOOD);
    check(inBox(page, 'testKeep') && !started(page), 'and is kept only on a tester’s word: ' + words(page));
    check(/We changed bgr=1\. Keep this\?/.test(words(page)), 'in these words');
    await kept(page);
    await sendWhenOffered(page);
    check(startedSaying(page, PASSED) && setups(page).length === 1, 'the panel starts and gets one line');
    check(setups(page)[0].startsWith('setup mac=' + page.sim.mac + ' ' + REPAIRED) && page.writes.length === 1, 'the repaired line, without a second flash: ' + setups(page));
  });

  await scenario('the repair in German', async function repairGerman() {
    const page = await consented({repaired: REPAIRED, page: {lang: 'de-DE'}});
    await drawn(page, ...SWAPPED);
    check(/Den Board-Dienst nach einer anderen Einstellung fragen/.test(words(page)), words(page));
    page.click('repairYes');
    await page.clock.advance(500);
    check(/Wir haben bgr=1 geändert\./.test(words(page)), words(page));
    await drawn(page, ...GOOD);
    check(/Wir haben bgr=1 geändert\. Behalten\?/.test(words(page)), words(page));
  });

  await scenario('every answer a flag can mend is sent as the observation it names, and a mirrored corner flips a mirror', async function observations() {
    for (const [pattern, value, kinds] of [['colours', INVERTED, ['colour.inverted']], ['colours', colours('cyan', 'yellow', 'magenta', 'black'), ['colour.inverted', 'colour.swapped']],
                                           ['colours', colours('green', 'blue', 'red', 'white'), ['image.garbled']], ['corner', 'tr', ['image.mirrored_x']],
                                           ['corner', 'bl', ['image.mirrored_y']], ['corner', 'br', ['image.rotated']]]) {
      const page = await consented({repaired: flip(LINE, 'mirror_x')});
      await drawn(page, ...(pattern === 'colours' ? value : GOOD.slice(0, 5).concat([['corner', value]])));
      page.click('repairYes');
      await page.clock.advance(500);
      const observed = JSON.parse(requested(page, '/candidates')[0].body).attempts[0].observations;
      check(observed.map(observation => observation.kind).join() === kinds.join() && observed.every(observation => observation.origin === 'user') &&
            (pattern !== 'corner' || value !== 'br' || observed[0].value === 180), pattern + ' ' + JSON.stringify(value) + ': ' + JSON.stringify(observed));
    }
  });

  await scenario('a probe that draws the letter is asked it in place of the corner square, only whether it reads normally or mirrored; a mirror is the observation image.shape, and no answer fails the test (WEB-91, WEB-106)', async function letter() {
    const upright = GOOD.slice(0, 5);
    const page = await consented({hello: HELLO});
    await drawn(page, ...upright.concat([['letter', 'ok']]));
    check(driven(page).join() === PICTURE_COMMANDS.replace('draw corner', 'draw letter') && !driven(page).some(line => line.startsWith('draw corner')) && startedSaying(page, PASSED), 'the letter is the last picture, never the corner, and an upright F passes: ' + driven(page).join());
    for (const shape of ['mirror_x']) {
      const turned = await consented({hello: HELLO, repaired: flip(LINE, 'mirror_x')});
      await drawn(turned, ...upright.concat([['letter', shape]]));
      turned.click('repairYes');
      await turned.clock.advance(500);
      const observed = JSON.parse(requested(turned, '/candidates')[0].body).attempts[0].observations;
      check(observed.length === 1 && observed[0].kind === 'image.shape' && observed[0].value === shape && observed[0].origin === 'user', shape + ': ' + JSON.stringify(observed));
    }
    const asked = await consented({hello: HELLO});
    asked.click('testTry');
    await asked.clock.advance(300);
    for (const [, value] of upright) await answer(asked, 'fill', value);
    await until(asked, 'fpAnswer0');
    const offered = Array.from(asked.step().matchAll(new RegExp('data-value=.([a-z_]+).', 'g')), found => found[1]).join();
    check(offered === 'ok,mirror_x,unknown' && /Can you read the F normally, or is it mirrored\?/.test(words(asked)), 'the F asks normal or mirrored, never a turn: ' + offered + ' ' + words(asked));
    // A letter nobody could name beside upright colours is not a fault of the board (#214): no verdict, and the test is offered again.
    const unnamed = await consented({hello: HELLO});
    await drawn(unnamed, ...upright.concat([['letter', 'unknown']]));
    await unnamed.clock.advance(2000);
    check(inBox(unnamed, 'fpTestCannot') && inBox(unnamed, 'testAgain') && !started(unnamed) && setups(unnamed).length === 0,
          'a letter nobody could name is no verdict, not a failed board: ' + words(unnamed));
  });

  await scenario('a repair that changes a pin, or comes from another source, is not applied: the test fails and nothing starts', async function repairRefused() {
    const pinMoved = LINE.replace(/sig=(\d+)/, (whole, first) => 'sig=' + (Number(first) + 1));
    for (const [repaired, source] of [[pinMoved, 'heuristic'], [REPAIRED, 'catalogue'], [null, 'heuristic'], [LINE.replace(/data=[^ ]+/, 'data=0,1,2'), 'heuristic']]) {
      const page = await consented({repaired: repaired && flip(repaired, 'bgr'), page: {service: service(repaired && flip(repaired, 'bgr'), source)}});
      await drawn(page, ...SWAPPED);
      page.click('repairYes');
      await page.clock.advance(1000);
      check(inBox(page, 'fpTestFailed') && !inBox(page, 'testKeep') && !started(page) && driven(page).length === PICTURE_COUNT && setups(page).length === 0, (source + ' ' + repaired + ': ').slice(0, 60) + words(page));
    }
  });

  await scenario('Stop at the repair question sends nothing to the service; the service down fails the test without a start', async function repairStops() {
    const page = await consented({repaired: REPAIRED});
    await drawn(page, ...SWAPPED);
    page.click('cardBack');
    await page.clock.advance(5000);
    check(requested(page, '/v1/setups').length === 0 && requested(page, '/candidates').length === 0 && !started(page), 'nothing was sent');
    const down = await consented({page: {service: null}});
    await drawn(down, ...SWAPPED);
    down.click('repairYes');
    await down.clock.advance(2000);
    check(inBox(down, 'fpTestFailed') && !started(down), 'with no service the test simply fails: ' + words(down));
  });

  await scenario('a repaired picture that is still wrong fails the test; "Not this" on the keep card fails it too', async function repairStill() {
    const page = await consented({repaired: REPAIRED});
    await drawn(page, ...SWAPPED);
    page.click('repairYes');
    await page.clock.advance(500);
    await drawn(page, ...SWAPPED);
    check(inBox(page, 'fpTestFailed') && !started(page), 'still wrong: ' + words(page));
    const second = await consented({repaired: REPAIRED});
    await drawn(second, ...SWAPPED);
    second.click('repairYes');
    await second.clock.advance(500);
    await drawn(second, ...GOOD);
    second.click('testNot');
    await second.clock.advance(20000);
    check(inBox(second, 'fpTestFailed') && !started(second) && setups(second).length === 0, 'declined: nothing starts');
  });

  // A tester's install of 2026-11-26: the CrowPanel 1.28 rotary picked from the list with the line the service gave it then (no invert, bgr or
  // mirror). Each fault a person must have mended (WEB-106): the ramps look wrong ("Something looks wrong"), the fills and the F say which. A turn is
  // not asked: the person turns the screen.
  // The fake service answers with the fleet API's own rule table (lumilang-tools nextLine), so the flags are the ones the service would flip.
  await scenario('a mirror, an inversion and swapped red and blue on the rotary are repaired by the flags the rule table names, tested again and kept (WEB-106)', async function rotaryFaults() {
    const FAULTS = [   // what the glass showed, the flags the rule table flips for it
      ['the photo: inverted, red and blue swapped, mirrored left to right', rotaryFills(['cyan', 'yellow', 'magenta', 'black']), 'mirror_x', 'invert=1, bgr=1, mirror_x=1'],
      ['mirrored left to right', rotaryFills(['blue', 'red', 'green', 'white']), 'mirror_x', 'mirror_x=1'],
      ['mirrored top to bottom, which one mirror flag turns into a 180 the person can turn back', rotaryFills(['blue', 'red', 'green', 'white']), 'mirror_x', 'mirror_x=1'],
      ['colours inverted', rotaryFills(['yellow', 'cyan', 'magenta', 'black']), 'ok', 'invert=1'],
      ['red and blue swapped', rotaryFills(['red', 'blue', 'green', 'white']), 'ok', 'bgr=1'],
    ];
    for (const fault of FAULTS) await rotaryRepair(check, fault);
  });

  await scenario('the rotary repair in German; a wrong-looking ramp with nothing else to mend still fails (WEB-106)', async function rotaryOthers() {
    const german = await consented(await rotaryOptions('de-DE'));
    await drawn(german, ...[['stripes', 'garbled']].concat(rotaryFills(['blue', 'red', 'green', 'white']), [['letter', 'mirror_x']]));
    german.click('repairYes');
    await german.clock.advance(500);
    check(/Wir haben mirror_x=1 geändert\./.test(words(german)), 'in German: ' + words(german));
    for (const [name, answers] of [['upright colours and an upright F', [['stripes', 'garbled']].concat(GOOD.slice(1, 5), [['letter', 'ok']])], ['a letter nobody could name', [['stripes', 'garbled']].concat(SWAPPED.slice(1, 5), [['letter', 'unknown']])]]) {
      const other = await consented(await rotaryOptions());
      await drawn(other, ...answers);
      await other.clock.advance(60000);
      check(inBox(other, 'fpTestFailed') && requested(other, '/candidates').length === 0 && !started(other), 'a wrong-looking ramp with ' + name + ' still fails: ' + words(other));
    }
  });

}

// True when a line starting with each prefix was sent, the first of each after the first of the one before.
function inOrder(sent, prefixes) {
  const places = prefixes.map(prefix => sent.findIndex(line => line.startsWith(prefix)));
  return places.every((place, index) => place >= 0 && (index === 0 || place > places[index - 1]));
}
// A 4 MB board's run: what the page sent, in order, and what the door held once the Wi-Fi step was answered (WEB-57).
async function besideRun(mutate) {
  let page = null;
  const door = {up: false, cfg: 'none', wifi: false};
  page = await installed({page: {mutate, rom: {chip: 'ESP32-S3', flashId: 0x1640ef}, probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: probe(panelDoor(door))}}});
  await until(page, 'testTry');
  await drawn(page, ...GOOD);
  await sendWhenOffered(page);
  await page.clock.advance(20000);
  await confirmOnGlass(page, undefined, 'wait');
  page.$('wifiSsid').value = 'Workshop Net';
  page.$('wifiPass').value = PASS;
  page.click('wifiSend');
  await page.clock.advance(500);
  const sent = page.sim.sent;
  return {page, door, writes: page.writes.length, ordered: inOrder(sent, ['draw corner', 'boot panel', 'setup mac=', 'setup ssid=']),
          wifiLine: sent.find(line => line.startsWith('setup ssid=')), settingsLine: sent.find(line => line.startsWith('setup mac='))};
}
// No write may carry a credential at all: @req WEB-57 asks after the screen test and sends the answer over the cable.
function writtenWifi(page, ssid) {
  const holds = (bytes, text) => Buffer.from(bytes).includes(Buffer.from(text));
  return !!page && page.writes.some(write => [...((write && write.files) || new Map()).values()].some(bytes => holds(bytes, 'ssid') || holds(bytes, ssid)));
}
const holds = run => run.writes === 1 && run.ordered && run.door.cfg === 'stored' && run.door.wifi && !!run.wifiLine;

async function besideScenarios({check, scenario}) {
  await scenario('a 4 MB run flashes once, the probe beside its panel, then `boot panel`, the settings, and the Wi-Fi answered after the glass (DEC-151, WEB-57)', async function beside() {
    const run = await besideRun();
    check(holds(run), 'one write, then boot panel, the settings line, the Wi-Fi line: ' + run.writes + ' ' + run.ordered + ' ' + JSON.stringify(run.door));
    check(!writtenWifi(run.page, 'Workshop Net') && !/ssid=|pass=/.test(run.settingsLine), 'no write carries a credential, and the settings line carries none');
    check([...run.page.store.values(), ...run.page.session.values(), ...run.page.consoleLines].join('\n').indexOf(PASS) < 0, 'the password is in no log or storage');
    check(run.page.sim.sent.includes('wifi scan'), 'the step asked the panel what it hears, after the glass kept the setup');
  });

  await scenario('a board that comes back as the probe is started once more, then a tester is told; success is shown only for the panel (WEB-39)', async function rolledBack() {
    const door = {up: false, cfg: 'none', wifi: false, rollback: true};
    const page = await installed({page: {rom: {chip: 'ESP32-S3', flashId: 0x1640ef}, probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: probe(panelDoor(door))}}});
    await until(page, 'testTry');
    await drawn(page, ...GOOD);
    for (const start of ['first', 'second']) { await sendWhenOffered(page); check(setups(page).length > 0, 'the settings go on the ' + start + ' start\u2019s press'); await page.clock.advance(25000); }
    const sent = page.sim.sent, count = prefix => sent.filter(line => line.startsWith(prefix)).length;
    check(count('boot panel') === 2 && count('setup ') <= 4 && page.writes.length === 1, 'two starts, a few lines, one flash: ' + count('boot panel') + ' ' + count('setup ') + ' ' + page.writes.length);
    check(/went back to the probe again/.test(page.$('banner').textContent) && !/The settings are on the board/.test(page.$('sendBox').innerHTML), 'said so, no success: ' + page.$('banner').textContent);
    check(page.cardSeen().actions.filter(action => action.look !== 'back').map(action => action.text).join() === 'Detect my board', 'and the button it names is the one on the card');
  });

  await scenario('a board picked from the list on Development flashes once too: the probe beside the dev panel, then `boot panel` (WEB-94)', async function devPick() {
    const door = {up: false, cfg: 'none', wifi: false};
    const page = await detectPage({probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: probe(panelDoor(door))}, builds: [...BUILDS, {name: 'panel-esp32s3-dev'}], service: service(), rom: {chip: 'ESP32-S3', flashId: 0x1840ef}});
    pick(page, BOARD);
    page.click('chanDev'); page.$('chanAgree').checked = true; page.$('chanAgree').click();
    await page.install('new', {chip: 'ESP32-S3'});
    await until(page, 'testTry');
    await drawn(page, ...GOOD);
    await sendWhenOffered(page);
    check(page.writes.length === 1 && startedSaying(page, PASSED) && door.cfg === 'stored' && page.parts.some(part => part.startsWith('firmware/first-esp32s3-dev/')),
          'one write with the dev panel, then boot panel and the settings: ' + page.writes.length + ' ' + started(page) + ' ' + door.cfg);
  });

  await scenario('mutation: putting the second flash back makes the 4 MB run fail', async function mutation() {
    const mutant = await besideRun([['if (beside) { bootPanel(rec, line); return; }', '']]);
    check(!holds(mutant), 'the mutant writes again: ' + mutant.writes + ' writes');
  });
}

async function untestableScenarios({check, scenario}) {
  await scenario('a board the probe cannot test keeps the old install with the check on the panel, and says so in both languages', async function untestable() {
    for (const [language, said] of [['en', 'This board cannot be tested before install; it is checked on the panel after install.'],
                                ['de-DE', 'Dieses Board kann vor der Installation nicht getestet werden; es wird nach der Installation auf dem Panel geprüft.']]) {
      const page = await detectPage({lang: language, probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: probe()}, builds: BUILDS, rom: {chip: 'ESP32-S3', flashId: 0x1740ef, manualGate: true}, service: service()});
      pick(page, 'nm-epd-420');
      await page.install('new');
      await page.clock.advance(5000);
      check(page.$('banner').textContent.includes(said) && !page.$('banner').textContent.includes("board's settings first"), language + ': the card says it: ' + page.$('banner').textContent);
      page.$('flashUse').click();
      await page.clock.advance(5000);
      check(page.writes.length === 1 && wiped(page.writes[0]) && page.writes[0].addresses.includes(0x9000) && !page.parts.some(part => /first-esp32s3\/probe/.test(part)),
            language + ': panel and NVS in one write, as before: ' + page.writes.map(write => write.addresses));
      check(driven(page).length === 0 && !started(page), language + ': the probe is not used');
    }
  });

  await scenario('a board with no setup line, an unknown bus, an e-paper and one that drives through the map is', async function plans() {
    const {testPlan} = await moduleOf();
    const bus = (bus, extra = '') => LINE.replace(/bus=\w+/, 'bus=' + bus) + extra;
    check(testPlan('ESP32-S3', LINE, ['ESP32-S3']).lines, 'the 4848S040C is tested');
    for (const [why, args] of [['line', ['ESP32-S3', null]], ['chip', ['ESP32-C3', LINE]], ['bus', ['ESP32-S3', bus('mipi_dsi')]],
                               ['epaper', ['ESP32-S3', BOARDS_FIXTURE.lines['nm-epd-420'].setup]],
                               ['epaper', ['ESP32-S3', BOARDS_FIXTURE.lines['trmnl-og-75'].setup]],
                               ['epaper', ['ESP32-S3', 'id=x ctrl=SE8350_/_SSD1677 bus=spi w=800 h=480 dw=0 sig=7,9,-1,44,10,38,-1,4']]]) {
      check(testPlan(args[0], args[1], ['ESP32-S3']).why === why, why + ': ' + JSON.stringify(testPlan(args[0], args[1], ['ESP32-S3'])));
    }
    const lines = testPlan('ESP32-S3', LINE, ['ESP32-S3']).lines;
    for (const [chip, line] of [['ESP32-P4', bus('dsi')], ['ESP32-P4', LINE], ['ESP32-S3', bus('qspi')]]) check(testPlan(chip, line, [chip]).lines, chip + ' ' + line.split(' ').find(word => word.startsWith('bus=')) + ' is planned: the hello decides what the probe draws');
    check(lines[0] === 'lamp map clear' && lines.every(line => line.length <= 95) && lines.slice(1).join(' ').includes('id=' + BOARD) &&
          !lines.join(' ').includes('tsda') && !lines.join(' ').includes('keys='), 'lines of at most 95 bytes with the display keys only: ' + lines.join(' | '));
    // The Smart 86 Box line: its ST7701 init sits behind a TCA9554, so a map without the expander words leaves the panel dark.
    const EXPANDER = 'ctrl=ST7701 bus=rgb w=480 h=480 dw=16 sig=17,3,46,9,4,-1,-1 data=40,41,42,2,1,21,8,18,45,38,39,10,11,12,13,14 bl_low=1 tsda=47 tscl=48 dmm=102 exp=TCA9554 expa=32 expbus=47,48 expio=-1,7,-1,5,0,2,1 explow=10 expup=2 exhold=0x44:0:1';
    const staged = testPlan('ESP32-S3', EXPANDER, ['ESP32-S3']).lines;
    check(staged && staged.every(line => line.length <= 95) && ['exp=TCA9554', 'expa=32', 'expbus=47,48', 'expio=-1,7,-1,5,0,2,1', 'explow=10', 'expup=2', 'exhold=0x44:0:1']
          .every(word => staged.join(' ').split(' ').includes(word)) && !staged.join(' ').includes('dmm'), 'a board with an expander is tested with every expander word: ' + (staged || []).join(' | '));
    check(pure.mapLines(LINE + ' dsi=2,1000,3,2500').join(' ').includes(' dsi=2,1000,3,2500'), 'the DSI link key is staged');
  });

  await scenario('a board with no combined layout: one press, the probe alone, the test, then the panel write with no button and no second question (DEC-145)', async function twoPhase() {
    const builds = ['probe-esp32.bin', {name: 'panel-esp32-4mb', csv: 'panel/partitions.esp32c3-4mb.csv'}, 'panel-ota-esp32.bin'];
    const page = await detectPage({probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: probe(), chip: 'ESP32'}, builds, rom: {chip: 'ESP32', flashId: 0x1640ef, manualGate: true}, service: service()});
    pick(page, 'dis03024h');
    check(/in a second write, without asking again/.test(page.$('installHint').textContent), 'the button says two writes follow: ' + page.$('installHint').textContent);
    await page.install('new', {chip: 'ESP32'});
    check(page.writes.length === 1 && page.writes[0].addresses.join() === '0' && !inBanner(page, 'flashUse'), 'the probe alone, from 0, without a question: ' + page.writes.map(write => write.addresses));
    check(await until(page, 'testTry'), 'tested next: ' + words(page));
    await drawn(page, ...GOOD);
    page.sim.mode = 'panel';
    await page.clock.advance(5000);
    check(!inBanner(page, 'secondWrite') && !inBanner(page, 'flashUse') && page.writes.length === 2 && page.writes[1].addresses.includes(0x9000) && wiped(page.writes[1]),
          'the panel and NVS follow on their own: ' + page.writes.map(write => write.addresses) + ' ' + page.$('banner').textContent);
  });

  await scenario('a wrong chip is refused before the probe is written', async function wrongChip() {
    const page = await detectPage({probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: probe()}, builds: BUILDS, rom: {chip: 'ESP32-S3', flashId: 0x1740ef}, service: service()});
    pick(page, 'dis03024h');
    await page.install('new', {chip: 'ESP32-S3'});
    check(page.writes.length === 0 && /needs an ESP32\./.test(page.$('banner').innerHTML), page.$('banner').innerHTML.slice(0, 200));
  });

  await scenario('the panel starts only behind the probe-passed check: removing it is caught', async function guarded() {
    const site = fs.readFileSync(path.join(__dirname, 'mksite.py'), 'utf8');
    const guarded = text => { const at = text.indexOf("write('boot panel', false)"); return text.slice(text.lastIndexOf('function bootPanel', at), at).includes('FP.passed('); };
    check(site.split("'boot panel'").length === 2 && guarded(site), 'the one `boot panel` sits behind FP.passed');
    check(!guarded(site.replace('FP.passed(rec.board_id, line)', 'true')), 'and the check notices when the guard is gone');
  });
}

async function anyBusScenarios({check, scenario}) {
  // @req HW-153 - the test follows the buses the probe's hello says it draws, whatever the chip or bus.
  await scenario('the screen test is offered to a P4 with DSI, a P4 with SPI and a QSPI board on an S3, and refused when the probe reports no such bus (HW-153)', async function anyBus() {
    const eye = BOARDS_FIXTURE.lines.esp32_p4_eye.setup, every = ['spi', 'i80', 'rgb', 'dsi', 'qspi'];
    const cases = [['esp32_p4_eye', 'ESP32-P4', 'dsi', eye.replace('bus=spi', 'bus=dsi') + ' dsi=2,1000,3,2500', ['dsi']], ['esp32_p4_eye', 'ESP32-P4', 'spi', eye, every],
                   [BOARD, 'ESP32-S3', 'qspi', LINE.replace('bus=rgb', 'bus=qspi'), ['spi', 'i80', 'rgb', 'qspi']]];
    const on = ([id, chip, bus, line], draws) => {
      const card = Object.assign({}, BOARDS_FIXTURE.boards.find(entry => entry.id === id), {bus}), boards = {cards: [card], lines: {[id]: Object.assign({}, BOARDS_FIXTURE.lines[id], {setup: line})}};
      const separateImages = {builds: ['probe-esp32p4.bin', {name: 'panel-esp32p4'}, 'panel-ota-esp32p4.bin'], rom: {chip, flashId: 0x1840ef}};
      return installed({board: id, hello: Object.assign({}, CORNER_HELLO, {draws}), page: Object.assign({boards}, chip === 'ESP32-P4' ? separateImages : {})});
    };
    for (const plan of cases) {
      const [id, , bus] = plan, page = await on(plan, plan[4]);
      check(await until(page, 'testTry'), id + ' on ' + bus + ': the probe asks to test it: ' + words(page));
      await drawn(page, ...GOOD);
      check(mapped(page).slice(1).join(' ').includes('bus=' + bus) && driven(page).join() === PICTURE_COMMANDS, id + ' on ' + bus + ': its map is staged and the pictures drawn: ' + mapped(page).join(' | ') + ' / ' + driven(page).join());
    }
    const page = await on(cases[2], ['spi']);
    check(await until(page, 'fpTestCannot') && driven(page).length === 0 && mapped(page).length === 0, 'a probe whose hello lacks qspi draws nothing and says it has no driver: ' + words(page));
  });
}

async function waitScenarios({check, scenario}) {
  // @req WEB-75 - the waits on the board end in an error with a way out.
  const inSend = (page, id) => page.$('sendBox').innerHTML.includes('id="' + id + '"');
  const erroring = page => page.$('progress').classList.contains('err');
  const settled = async options => { const page = await consented(options); await drawn(page, ...GOOD); return page; };
  const mute = (text, simulator) => (text === 'boot panel' ? (simulator.say({t: 'boot', to: 'panel', slot: 'ota_0', at: 0x20000}), true) : probe()(text, simulator));
  const lateCard = async mutate => {
    const page = await settled({page: {mutate}});
    await sendWhenOffered(page);
    const waiting = !erroring(page) && setups(page).length === 1;
    await page.clock.advance(15000);
    return {page, waiting, shown: erroring(page) && inSend(page, 'sendAgain') && inSend(page, 'sendStop')};
  };

  // @req WEB-82 - an install on 2026-12-25 showed "The board does not answer. Press its RESET button" while the board was
  // printing lines, and RESET was pressed twice; a reset during a write is the worst moment to invite one. A claim of
  // silence rests on the lines arriving, not on the handshake's count, and a bounded wait says it is waiting.
  const CRASHING = ['I (1364) boot: ESP-IDF 2nd stage bootloader', 'I (1387) cpu_start: Pro cpu start user code'];
  const talking = async mutate => {
    const page = await detectPage({probe: {mode: 'loop', loop: {lines: CRASHING, every: 1000, times: 80}}, builds: BUILDS, service: service(),
                                   rom: {chip: 'ESP32-S3', flashId: 0x1740ef}, mutate});
    pick(page, BOARD);
    await page.install('new', {chip: 'ESP32-S3'});
    await page.clock.advance(25000);   // past the eight handshakes the page gave up after
    return page;
  };
  await scenario('a board that is printing lines is never called silent, and the wait says it is waiting (WEB-82)', async function neverSilentWhileTalking() {
    const page = await talking();
    const card = page.$('banner').textContent;
    check(!/does not answer/.test(card) && !/not answering/.test(page.progress()), 'nothing calls the talking board silent: ' + page.progress() + ' | ' + card);
    check(/sending lines/.test(page.progress()), 'and the wait says what it is waiting for: ' + page.progress());
    await page.clock.advance(70000);
    const ended = page.$('banner').textContent;
    check(/sending lines, but it has not answered/.test(ended) && /id="stuckAgain"/.test(page.$('banner').innerHTML),
          'a board that talks on without ever answering ends on a card that says that, with a way on: ' + ended);
  });

  await scenario('mutation: claiming silence on the handshake count alone puts the RESET card back', async function silenceMutation() {
    const mutant = await talking([["armSync(() => quietOrWaiting(() => startRunWatch(), 'page.board.silent'));",
                                   "armSync(() => stuckCard(FP.say('page.silent'), () => startRunWatch()));"]]);
    check(/does not answer/.test(mutant.$('banner').textContent), 'the mutant tells a talking board to press RESET, so the check above can fail: ' + mutant.$('banner').textContent);
  });

  await scenario('settings sent and the board never answers: after 15 s an error with Send again and Stop, in both languages, and Stop ends the waiting', async function storeSilent() {
    for (const [language, head, again] of [['en', 'The board did not confirm the settings.', 'Send again'], ['de-DE', 'Das Board hat die Einstellungen nicht bestätigt.', 'Noch einmal senden']]) {
      const page = await settled({page: {lang: language}});
      await sendWhenOffered(page);
      check(setups(page).length === 1 && !erroring(page), language + ': sent, still waiting and not yet an error: ' + page.progress());
      await page.clock.advance(15000);
      check(erroring(page) && page.progress() === head && page.$('sendBox').textContent.includes(again) && inSend(page, 'sendAgain') && inSend(page, 'sendStop'), language + ': ' + page.progress() + ' | ' + page.$('sendBox').textContent);
      page.click('sendAgain');
      await page.clock.advance(1000);
      check(setups(page).length === 2, language + ': Send again sends the line again');
      await page.clock.advance(16000);
      page.click('sendStop');
      await page.clock.advance(60000);
      check(setups(page).length === 2 && !erroring(page) && !inSend(page, 'sendAgain'), language + ': Stop ends it, nothing more is sent: ' + page.progress());
    }
    const {waiting, shown} = await lateCard([["if (S.sending) storeLate(rec);", ""]]);
    check(waiting && !shown, 'mutation: without the timer the error never comes, so the check above can fail');
  });

  await scenario('a board that does not announce itself within 9 s: an error with Listen again, Send and Stop; nothing is sent unasked', async function noAnnounce() {
    for (const [language, said] of [['en', 'The board has not said who it is.'], ['de-DE', 'Das Board hat nicht gesagt, wer es ist.']]) {
      const page = await settled({page: {lang: language, probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: mute}}});
      await page.clock.advance(10000);
      check(erroring(page) && page.progress() === said && inSend(page, 'listenAgain') && inSend(page, 'sendCfg') && inSend(page, 'sendStop') && setups(page).length === 0, language + ': ' + page.progress());
      page.click('listenAgain');
      check(!erroring(page) && page.progress() !== said, language + ': Listen again waits afresh: ' + page.progress());
      await page.clock.advance(10000);
      check(erroring(page), language + ': and says so again when nothing comes');
      page.click('sendStop');
      const polls = page.sim.sent.filter(line => line === 'id').length;
      await page.clock.advance(60000);
      check(page.sim.sent.filter(line => line === 'id').length === polls && !erroring(page), language + ': Stop ends the listening: ' + page.progress());
      page.sim.say({t: 'panel', mac: page.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'fallback', panel: '0x0'});
      await page.clock.advance(10000);
      check(setups(page).length === 0 && !inSend(page, 'sendCfg'), language + ': and a late announcement offers no send');
    }
    const calm = await settled({page: {probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: mute}, mutate: [["prog(50, FP.say('page.panel.silent'), true);", ""]]}});
    await calm.clock.advance(10000);
    check(!erroring(calm), 'mutation: without the error line the progress stays calm, so the check above can fail');
    const armed = await settled({page: {probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: mute}, mutate: [["S.sending = false; S.pending = null; S.stopped = true;", "S.sending = false;"]]}});
    await armed.clock.advance(10000);
    armed.click('sendStop');
    armed.sim.say({t: 'panel', mac: armed.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'fallback', panel: '0x0'});
    await armed.clock.advance(10000);
    check(setups(armed).length > 0, 'mutation: without clearing the record a late announcement sends the settings after Stop, so the check above can fail');
  });
}

// The four named colours place a flag fault the way the service's table does (SRV-80); the vectors are shared with lumilang-fleet-api.
const COLOUR_VECTORS = JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'probe', 'test', 'vectors', 'colour_rows.json'), 'utf8'));
const verdicts = verdictOf => [...COLOUR_VECTORS.rows.map(row => [row.named, row.dead ? null : row.flags]), ...COLOUR_VECTORS.cases.map(entry => [entry.named, entry.kinds])]
  .filter(([named, kinds]) => JSON.stringify((verdictOf(named).kinds || null) && verdictOf(named).kinds.slice().sort()) !== JSON.stringify(kinds && kinds.slice().sort()));
async function colourScenarios({check, scenario}) {
  await scenario('the four named colours place a swapped order, an inversion or swapped bytes, and nothing else (WEB-78, SRV-80)', async function colourTable() {
    check(verdicts(named => pure.colourVerdict(named)).length === 0, 'every row and case of colour_rows.json: ' + JSON.stringify(verdicts(named => pure.colourVerdict(named))));
    const swappedRows = pureOf(source.replace("{flags: ['colour.swapped'], seen: ['red', 'blue', 'green', 'white']}", "{flags: ['colour.swapped'], seen: ['red', 'blue', 'white', 'green']}"));
    check(verdicts(named => swappedRows.colourVerdict(named)).length > 0, 'the mutant table with green and white exchanged is caught');
    const lenient = pureOf(source.replace('const COLOUR_SCORE_MIN = 3;', 'const COLOUR_SCORE_MIN = 2;'));
    check(verdicts(named => lenient.colourVerdict(named)).length > 0, 'the mutant that places on two colours is caught');
  });
}

// What the test may and may not write down about a board: a pass means the board passed, a question nobody could answer means
// no verdict, and an absent chip identity is not a chip that disagrees. One defect in three places: the page turning what it
// does not know into a confident statement about the hardware.
async function verdictScenarios({check, scenario}) {
  // @req WEB-106 @req WEB-109 - #213. `testGoOn(false)` served four outcomes - the taps passed, the taps corrected the line, the taps were
  // skipped, the taps failed - and said "The test passed" for all four, so a board whose touch does not work was written down
  // as a tested, passing board and the install leaned on that pass.
  await scenario('a touch test that failed or was skipped is not written down as a pass (#213)', async function touchNotAPass() {
    const ranTouch = async (record, how) => {
      const {page} = await touched(record, how === 'skip first');
      if (how === 'tap then skip') { page.click('touchSkip'); await page.clock.advance(800); }
      await page.clock.advance(8000);
      return page;
    };
    const passed = /The test passed/;
    const failed = await ranTouch({outcome: 'failed', hits: [{id: 'top-left', hit: false, x: 5, y: 5, dx: 40, dy: 40, misses: 1}]}, 'tap then skip');
    check(!passed.test(words(failed)) && /touch did not/.test(words(failed)), 'touch that failed: the card does not claim a pass: ' + words(failed));
    // R67: no tap at all is no answer, not taps that missed; skipping it says touch was not tested.
    const untouched = await ranTouch({outcome: 'failed', hits: []}, 'tap then skip');
    check(!passed.test(words(untouched)) && !/touch did not/.test(words(untouched)) && /not tested/.test(words(untouched)), 'no tap at all: neither a pass nor a touch fault: ' + words(untouched));
    const cannot = await ranTouch({outcome: 'untestable', cause: 'no_driver'}, 'tap then skip');
    check(!passed.test(words(cannot)) && /could not run/.test(words(cannot)), 'touch that could not run: the card says so, not a pass: ' + words(cannot));
    const skipped = await ranTouch(null, 'skip first');
    check(!passed.test(words(skipped)) && /not tested/.test(words(skipped)), 'touch skipped before any tap: the card says it was not tested: ' + words(skipped));
    for (const [name, page] of [['failed', failed], ['could not run', cannot], ['skipped', skipped]]) {
      check(started(page), name + ': the panel still starts, which checks the screen itself');
    }
    const real = await ranTouch({outcome: 'passed', hits: [], corrected: null}, 'tap');
    check(passed.test(words(real)) || /Touch was mirrored/.test(words(real)), 'and a touch test that passed still says the test passed: ' + words(real));
  });

  // @req WEB-109 - #214. "I do not know" is an answer the probe itself offers on every picture (probe/main/lamp.c), and a question
  // may time out with no answer at all; both were scored as a fault of the board, so the page said "The settings did not pass the
  // test" and stopped the install over what the person could not tell it.
  await scenario('"I do not know" and a question with no answer leave the test without a verdict, not the board failing (#214)', async function unsureIsNoVerdict() {
    const rows = [['the corner', GOOD.slice(0, 5).concat([['corner', 'unknown']])], ['every fill', colours('unknown', 'unknown', 'unknown', 'unknown')],
                  ['two fills', colours('unknown', 'unknown', 'green', 'white')]];
    for (const [what, pictures] of rows) {
      const page = await consented();
      await drawn(page, ...pictures);
      await page.clock.advance(2000);
      check(inBox(page, 'fpTestCannot') && !inBox(page, 'fpTestFailed') && /no verdict on this board/.test(words(page)),
            what + ' unsure: no verdict, and the board is not called faulty: ' + words(page));
      check(inBox(page, 'testAgain') && inBox(page, 'testGoOn'), what + ' unsure: the question may be put again, or the install go on: ' + page.step().slice(0, 300));
      page.click('testGoOn');
      await page.clock.advance(8000);
      check(startedSaying(page, UNTESTED), what + ' unsure: continuing starts the panel, which checks the screen itself');
    }
    const stripes = await consented();
    await drawn(stripes, ...[['stripes', 'dark']].concat(GOOD.slice(1)));
    await stripes.clock.advance(2000);
    check(inBox(stripes, 'fpTestFailed') && !inBox(stripes, 'fpTestCannot'), 'a picture nobody saw at all is still a failure of the board: ' + words(stripes));
    const asked = probe();
    const unanswered = (text, simulator) => {   // the corner's question timed out: the probe reports the picture with no answer at all
      if (text !== 'draw corner hold=60000') return asked(text, simulator);
      simulator.say({t: 'panel', board: 'map', up: true});
      simulator.say({t: 'draw', pattern: 'corner', drawn: true, answer: null, rgb565: 0, swap_applied: 0});
      return true;
    };
    const silent = await consented({page: {probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: unanswered}}});
    await drawn(silent, ...GOOD.slice(0, 5));
    await silent.clock.advance(2000);
    check(inBox(silent, 'fpMissed') && !inBox(silent, 'fpTestFailed') && inBox(silent, 'fpAskAgain') && inBox(silent, 'fpAskOn'),
          'a question that got no answer at all is offered again, or the install goes on, never a failure: ' + words(silent));
  });
}

// R67: what the page does when nobody answers, and what each button says it will test.
async function silenceScenarios({check, scenario}) {
  // R67: a person not answering must not break the test. Each picture's question runs out once: the page says no answer
  // arrived, asks that picture again alone, keeps the answers already given, and passes on the second answer; or goes on without it.
  await scenario('every picture whose question ran out is asked again alone, keeping the other answers, or skipped (R67)', async function silentAskedAgain() {
    const silentOnce = pattern => {
      const asked = probe();
      let left = true;
      return (text, simulator) => {
        if (!left || text !== 'draw ' + pattern + ' hold=60000') return asked(text, simulator);
        left = false;
        simulator.say({t: 'panel', board: 'map', up: true});
        simulator.say({t: 'draw', pattern, drawn: true, answer: null, rgb565: WORDS[pattern] || 0, swap_applied: 0});
        return true;
      };
    };
    for (const [pattern, good] of GOOD) {
      const page = await consented({page: {probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: silentOnce(pattern)}}});
      page.holdTouch = true;
      await drawn(page, ...GOOD.filter(([other]) => other !== pattern));
      await page.clock.advance(2000);
      check(inBox(page, 'fpMissed') && inBox(page, 'fpAskAgain') && !inBox(page, 'fpTestFailed') && !inBox(page, 'fpTestCannot'), pattern + ' silent: the card says no answer arrived: ' + words(page));
      const before = driven(page).length;
      page.click('fpAskAgain');
      await page.clock.advance(300);
      await answer(page, pattern, good);
      await page.clock.advance(1500);
      check(driven(page).slice(before).join() === 'draw ' + pattern + ' hold=60000', pattern + ' silent: only that picture is drawn again: ' + driven(page).slice(before).join());
      check(inBox(page, 'touchTry') || startedSaying(page, PASSED), pattern + ' silent: answered the second time, the test passes on the answers kept: ' + words(page));
    }
    const skipped = await consented({page: {probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: silentOnce('red')}}});
    await drawn(skipped, ...GOOD.filter(([other]) => other !== 'red'));
    await skipped.clock.advance(2000);
    skipped.click('fpAskOn');
    await skipped.clock.advance(8000);
    check(startedSaying(skipped, UNTESTED), 'going on without the answer starts the panel, which checks the screen itself: ' + words(skipped));
  });

  // R67 (Tab5): a rail step pulses the touch reset with the panel's supply held, which blinks the screen on some boards; its
  // button named touch, and touch was tested only later, after the touch question. The button names the step that runs.
  await scenario('the consent button names the step that runs: a rail step is power to screen and touch, not touch (R67)', async function railNamed() {
    const text = source.slice(source.indexOf('function consentAction'), source.indexOf('\n}\n', source.indexOf('function consentAction')) + 3);
    const consentAction = new Function(source.slice(source.indexOf('const BACKLIGHT_SLOT'), source.indexOf('\n', source.indexOf('const BACKLIGHT_SLOT'))) + '\n' + text + '\nreturn consentAction;')();
    check(consentAction({kind: 'rail', commands: ['touchrst rst=13 pair=6,7 pwr=1:1']}) === 'consent.act.rail', 'a rail step with a touch reset: ' + consentAction({kind: 'rail', commands: ['touchrst rst=13 pair=6,7 pwr=1:1']}));
    check(consentAction({kind: 'lamp', commands: ['lamp map id=a bus=spi sig=1,2,-1,3,4,5,6']}) === 'consent.act.lamp' && consentAction({kind: 'draw', commands: []}) === 'consent.act.draw', 'lamp and draw keep their names');
    const en = JSON.parse(fs.readFileSync(path.join(__dirname, 'i18n', 'fingerprint.en.json'), 'utf8'));
    check(!/^Test touch$/.test(en['consent.act.rail']) && /power/i.test(en['consent.act.rail']), 'its words name power: ' + en['consent.act.rail']);
  });

}

// The chip half of the same defect: an identity nobody established, read as one that disagrees with the board's.
// What the page does know - the chip answered, nothing was written, what to press - on every way to write, in both languages.
async function unnamedChipScenario({check, scenario}) {
  await scenario('a chip the loader never named is told by what is known, on every way to write, in both languages (WEB-109)', async function whatIsKnown() {
    for (const [language, known] of [['en', ['The chip answered; the page could not tell which chip it is.', 'Nothing was written.', 'then press']], ['de', ['Der Chip hat geantwortet, aber die Seite konnte nicht erkennen, welcher Chip es ist.', 'Es wurde nichts geschrieben.', 'und drücke']]]) {
      for (const way of ['new', 'panel', 'probe']) {
        const unread = await detectPage({lang: language, probe: {mode: 'silent'}, builds: BUILDS, rom: {flashId: 0x1740ef}, service: service()});
        if (way !== 'probe') pick(unread, BOARD);
        await unread.install(way, {chip: undefined});
        await unread.clock.advance(30000);
        const card = unread.cardSeen().body;
        check(known.every(words => card.includes(words)) && !/undefined|null/.test(card) && unread.writes.length === 0, language + ' ' + way + ': ' + card.slice(0, 260));
      }
    }
  });
}

async function chipIdentityScenarios({check, scenario, generatePage}) {
  // Someone flashed an M5Stack Tab5 on 2026-12-25 and the page told him the board has an unknown chip, needs an ESP32-P4, and
  // that nothing was written. An identity the loader never read is not a chip that disagrees, and the page must not deny a write
  // it cannot rule out.
  await scenario('a chip the loader never named is not scored as the wrong chip', async function absentChipIsNotWrong() {
    const nameless = await detectPage({probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: probe()}, builds: BUILDS,
                                       rom: {flashId: 0x1740ef}, service: service()});   // no `chip`: the loader synced and named none
    pick(nameless, BOARD);
    await nameless.install('new', {chip: undefined});
    await nameless.clock.advance(8000);
    const said = nameless.$('banner').textContent;
    check(!/undefined|unknown-/.test(said) && !/needs an/.test(said), 'no chip read: the page does not name a chip it never read, nor call it the wrong one: ' + said.slice(0, 220));
    check(/could not tell which chip/.test(said), 'it says it could not tell which chip it is: ' + said.slice(0, 220));
    const other = await detectPage({probe: {mode: 'boot-report', hello: CORNER_HELLO, steps: probe()}, builds: BUILDS,
                                    rom: {chip: 'ESP32-C3', flashId: 0x1740ef}, service: service()});
    pick(other, BOARD);
    await other.install('new', {chip: 'ESP32-C3'});
    await other.clock.advance(8000);
    check(/ESP32-C3/.test(other.$('banner').textContent) && /Nothing was written/.test(other.$('banner').textContent) && other.writes.length === 0,
          'and a chip that really disagrees is still refused by name, with nothing written: ' + other.$('banner').textContent.slice(0, 220));
  });
  // @req WEB-109 - someone flashed an M5Stack Tab5 on 2026-12-25, the write succeeded, and the page then said the board has an
  // "unknown" chip, needs an ESP32-P4, and that nothing was written. `panel_setup_announce` names four chips and prints "unknown"
  // for every other, so each ESP32-P4, C6, C2 and H2 board says that; the page read the word as a chip disagreeing with the board
  // it had just written. Those boards can only be reflashed by this page, so the page must carry the word for good.
  await scenario('a panel that could not name its chip is not refused as the wrong board, and a write is never denied (WEB-109)', async function chipUnknownIsAbsent() {
    const nameless = await announcing('unknown');
    const said = nameless.$('banner').textContent;
    check(!/unknown/.test(said) && !/Nothing was written/.test(said), 'a chip the panel could not name is no verdict: ' + said.slice(0, 200));
    check(!inBanner(nameless, 'wrongDetect'), 'and the install is not sent back to detection: ' + nameless.$('banner').innerHTML.slice(0, 160));
    // @req WEB-109 - the ordering: the ROM loader read this silicon and already refused a board whose chip differed, so a firmware's
    // word about its own chip may not overrule it. A panel naming another chip after that read is believed over, not acted on.
    const other = await announcing('ESP32-C3');
    check(!inBanner(other, 'wrongDetect') && !/ESP32-C3/.test(other.$('banner').textContent),
          'a self-report that contradicts the chip the loader read does not overrule it: ' + other.$('banner').textContent.slice(0, 200));
    check(other.$('flashLog').textContent.includes('ESP32-S3') && !other.$('flashLog').textContent.includes('chip ESP32-C3'),
          'and the report keeps the chip the loader read: ' + (other.$('flashLog').textContent.match(/chip [^,]*/) || [''])[0]);
    // Both halves of the fault put back: the word read as a chip, the self-report preferred, and the write denied. A tester's card
    // must come back, or this proves nothing.
    const planted = await announcing('unknown', [['!S.chipRead && chipNamed(m.chip) && m.chip !== S.pending.chip', 'm.chip && m.chip !== S.pending.chip'],
                                                 [`esc(wroteNothing()) + '<p><button class="btn" id="wrongDetect">'`,
                                                  `esc(FP.say('page.written.none')) + '<p><button class="btn" id="wrongDetect">'`]]);
    const back = planted.$('banner').textContent;
    check(/unknown/.test(back) && /Nothing was written/.test(back) && inBanner(planted, 'wrongDetect'),
          'with the fault planted back a tester\u2019s own card returns: ' + back.slice(0, 200));
    // The ordering alone reversed: the panel's word overwrites the loader's read, and the report shows a chip nobody read off the silicon.
    const asWas = [["S.silicon = msg;\n        S.chip = S.chipRead || chipNamed(msg.chip) || S.chip;", "S.silicon = msg;\n        S.chip = msg.chip || S.chip;"],
                   ["S.chip = S.chipRead || chipNamed(msg.chip) || S.chip;\n        // `up` marks", "S.chip = msg.chip || S.chip;\n        // `up` marks"]];
    const reversed = await announcing('unknown', asWas);
    check(reversed.$('flashLog').textContent.includes('chip unknown'),
          'reversing the source order puts the panel\u2019s word back in the report: ' + (reversed.$('flashLog').textContent.match(/chip [^,]*/) || [''])[0]);
  });

  // @req WEB-109 - what keeps the fault from coming back a fifth time: every comparison of a chip a firmware reported
  // asks chipNamed first. A comparison added without the guard turns this red.
  await scenario('every comparison of a chip a firmware reported asks chipNamed first', async function guardedEverywhere() {
    const asks = text => text.split('\n').filter(line => /\b(m|msg)\.chip !== /.test(line));
    const published = generatePage(), compared = asks(published);
    check(compared.length > 0 && compared.every(line => /chipNamed\((m|msg)\.chip\)/.test(line)),
          compared.length + ' comparison(s), each behind chipNamed: ' + compared.map(line => line.trim().slice(0, 64)).join(' | '));
    const planted = published.replace(/chipNamed\((m|msg)\.chip\) && /, '');
    check(asks(planted).some(line => !/chipNamed\((m|msg)\.chip\)/.test(line)), 'and the check sees a comparison with the guard taken out');
  });
}
// The picked board written and handed over, with the chip word the panel announces itself by.
async function announcing(chip, mutate) {
  const door = {up: false, cfg: 'none', wifi: false, quiet: false, chip};
  // The loader reads the real silicon (ESP32-S3 here); every line the firmware prints carries `chip`, the word its own table gave it.
  const page = await installed({page: {probe: {mode: 'boot-report', hello: CORNER_HELLO, chip, steps: probe(panelDoor(door))}, mutate}});
  await until(page, 'testTry');
  await drawn(page, ...GOOD);
  await page.clock.advance(12000);
  return page;
}

module.exports = async function probeFirstScenarios(tools) { await colourScenarios(tools); await verdictScenarios(tools); await silenceScenarios(tools); await chipIdentityScenarios(tools); await unnamedChipScenario(tools); await passScenarios(tools); await passHeldScenarios(tools); await pickScenarios(tools); await waitScenarios(tools); await besideScenarios(tools); await handoverScenarios(tools); await addressScenarios(tools); await repairScenarios(tools); await touchScenarios(tools); await untestableScenarios(tools); await anyBusScenarios(tools); };

const source = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8');
const pureOf = text => new Function(text.slice(text.indexOf('const QUESTION_LINE_MAX'), text.indexOf('\n', text.indexOf('const QUESTION_LINE_MAX'))) + '\n' +
  text.slice(text.indexOf('// --- the probe-first install'), text.indexOf('// A console line the probe printed')) + '\nreturn {testPlan, mapLines, flagRepair, colourVerdict};')();
const pure = pureOf(source);
const moduleOf = async () => pure;
module.exports.probe = probe;
module.exports.panelDoor = panelDoor;
module.exports.inOrder = inOrder;
module.exports.sendWhenOffered = sendWhenOffered;
module.exports.writtenWifi = writtenWifi;
module.exports.service = service;
module.exports.OPTIONS = OPTIONS;
