// @req WEB-115
// Several boards one after another in one page session: what the page holds of a board - its settings, its passed test, its glass's
// verdict - ends with that board, named by the address the ROM loader read, and no settings go to a board without a press
// where that address is not the one read. One board, start to finish, is asked nothing extra (tools/test_page.js runs this).
'use strict';
const {detectPage, confirmOnGlass, HELLO, BOARDS_FIXTURE, ProbeSim, FakePort} = require('./pageharness');   // namecheck: ok the harness's own export
const {clickValue, offersSend} = require('./pageanswer');
const {probe, panelDoor, service} = require('./test_page_probefirst');

const BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const FIRST = 'esp32-4848s040c', SECOND = 'esp32_1732s019';
const FIRST_MAC = 'C0:4E:30:00:8B:00', SECOND_MAC = 'C0:4E:30:00:99:11';
const NAME = Object.fromEntries(BOARDS_FIXTURE.boards.map(board => [board.id, board.name]));
const PICTURES = ['ok', 'blue', 'white', 'red', 'green', 'tl'];
const CORNER_HELLO = Object.assign({}, HELLO, {letter: false});
const WORDS = {
  en: {unread: 'The page could not read this board\'s address. Send the settings only if this is the board you tested.', other: 'That was another board. Nothing was written. Choose it from the list, or detect it.',
    unplugged: 'The board was unplugged, and the page cannot tell whether this is the same one. Choose it from the list, or detect it.', on: 'The settings are on the board.', lost: 'The board on this port has no settings in this browser. Choose it from the list, or detect it.', wait: 'The panel restarts into the new setup and then asks you to confirm it on its screen.'},
  de: {unread: 'Die Seite konnte die Adresse dieses Boards nicht lesen. Sende die Einstellungen nur, wenn es das getestete Board ist.', other: 'Das war ein anderes Board. Es wurde nichts geschrieben. Wähle es aus der Liste oder erkenne es.',
    unplugged: 'Das Board wurde abgezogen, und die Seite kann nicht erkennen, ob es dasselbe ist. Wähle es aus der Liste oder erkenne es.', lost: 'Das Board an diesem Port hat in diesem Browser keine Einstellungen. Wähle es aus der Liste oder erkenne es.'},
};

const text = (page, id) => page.$(id).textContent.replace(/\s+/g, ' ').trim();
const shows = (page, id) => page.step().includes('id="' + id + '"');
const setupsOf = simulator => simulator.sent.filter(line => line.startsWith('setup '));
const recorded = page => [...page.store.entries()].filter(([key]) => key.includes(':board:')).map(([, value]) => JSON.parse(value)).map(record => record.mac + ' ' + record.board_id).sort();
const pick = (page, id) => page.$('boardList').querySelectorAll('[data-pick]').concat(page.$('pickUnsupported').querySelectorAll('[data-pick]')).find(button => button.dataset.pick === id).click();
async function until(page, holds, limit = 160) {
  for (let spent = 0; spent < limit && !holds(page); spent++) await page.clock.advance(250);
  return holds(page);
}
const boardSteps = () => probe(panelDoor({up: false, cfg: 'none', wifi: false}));

// The person answers the probe's pictures and taps the marks, until the page sends the settings or asks before it does.
async function passTest(page, simulator = page.sim) {
  if (!(await until(page, shown => shows(shown, 'testTry')))) return false;
  page.click('testTry');
  for (const answer of PICTURES) {
    if (!(await until(page, shown => shows(shown, 'fpAnswer0')))) return false;
    clickValue(page, answer);
    await page.clock.advance(300);
  }
  if (await until(page, shown => shows(shown, 'touchTry'), 8)) page.click('touchTry');
  return until(page, shown => setupsOf(simulator).length > 0 || offersSend(shown));
}
async function keepOnGlass(page, wifi) {
  await until(page, shown => text(shown, 'fpConfirm') !== '', 40);
  const asked = text(page, 'fpConfirm');
  await confirmOnGlass(page, undefined, wifi);
  return asked;
}
async function firstBoardDone(options = {}, wifi = 'skip') {
  const page = await detectPage(Object.assign({probe: {mode: 'boot-report', hello: CORNER_HELLO, mac: FIRST_MAC, steps: boardSteps()}, builds: BUILDS,
    service: service(), rom: {flashId: 0x1840ef, mac: FIRST_MAC}}, options));
  pick(page, FIRST);
  await page.install('new');
  await passTest(page);
  await keepOnGlass(page, wifi);
  return page;
}
// The person goes back to the list, pulls the cable and plugs it into another board, whose own port the browser hands out.
async function swapTo(page, rom, steps = boardSteps()) {
  page.click('cardBack');
  await page.clock.advance(500);
  await page.unplug();
  const simulator = new ProbeSim(page.clock, {mode: 'boot-report', mac: rom.mac, chip: 'ESP32-S3', hello: CORNER_HELLO, steps});
  const port = new FakePort(simulator, {info: {usbVendorId: 0x1a86, usbProductId: 0x7523}});
  Object.assign(page.rom, {mac: undefined, macUnreadable: false}, rom);
  page.chooser.pick = port;
  page.ports.push(port);
  page.fireSerial('connect', port);
  await page.clock.advance(2000);
  return simulator;
}
const pageSays = page => ['banner', 'cardHead', 'fpBox', 'sendNote', 'sendBox', 'fpConfirm', 'progress'].map(id => text(page, id)).join(' ');

// A board whose address was not read: the page asks with its reason and the board's name, waits as long as it takes, and sends on the press.
async function askedFirst(page, id, simulator) {
  const wrong = [], card = page.cardSeen();
  if (!text(page, 'sendBox').includes(NAME[id])) wrong.push('the button names another board: ' + text(page, 'sendBox'));
  if (!card.body.includes(WORDS.en.unread)) wrong.push('it does not say why it asks: ' + card.body);
  await page.clock.advance(60000);
  if (setupsOf(simulator).length) wrong.push('settings went without a press');
  page.click('sendCfg');
  await page.clock.advance(500);
  return wrong;
}

// What went wrong on the second board between its Install and its own passed test; empty when nothing did.
async function secondInstall(page, id, simulator, expected) {
  const wrong = [];
  pick(page, id);
  await page.install('new');
  await page.clock.advance(20000);
  if (setupsOf(simulator).length || simulator.sent.includes('boot panel')) wrong.push('it was started or set up before its own test: ' + simulator.sent.join(' | ').slice(0, 300));
  if (id !== FIRST && pageSays(page).includes(NAME[FIRST])) wrong.push('the page speaks of the first board: ' + pageSays(page).slice(0, 300));
  if (!(await passTest(page, simulator))) { wrong.push('its own test was never put or never passed: ' + pageSays(page).slice(0, 300)); return wrong; }
  if (!expected.address) wrong.push(...await askedFirst(page, id, simulator));
  else if (offersSend(page)) wrong.push('it asks for a press although the address is the tested board\'s: ' + pageSays(page).slice(0, 300));
  const [line = ''] = setupsOf(simulator), address = expected.address ? 'mac=' + expected.address + ' ' : '';
  if (!line.startsWith('setup ' + address + 'id=' + id + ' ') || setupsOf(simulator).length !== 1) wrong.push('the line: ' + setupsOf(simulator).join(' | ').slice(0, 200));
  await until(page, shown => text(shown, 'sendBox').includes(WORDS.en.on), 40);
  if (!text(page, 'sendBox').includes(WORDS.en.on)) wrong.push('it was never told that the settings are on the board: ' + pageSays(page).slice(0, 300));
  const asked = await keepOnGlass(page);
  if (!asked.includes(WORDS.en.wait) || /Kept/.test(asked)) wrong.push('its glass was not asked, the first one\'s verdict stood: ' + asked.slice(0, 200));
  if (recorded(page).join() !== expected.records.join()) wrong.push('the browser\'s list: ' + recorded(page).join());
  return wrong;
}

// The rollback path replays the last start; with the reset taken out it starts the next board with the last one's settings.
const FORGETS_NOTHING = [["    Object.assign(S, {pending: null, bootArgs: null, bootPanel: false, handoverSent: false,", "    Object.assign({}, {pending: null, bootArgs: null, bootPanel: false, handoverSent: false,"]];
const KEEPS_PASS = [["        sameBoard: () => !passed || S.sameBoard || (tested && !S.mac && !passedOn),", "        sameBoard: () => true,"],
  ["    FP.forgetPass();\n    WIFI.reset();   // this board's", "    WIFI.reset();   // this board's"]];

// The write and the test are done and the panel is starting when the cable comes out; `rom` and the simulator are what is plugged in instead.
async function unpluggedBeforeSend(rom, {language = 'en', mutate, info, simulator, unplugged = 0} = {}) {
  const page = await detectPage({lang: language, mutate, port: info ? {info} : {}, probe: {mode: 'boot-report', hello: CORNER_HELLO, mac: FIRST_MAC, steps: boardSteps()}, builds: BUILDS,
    service: service(), rom: {flashId: 0x1840ef, mac: FIRST_MAC}});
  pick(page, FIRST);
  await page.install('new');
  if (!(await until(page, shown => shows(shown, 'testTry')))) throw new Error('no test');
  page.click('testTry');
  for (const answer of PICTURES) { await until(page, shown => shows(shown, 'fpAnswer0')); clickValue(page, answer); await page.clock.advance(300); }
  if (await until(page, shown => shows(shown, 'touchTry'), 8)) page.click('touchTry');
  for (let spent = 0; spent < 400 && !page.sim.sent.includes('boot panel'); spent++) await page.clock.advance(50);
  const sessions = page.writes.calls.filter(call => call === 'main').length, next = simulator ? new ProbeSim(page.clock, simulator) : page.sim;
  const port = new FakePort(next, {info: info || {usbVendorId: 0x1a86, usbProductId: 0x7523}});
  await page.unplug();
  await page.clock.advance(unplugged);
  if (next === page.sim && !info) next.reset();   // the cable powered it: it starts again
  Object.assign(page.rom, {mac: undefined, macUnreadable: false}, rom);
  page.ports.push(port);
  page.fireSerial('connect', port);
  await page.clock.advance(60000);
  return {page, next, read: page.writes.calls.filter(call => call === 'main').length - sessions};
}
const OTHER_BOARD = () => ({mode: 'boot-report', mac: SECOND_MAC, chip: 'ESP32-S3', hello: CORNER_HELLO, steps: boardSteps()});
const IGNORES_UNPLUG = [["Date.now() - (S.restartAt || 0) > ORDERED_RESTART_MS) S.boardLeft = true;", "Date.now() - (S.restartAt || 0) > ORDERED_RESTART_MS) S.boardLeft = false;"]];

async function unpluggedScenarios({check, scenario}) {
  await scenario('one board from start to finish: the settings go by themselves to the board whose address was read, with no press after the test (WEB-115)', async function normalInstall() {
    for (const language of ['en', 'de']) {
      const page = await detectPage({lang: language, probe: {mode: 'boot-report', hello: CORNER_HELLO, mac: FIRST_MAC, steps: boardSteps()}, builds: BUILDS, service: service(), rom: {flashId: 0x1840ef, mac: FIRST_MAC}});
      let asked = false;
      const advance = page.clock.advance;
      page.clock.advance = async ms => { const result = await advance(ms); asked = asked || offersSend(page); return result; };
      pick(page, FIRST);
      await page.install('new');
      const tested = await passTest(page), [line = ''] = setupsOf(page.sim);
      check(tested && !asked && line.startsWith('setup mac=' + FIRST_MAC + ' id=' + FIRST + ' '), language + ': sent with its address, no Send card shown at any moment: ' + asked + ' ' + line.slice(0, 60));
      const glass = await keepOnGlass(page);
      await page.clock.advance(60000);
      check(glass !== '' && setupsOf(page.sim).length === 1 && !asked && recorded(page).join() === FIRST_MAC + ' ' + FIRST, language + ': once, asked on its glass, kept and listed: ' + setupsOf(page.sim).length + ' ' + recorded(page).join());
    }
  });
  await scenario('a board unplugged between the write and the send is read again: the same one goes on by itself, another gets nothing and is told apart (WEB-115)', async function swapped() {
    const same = await unpluggedBeforeSend({mac: FIRST_MAC});
    check(same.read === 1 && setupsOf(same.next).length === 1 && !offersSend(same.page), 'the same board: read once more, then its settings, no press: ' + same.read + ' ' + setupsOf(same.next).length + ' ' + pageSays(same.page).slice(0, 200));
    for (const language of ['en', 'de']) {
      for (const [what, rom] of [['other', {mac: SECOND_MAC}], ['unplugged', {macUnreadable: true}]]) {
        const {page, next} = await unpluggedBeforeSend(rom, {language, simulator: OTHER_BOARD()}), card = page.cardSeen();
        check(setupsOf(next).length === 0 && !next.sent.includes('boot panel') && !offersSend(page), language + ' ' + what + ': it is started and sent nothing: ' + next.sent.join(' | '));
        check(card.body === WORDS[language][what] && recorded(page).length === 0, language + ' ' + what + ': and the person is told: ' + card.body);
      }
    }
    const mutant = await unpluggedBeforeSend({mac: SECOND_MAC}, {simulator: OTHER_BOARD(), mutate: IGNORES_UNPLUG});
    check(mutant.page.cardSeen().body !== WORDS.en.other, 'mutation: a page that ignores the unplugging does not tell the boards apart: ' + mutant.page.cardSeen().body.slice(0, 160));
  });
  await scenario('native USB leaves the port at a restart the page ordered: no second look at the address and no press (WEB-115)', async function nativeRestart() {
    const native = {usbVendorId: 0x303a, usbProductId: 0x1001};
    const {page, next, read} = await unpluggedBeforeSend({mac: FIRST_MAC}, {info: native});
    check(read === 0 && setupsOf(next).length === 1 && !offersSend(page), 'read ' + read + ' times, ' + setupsOf(next).length + ' line: ' + pageSays(page).slice(0, 200));
    const later = await unpluggedBeforeSend({mac: SECOND_MAC}, {info: native, simulator: OTHER_BOARD(), unplugged: 20000});
    check(setupsOf(later.next).length === 0, 'another native board gets nothing: ' + later.next.sent.join(' | '));
  });
}

module.exports = async function secondBoardScenarios({check, scenario}) {
  await unpluggedScenarios({check, scenario});
  await scenario('a second board of another model gets its own test and its own settings, and nothing of the first (WEB-115)', async function twoModels() {
    const page = await firstBoardDone();
    check(recorded(page).join() === FIRST_MAC + ' ' + FIRST, 'the first board is set up and in the list: ' + recorded(page).join());
    const simulator = await swapTo(page, {mac: SECOND_MAC});
    check(simulator.sent.every(line => !/^(setup |boot panel)/.test(line)) && !offersSend(page), 'plugging it in sends and offers nothing: ' + simulator.sent.join(' | '));
    const wrong = await secondInstall(page, SECOND, simulator, {address: SECOND_MAC, records: [FIRST_MAC + ' ' + FIRST, SECOND_MAC + ' ' + SECOND]});
    check(wrong.length === 0, wrong.length ? wrong.join('; ') : 'tested, named, addressed, asked on its glass and listed as itself');
  });

  await scenario('mutation: a page that forgets nothing sends the first board\'s start or settings on, and the check above catches it', async function mutant() {
    const page = await firstBoardDone({mutate: FORGETS_NOTHING});
    const simulator = await swapTo(page, {mac: SECOND_MAC});
    const wrong = await secondInstall(page, SECOND, simulator, {address: SECOND_MAC, records: [FIRST_MAC + ' ' + FIRST, SECOND_MAC + ' ' + SECOND]});
    check(wrong.length > 0, 'caught: ' + wrong.join('; ').slice(0, 300));
  });

  await scenario('a second board of the same model is tested itself: the first one\'s pass is not its own (WEB-115)', async function sameModel() {
    const records = [FIRST_MAC + ' ' + FIRST, SECOND_MAC + ' ' + FIRST], run = async options => {
      const page = await firstBoardDone(options);
      return secondInstall(page, FIRST, await swapTo(page, {mac: SECOND_MAC}), {address: SECOND_MAC, records});
    };
    const wrong = await run();
    check(wrong.length === 0, wrong.length ? wrong.join('; ') : 'its pictures were put, then its settings went on the press');
    const planted = await run({mutate: KEEPS_PASS});
    check(planted.length > 0, 'mutation: a pass that travels skips its test, and that is caught: ' + planted.join('; ').slice(0, 200));
  });

  await scenario('the same board twice keeps its passed test, is written with its own settings and asked on its glass again (WEB-115)', async function sameBoard() {
    const page = await firstBoardDone(), writes = page.writes.length;
    page.click('cardBack');
    pick(page, FIRST);
    await page.install('new');
    page.sim.say({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: FIRST, panel: '480x480'});
    const asked = await keepOnGlass(page);
    check(page.writes.length === writes + 1 && !shows(page, 'testTry'), 'one more write and no second round of pictures: ' + (page.writes.length - writes));
    check(asked.includes(WORDS.en.wait), 'the new install is confirmed on its own glass: ' + asked.slice(0, 200));
    check(recorded(page).join() === FIRST_MAC + ' ' + FIRST, 'and the list holds it once: ' + recorded(page).join());
  });

  await scenario('a board whose address cannot be read starts from nothing and is not listed as another (WEB-115, SEC-24)', async function unread() {
    const page = await firstBoardDone();
    const simulator = await swapTo(page, {macUnreadable: true});
    const wrong = await secondInstall(page, SECOND, simulator, {address: null, records: [FIRST_MAC + ' ' + FIRST]});
    check(wrong.length === 0, wrong.length ? wrong.join('; ') : 'tested, set up unaddressed on the press, and the list still names only the first');
    const twin = await firstBoardDone(), other = await swapTo(twin, {macUnreadable: true});
    const same = await secondInstall(twin, FIRST, other, {address: null, records: [FIRST_MAC + ' ' + FIRST]});
    check(same.length === 0, same.length ? same.join('; ') : 'nor does an unread board of the same model inherit the pass');
  });

  await scenario('a panel without settings, plugged in after a finished board or while its Wi-Fi is still asked, is told apart and offered nothing of it (WEB-115)', async function pluggedPanel() {
    for (const [language, words, wifi] of [['en', WORDS.en, 'skip'], ['de', WORDS.de, 'skip'], ['en', WORDS.en, 'wait'], ['de', WORDS.de, 'wait']]) {
      const page = await firstBoardDone({lang: language}, wifi), sent = setupsOf(page.sim).length;
      page.sim.say({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: '', panel: '0x0'});
      await page.clock.advance(60000);
      const card = page.cardSeen();
      check(card.body === words.lost, language + ', Wi-Fi ' + wifi + ': the card says what the page knows and nothing else: ' + card.body);
      check(!offersSend(page) && setupsOf(page.sim).length === sent, language + ': and nothing is offered or sent: ' + text(page, 'sendBox'));
    }
  });
};

Object.assign(module.exports, {firstBoardDone, passTest, swapTo, pick, text, until, setupsOf, recorded, boardSteps, BUILDS, FIRST, SECOND, FIRST_MAC, SECOND_MAC, NAME, CORNER_HELLO});

if (require.main === module) {
  let fails = 0;
  const check = (ok, what) => { if (!ok) fails++; console.log((ok ? '  ok    ' : '  FAIL  ') + what); };
  const scenario = async (name, run) => { console.log(name); try { await run(); } catch (error) { fails++; console.log('  THREW ' + (error && error.stack || error)); } };
  module.exports({check, scenario}).then(() => { console.log(fails ? fails + ' failed' : 'all passed'); process.exit(fails ? 1 : 0); });
}
