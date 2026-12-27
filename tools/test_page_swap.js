// @req WEB-115
// The cable is moved to another board while the page still asks something about the first one - its screen check, its Wi-Fi - or comes
// back into the same board. The question goes with the board it was about (tools/test_page.js runs this).
'use strict';
const {confirmOnGlass, detectPage, ProbeSim, FakePort} = require('./pageharness');   // namecheck: ok the harness's own export
const {offersSend} = require('./pageanswer');
const {probe, panelDoor, service} = require('./test_page_probefirst');
const first = require('./test_page_secondboard');
const {pick, text, until, setupsOf, recorded, BUILDS, FIRST, SECOND, FIRST_MAC, SECOND_MAC, NAME, CORNER_HELLO} = first;

const BRIDGE = {usbVendorId: 0x1a86, usbProductId: 0x7523}, NATIVE = {usbVendorId: 0x303a, usbProductId: 0x1001};
const NETWORK = 'Workshop Net', PASSWORD = 'planted-swap-4711';
const WORDS = {
  en: {other: 'That was another board. Nothing was written. Choose it from the list, or detect it.',
    unknown: 'The board was unplugged, and the page cannot tell whether this is the same one. Choose it from the list, or detect it.'},
  de: {other: 'Das war ein anderes Board. Es wurde nichts geschrieben. Wähle es aus der Liste oder erkenne es.',
    unknown: 'Das Board wurde abgezogen, und die Seite kann nicht erkennen, ob es dasselbe ist. Wähle es aus der Liste oder erkenne es.'},
};
const SETTLED = language => require('./i18n/fingerprint.' + language + '.json')['page.settings.on'];
const asksWifi = page => text(page, 'wifiStepHost') !== '' && page.$('side').dataset.view === 'wifi';
const announce = (simulator, cfg, id = '', wifi = false) => simulator.say({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg, id, panel: '480x480', wifi});

// The settings are stored and the glass has not answered yet.
async function checkOpen(options = {}) {
  const page = await detectPage(Object.assign({probe: {mode: 'boot-report', hello: CORNER_HELLO, mac: FIRST_MAC, steps: first.boardSteps()}, builds: BUILDS,
    service: service(), rom: {flashId: 0x1840ef, mac: FIRST_MAC}}, options));
  if (options.unshared) page.$('shareOff').checked = true;
  pick(page, FIRST);
  await page.install('new');
  if (!(await first.passTest(page))) throw new Error('the first board never passed its test');
  if (offersSend(page)) page.click('sendCfg');
  if (!(await until(page, shown => text(shown, 'fpConfirm') !== '', 40))) throw new Error('the first glass was never asked');
  return page;
}
async function wifiOpen(options) {
  const page = await checkOpen(options);
  await confirmOnGlass(page, undefined, 'wait');
  if (!asksWifi(page)) throw new Error('the Wi-Fi was never asked');
  return page;
}
// The cable comes out and goes into a board that already runs the panel; without `rom` into the same one.
async function moveCable(page, {rom, cfg = 'none', id = '', info = BRIDGE, away = 5000, stay = 23000} = {}) {
  const simulator = rom ? new ProbeSim(page.clock, {mode: 'panel', mac: SECOND_MAC, chip: 'ESP32-S3', hello: CORNER_HELLO, steps: probe(panelDoor({up: true, cfg, wifi: false}))}) : page.sim;
  if (!rom) Object.assign(simulator, {mode: 'panel', steps: probe(panelDoor({up: true, cfg, wifi: false}))});   // its panel stored the line, so a reset starts that and no probe
  const port = new FakePort(simulator, {info});
  await page.unplug(page.ports[page.ports.length - 1]);
  await page.clock.advance(away);
  if (rom) Object.assign(page.rom, {mac: undefined, macUnreadable: false}, rom);
  page.ports.push(port);
  page.fireSerial('connect', port);
  await page.clock.advance(Math.min(3000, stay));
  const told = page.cardSeen().body;
  for (let spent = 3000; spent < stay; spent += 2500) { await page.clock.advance(2500); announce(simulator, cfg, id); }   // a panel repeats its line every few seconds
  return {simulator, told};
}
// What is wrong with the page after another board came; empty when it told the person so and kept everything of the first one from it.
function aboutOther(page, {simulator, told}, said) {
  const wrong = [], card = page.cardSeen();
  if (told !== said) wrong.push('the card: ' + told);
  if (card.body.includes(NAME[FIRST]) || card.actions.some(action => action.text.includes(NAME[FIRST]))) wrong.push('it still speaks of the first board: ' + card.body);
  if (offersSend(page) || setupsOf(simulator).length) wrong.push('settings offered or sent: ' + setupsOf(simulator).join(' | '));
  if (asksWifi(page) || page.step().includes('wifiPass')) wrong.push('it still asks for the first board\'s Wi-Fi');
  if (text(page, 'fpConfirm')) wrong.push('it still asks for the first board\'s glass: ' + text(page, 'fpConfirm'));
  if (recorded(page).some(row => row.startsWith(SECOND_MAC))) wrong.push('it lists the other board as set up');
  return wrong;
}

const IGNORES = [['(S.settled || S.pending || FP.glassAsks() || S.wifiAsks)', '(S.pending && !S.settled)']];
async function alreadySetUp({check, scenario}) {
  await scenario('a second board that is already set up is told not to share itself, and asked whether to keep its settings or take new ones (WEB-30, WEB-57)', async function second() {
    const met = async (updated, mutate) => {
      const page = await checkOpen({unshared: true, mutate}), wrong = [];
      await confirmOnGlass(page);
      if (page.sim.sent.filter(line => line === 'screen share 0').length !== 1) wrong.push('the first board was not told once');
      const {simulator} = await moveCable(page, {rom: {mac: SECOND_MAC}, cfg: 'stored', id: 'other-panel'});
      if (updated) {   // the software is updated, the settings are kept: the panel says so again as it starts
        page.click('cardBack');
        await page.clock.advance(300);
        pick(page, FIRST);
        simulator.sent.length = 0;
        await page.install('panel');
        announce(simulator, 'stored', 'other-panel');
        await page.clock.advance(300);
      }
      const told = simulator.sent.filter(line => line === 'screen share 0').length;
      if (told !== 1) wrong.push('the second board was told ' + told + ' times not to share');
      const ways = page.cardSeen().actions.map(action => action.id);
      if (!ways.includes('storedUse')) wrong.push('no question about its settings: ' + page.cardSeen().body);
      if (updated && !ways.includes('storedReplace')) wrong.push('no way to replace them: ' + ways.join());
      if (updated && !wrong.length) {
        page.click('storedReplace');
        await page.clock.advance(1000);
        const lines = setupsOf(simulator);
        if (lines.length !== 1 || !lines[0].includes('mac=' + SECOND_MAC)) wrong.push('the new settings did not go: ' + lines.join(' | '));
      }
      return wrong;
    };
    for (const updated of [false, true]) {
      const wrong = await met(updated), how = updated ? 'after an update: ' : 'plugged in: ';
      check(wrong.length === 0, how + wrong.join('; '));
      check((await met(updated, [['oneGo: false, sending: false, shareSent: false,', 'oneGo: false, sending: false,']])).length > 0, 'mutation: ' + how + 'a choice not to share told once per tab is caught');
      check((await met(updated, [['settled: null, oneGo: false, sending: false,', 'oneGo: false, sending: false,']])).length > 0, 'mutation: ' + how + 'a first board that stands for the next is caught');
    }
  });
}

// The page holds no record of a board whose own settings are used; what is asked about it is still its own.
async function storedSettingsUsed({check, scenario}) {
  await scenario('after "Use the stored settings" the screen check and the Wi-Fi typed go to no other board (WEB-57, WEB-115)', async function used() {
    const unread = {flashId: 0x1840ef, macUnreadable: true};
    const second = async (finished, open, mutate) => {
      const page = await checkOpen(finished ? {mutate} : {mutate, rom: unread}), wrong = [];
      if (finished) await confirmOnGlass(page);
      const met = await moveCable(page, finished ? {rom: {mac: SECOND_MAC}, cfg: 'stored', id: 'other-panel'} : {cfg: 'stored', id: FIRST});
      page.click('storedUse');
      await page.clock.advance(500);
      met.simulator.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74});
      await page.clock.advance(200);
      if (open === 'wifi') {
        met.simulator.say({t: 'confirm', state: 'kept', input: 'touch'});
        await page.clock.advance(500);
        page.$('wifiSsid').value = NETWORK;
        page.$('wifiPass').value = PASSWORD;
      }
      const third = await moveCable(page, {rom: {mac: 'C0:4E:30:00:77:33'}, cfg: 'stored', id: 'third-panel'});
      if (asksWifi(page)) { page.click('wifiSend'); await page.clock.advance(500); wrong.push('the Wi-Fi is still asked'); }
      if (third.simulator.sent.some(line => line.includes(encodeURIComponent(NETWORK)) || line.includes(PASSWORD))) wrong.push('the Wi-Fi went to it');
      if (text(page, 'fpConfirm')) wrong.push('the glass is still asked: ' + text(page, 'fpConfirm'));
      return wrong;
    };
    for (const finished of [false, true]) for (const open of ['glass', 'wifi']) {
      const wrong = await second(finished, open);
      check(wrong.length === 0, (finished ? 'a board plugged in second, ' : 'a board of unread address, ') + open + ': ' + wrong.join('; '));
    }
    const quick = async mutate => {   // native USB, no address, moved within the 15 s after the restart that precedes the question
      const page = await checkOpen({port: {info: NATIVE}, rom: unread, mutate});
      page.sim.say({t: 'confirm', state: 'derived', input: 'touch', touch: 'swap'});
      await page.clock.advance(100);
      await moveCable(page, {cfg: 'stored', id: FIRST, info: NATIVE, away: 500, stay: 1000});
      page.sim.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74});
      await page.clock.advance(200);
      page.sim.say({t: 'confirm', state: 'kept', input: 'touch'});
      await page.clock.advance(500);
      page.$('wifiSsid').value = NETWORK;
      page.$('wifiPass').value = PASSWORD;
      const {simulator} = await moveCable(page, {rom: {macUnreadable: true}, cfg: 'stored', id: 'other-panel', info: NATIVE, away: 500});
      if (asksWifi(page)) { page.click('wifiSend'); await page.clock.advance(500); }
      return simulator.sent.some(line => line.includes(PASSWORD));
    };
    check(!(await quick()) && await quick([["if (['asking', 'kept'].includes(msg.state)) S.restartAt = 0;", '']]), 'nor within the 15 s of a restart, once the board has asked its question');
    const undone = async mutate => {
      const page = await checkOpen({mutate});
      await confirmOnGlass(page);
      const met = await moveCable(page, {rom: {mac: SECOND_MAC}, cfg: 'stored', id: 'other-panel'});
      page.click('storedUse');
      await page.clock.advance(500);
      met.simulator.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74});
      await page.clock.advance(200);
      met.simulator.say({t: 'confirm', state: 'reverted', input: 'touch', reason: 'timeout'});
      await page.clock.advance(20000);
      await moveCable(page, {rom: {mac: 'C0:4E:30:00:77:33'}, cfg: 'stored', id: 'third-panel'});
      return page.cardSeen().body;
    };
    const asked = 'This board already has settings';
    check((await undone()).includes(asked) && !(await undone([['(S.settled || S.pending', '(S.pending']])).includes(asked), 'and after such a check went back the next board is asked about its own settings');
    const planted = await second(false, 'wifi', [['(S.settled || S.pending || FP.glassAsks() || S.wifiAsks)', 'S.pending']]);
    check(planted.includes('the Wi-Fi went to it'), 'mutation: a page that asks for a record first sends the network on: ' + planted.join('; '));
  });
}

async function afterTheCheck({check, scenario}) {
  await scenario('another board plugged in after the first one\'s screen check ended, kept or failed, gets none of its settings and is not called set up (WEB-115)', async function ended() {
    const next = async (verdict, state, options) => {
      const page = await checkOpen(options);
      await confirmOnGlass(page, verdict);
      await page.clock.advance(20000);
      const moved = await moveCable(page, Object.assign({rom: {mac: SECOND_MAC}}, state)), wrong = [];
      if (offersSend(page)) wrong.push('it offers the first board\'s settings');
      if (page.cardSeen().body.includes(SETTLED((options || {}).lang || 'en'))) wrong.push('it says the settings are on the board');
      if (setupsOf(moved.simulator).length) wrong.push('it sent ' + setupsOf(moved.simulator).join());
      return wrong;
    };
    const failed = {state: 'reverted', input: 'touch', reason: 'timeout'};
    for (const lang of ['en', 'de']) for (const verdict of [undefined, failed]) for (const state of [{}, {cfg: 'stored', id: 'other-panel'}]) {
      const wrong = await next(verdict, state, {lang});
      check(wrong.length === 0, lang + ' ' + (verdict ? 'failed' : 'kept') + ' ' + (state.cfg || 'empty') + ': ' + wrong.join('; '));
    }
    check((await next(failed, {}, {mutate: IGNORES})).length > 0, 'mutation: after a failed check a page that does not look again is caught');
    check((await next(undefined, {cfg: 'stored', id: 'other-panel'}, {mutate: [["if (S.boardLeft && S.kept && !S.wifiAsks) unknownBoard();", ''], ['(S.settled || S.pending || FP.glassAsks() || S.wifiAsks)', '(S.pending && !S.settled)'], ['!S.wifiAsks && FP.glassKept()', 'false']]})).length > 0, 'mutation: nor is a finished board taken for the next one');
  });
  await scenario('a panel that asks again right after its check failed is drawn its question (WEB-37)', async function asksAgain() {
    const drawn = async mutate => {
      const page = await checkOpen({mutate});
      const ask = async () => { page.sim.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74}); await page.clock.advance(200); return text(page, 'fpConfirm'); };
      await ask();
      page.sim.say({t: 'confirm', state: 'reverted', input: 'touch', reason: 'timeout'});
      await page.clock.advance(1000);
      return ask();
    };
    check((await drawn()).includes('Touch each square'), 'the question stands');
    check(!(await drawn([["box.dataset.shape !== shape || !$('fpConfirmHead')", 'box.dataset.shape !== shape']])).includes('Touch each square'), 'mutation: it is lost where the box was emptied');
  });
}

async function anotherBoard({check, scenario}) {
  await scenario('another board plugged in while the first one\'s screen is still to be confirmed is told apart, empty or set up (WEB-115)', async function duringGlass() {
    for (const language of ['en', 'de']) for (const state of [{}, {cfg: 'stored', id: 'other-panel'}]) {
      const page = await checkOpen({lang: language}), wrong = aboutOther(page, await moveCable(page, Object.assign({rom: {mac: SECOND_MAC}}, state)), WORDS[language].other);
      check(wrong.length === 0, language + ', ' + (state.cfg || 'empty') + ': ' + (wrong.join('; ') || 'told, offered nothing'));
      check(recorded(page).join() === FIRST_MAC + ' ' + FIRST, language + ': the list still holds the first board: ' + recorded(page).join());
    }
    for (const state of [{}, {cfg: 'stored', id: 'other-panel'}]) {
      const page = await checkOpen({mutate: IGNORES}), wrong = aboutOther(page, await moveCable(page, Object.assign({rom: {mac: SECOND_MAC}}, state)), WORDS.en.other);
      check(wrong.length > 0, 'mutation: a page that does not look again is caught, ' + (state.cfg || 'empty') + ': ' + wrong.join('; ').slice(0, 200));
    }
  });

  await scenario('another board plugged in while the first one\'s Wi-Fi is asked gets no network, its address read or not (WEB-115, WEB-57)', async function duringWifi() {
    for (const language of ['en', 'de']) for (const unread of [false, true]) for (const cfg of ['none', 'stored']) {
      const page = await wifiOpen({lang: language, rom: Object.assign({flashId: 0x1840ef}, unread ? {macUnreadable: true} : {mac: FIRST_MAC})});
      page.$('wifiSsid').value = NETWORK;
      page.$('wifiPass').value = PASSWORD;
      const moved = await moveCable(page, {rom: unread ? {macUnreadable: true} : {mac: SECOND_MAC}, cfg, id: 'other-panel'}), wrong = aboutOther(page, moved, WORDS[language][unread ? 'unknown' : 'other']);
      check(wrong.length === 0, language + ', ' + cfg + (unread ? ', unread' : '') + ': ' + (wrong.join('; ') || 'told, the fields are gone'));
      check(!moved.simulator.sent.join('\n').includes(PASSWORD), 'and no password went to it');
    }
    const unread = await checkOpen({rom: {flashId: 0x1840ef, macUnreadable: true}}), {told} = await moveCable(unread, {rom: {mac: SECOND_MAC}});
    check(told === WORDS.en.unknown, 'a first board whose address was never read is not said to be another one: ' + told);
    const page = await wifiOpen({mutate: IGNORES, rom: {flashId: 0x1840ef, macUnreadable: true}});
    const wrong = aboutOther(page, await moveCable(page, {rom: {macUnreadable: true}, cfg: 'stored', id: 'other-panel'}), WORDS.en.unknown);
    check(wrong.length > 0, 'mutation: a page that does not look again is caught: ' + wrong.join('; ').slice(0, 200));
  });

  await scenario('a second board is asked for its Wi-Fi although the first one skipped or typed its own, and shows nothing of it (WEB-57, WEB-115)', async function secondWifi() {
    for (const typed of [false, true]) {
      const page = await wifiOpen();
      page.$('wifiSsid').value = NETWORK;
      if (typed) {
        page.$('wifiPass').value = PASSWORD;
        page.click('wifiSend');
        await page.clock.advance(100);
        page.sim.say({t: 'setup', stored: true, wifi: NETWORK, note: 'saved'});
        await page.clock.advance(100);
        announce(page.sim, 'stored', FIRST, true);
        await page.clock.advance(500);
      } else page.click('wifiSkip');
      await page.clock.advance(1000);
      const simulator = await first.swapTo(page, {mac: SECOND_MAC});
      pick(page, SECOND);
      await page.install('new');
      await first.passTest(page, simulator);
      await until(page, shown => text(shown, 'fpConfirm') !== '', 40);
      await confirmOnGlass({clock: page.clock, sim: simulator, $: page.$, click: page.click}, undefined, 'wait');
      check(asksWifi(page) && page.$('wifiSsid').value === '' && page.$('wifiPass').value === '', (typed ? 'after a stored network' : 'after a skip') + ': asked, and the fields are empty: ' + text(page, 'wifiStepHost').slice(0, 120));
      check(!page.cardSeen().body.includes('Wi-Fi: saved') && !simulator.sent.some(line => line.includes('ssid=')), 'nothing is said or sent of the first one\'s network');
    }
  });
}

// Install pressed on the card the page stands on: the next board's own test, glass and Wi-Fi question.
async function installAgain(page, simulator, tested) {
  await page.install('new');
  if (tested) {   // its test is remembered: the panel starts at once and asks for its settings
    Object.assign(simulator, {mode: 'panel', steps: probe(panelDoor({up: true, cfg: 'none', wifi: false}))});
    announce(simulator, 'none');
    await page.clock.advance(500);
  } else await first.passTest(page, simulator);
  await until(page, shown => text(shown, 'fpConfirm') !== '', 40);
  await confirmOnGlass({clock: page.clock, sim: simulator, $: page.$, click: page.click}, undefined, 'wait');
  return asksWifi(page);
}
async function sameCard({check, scenario}) {
  await scenario('Install pressed again on the same card asks for the Wi-Fi again: another board on the cable, or the same one (WEB-57, WEB-115)', async function again() {
    const pressed = async (mac, mutate) => {
      const page = await first.firstBoardDone({mutate}), simulator = new ProbeSim(page.clock, {mode: 'boot-report', mac, chip: 'ESP32-S3', hello: CORNER_HELLO, steps: first.boardSteps()});
      const port = new FakePort(simulator, {info: BRIDGE});
      page.click('cardBack');
      await page.clock.advance(300);
      const left = text(page, 'outcomeSaid');
      pick(page, FIRST);
      await page.unplug();
      Object.assign(page.rom, {mac});
      page.chooser.pick = port;
      page.ports.push(port);
      page.fireSerial('connect', port);
      await page.clock.advance(3000);
      return {asked: await installAgain(page, simulator, mac === FIRST_MAC), left};
    };
    for (const mac of [SECOND_MAC, FIRST_MAC]) check((await pressed(mac)).asked, (mac === FIRST_MAC ? 'the same board, written again after Skip,' : 'another board of the same model') + ' is asked');
    const {left} = await pressed(FIRST_MAC);
    check(left === '', 'and the list does not go on saying what became of the last Wi-Fi: ' + left);
    check(!(await pressed(FIRST_MAC, [["sayOutcome(''); WIFI.reset(); }\n", "sayOutcome(''); }\n"]])).asked, 'mutation: without the reset the same board is not');
  });
}

async function theSameBoard({check, scenario}) {
  await scenario('the same board unplugged and back while its Wi-Fi is asked, or restarting by itself, is asked on (WEB-115)', async function sameBack() {
    for (const restart of [false, true]) {
      const page = await wifiOpen();
      if (restart) { announce(page.sim, 'stored', FIRST); await page.clock.advance(3000); } else await moveCable(page, {cfg: 'stored', id: FIRST});
      check(asksWifi(page), (restart ? 'restarted' : 'plugged back in') + ': the question stands: ' + page.cardSeen().body.slice(0, 160));
      if (!asksWifi(page)) continue;
      page.$('wifiSsid').value = NETWORK;
      page.$('wifiPass').value = PASSWORD;
      page.click('wifiSend');
      await page.clock.advance(200);
      check(page.sim.sent.some(line => line.startsWith('setup ssid=Workshop%20Net pass=') && line.endsWith(' mac=' + FIRST_MAC)), 'and its answer goes to it, addressed');
    }
    const page = await wifiOpen({mutate: [['if (S.wifiAsks) { enter(\'wifi\'); return; }', '']]});
    announce(page.sim, 'stored', FIRST);
    await page.clock.advance(3000);
    check(!asksWifi(page), 'mutation: without it the question is gone and only Back is left: ' + page.cardSeen().actions.map(action => action.text).join('/'));
  });

  await scenario('the same board unplugged between its Wi-Fi line and the answer leaves a card with a way on (WEB-115, WEB-75)', async function betweenLines() {
    const page = await wifiOpen();
    page.$('wifiSsid').value = NETWORK;
    page.$('wifiPass').value = PASSWORD;
    page.sim.steps = () => true;   // the line reached nobody
    page.click('wifiSend');
    await page.clock.advance(500);
    await moveCable(page, {cfg: 'stored', id: FIRST});
    const card = page.cardSeen();
    check(asksWifi(page) && card.actions.some(action => /Save Wi-Fi/.test(action.text)) && card.actions.some(action => /Skip/.test(action.text)), 'the Wi-Fi can be sent again or skipped: ' + card.body.slice(0, 200) + ' | ' + card.actions.map(action => action.text).join('/'));
  });

  await scenario('the board whose glass is open comes back: it goes on, and is not told it is another (WEB-115)', async function glassBack() {
    for (const cfg of ['none', 'stored']) {
      const page = await checkOpen();
      await moveCable(page, {cfg, id: cfg === 'stored' ? FIRST : ''});
      const card = page.cardSeen();
      check(!card.body.includes(WORDS.en.other) && !card.body.includes(WORDS.en.unknown), cfg + ': not called another board: ' + card.body.slice(0, 200));
      check(cfg === 'stored' ? text(page, 'fpConfirm') !== '' : offersSend(page) || setupsOf(page.sim).length > 1, cfg + ': ' + (cfg === 'stored' ? 'its glass is asked again' : 'its settings can be sent again') + ': ' + card.body.slice(0, 200));
    }
    const offered = async mutate => {
      const page = await checkOpen({mutate});
      await moveCable(page, {cfg: 'none'});
      await page.clock.advance(30000);
      return page.cardSeen().actions.filter(action => action.look === 'primary').map(action => action.id).join();
    };
    const only = await offered();
    check(!only.includes(','), 'a board that lost its settings is offered them alone, not beside its Wi-Fi: ' + only);
    check((await offered([["    if (FP.glassAsks() || S.wifiAsks) { FP.forgetVerdict(); WIFI.reset(); }", '']])).includes('wifiSend'), 'mutation: with the old wait running both are asked');
    const page = await checkOpen({mutate: [['    if (S.sameBoard) { S.handoverSent', '    if (false) { S.handoverSent']]});
    await moveCable(page, {cfg: 'stored', id: FIRST});
    check(page.cardSeen().body.includes(WORDS.en.other), 'mutation: a page that takes every board for another is caught');
  });

  await scenario('a glass that reverts or tries another touch setting restarts the panel, and native USB leaving then is no unplugging (WEB-115)', async function ordered() {
    const loaderOpened = async (open, act, mutate) => {
      const page = await open({port: {info: NATIVE}, mutate}), opened = () => page.writes.calls.filter(call => call === 'main').length;
      await page.clock.advance(20000);
      const before = opened();
      await act(page);
      await page.clock.advance(100);
      await moveCable(page, {cfg: 'stored', id: FIRST, info: NATIVE});
      return opened() - before;
    };
    const derived = page => page.sim.say({t: 'confirm', state: 'derived', input: 'touch', touch: 'swap'});
    const joined = async page => {
      page.$('wifiSsid').value = NETWORK;
      page.click('wifiSend');
      await page.clock.advance(100);
      page.sim.say({t: 'setup', stored: true, wifi: NETWORK, note: 'saved'});
    };
    check(await loaderOpened(checkOpen, derived) === 0, 'the loader is not opened: it would end the trial the panel restarts into');
    check(await loaderOpened(checkOpen, derived, [["if (['derived', 'reverted'].includes(msg.state)) restarting();", '']]) > 0, 'mutation: a page that does not expect that restart is caught');
    const reverted = page => page.sim.say({t: 'confirm', state: 'reverted', input: 'touch', reason: 'timeout'});
    check(await loaderOpened(checkOpen, reverted) === 0 && await loaderOpened(checkOpen, reverted, [["['derived', 'reverted'].includes(msg.state)", "['derived'].includes(msg.state)"]]) > 0, 'nor after the one a failed check orders, and a page that forgets it is caught');
    check(await loaderOpened(wifiOpen, joined) === 0, 'nor after the restart that joins the Wi-Fi');
    check(await loaderOpened(wifiOpen, joined, [['if (m.stored === true) restarting();', '']]) > 0, 'mutation: nor is that one missed');
  });
}

module.exports = async function swapScenarios(harness) {
  const {check, scenario} = harness;
  await anotherBoard(harness);
  await afterTheCheck(harness);
  await alreadySetUp(harness);
  await storedSettingsUsed(harness);
  await theSameBoard(harness);
  await sameCard(harness);

  await scenario('the browser\'s list names a board only once it stored its settings (WEB-115)', async function listed() {
    const page = await detectPage({probe: {mode: 'boot-report', hello: CORNER_HELLO, mac: FIRST_MAC, steps: first.boardSteps()}, builds: BUILDS, service: service(), rom: {flashId: 0x1840ef, mac: FIRST_MAC}});
    let early = 0;
    const answer = page.sim.steps;
    page.sim.steps = (line, simulator) => { if (line.startsWith('setup ')) { early += recorded(page).length; } return answer(line, simulator); };
    pick(page, FIRST);
    await page.install('new');
    await first.passTest(page);
    await until(page, shown => text(shown, 'fpConfirm') !== '', 40);
    check(early === 0 && recorded(page).length === 1, 'nothing is listed as the line goes out, one board after its answer: ' + early + ' ' + recorded(page).join());
  });

  await scenario('native USB leaving at the reset that ends a good write is not called an interrupted write; leaving during the write is (WEB-109)', async function atReset() {
    const said = async (after, mutate, {info = NATIVE, again} = {}) => {
      const heard = new Set();
      let cut = !again;
      const page = await detectPage({mutate, port: {info}, probe: {mode: 'silent', mac: FIRST_MAC}, builds: BUILDS, service: service(), rom: {flashId: 0x1840ef, mac: FIRST_MAC, resetMs: 400,
        script: files => files.map((file, index) => ({wait: 200, index, written: file.data.length, total: file.data.length,
          look: () => { if (index === (again ? 0 : files.length - 1) && cut) page.clock.setTimeout(() => page.fireSerial('disconnect', page.ports[0]), after); }}))}});
      pick(page, FIRST);
      page.$('installGo').click();
      for (let spent = 0; spent < 1200; spent++) { await page.clock.advance(10); heard.add(page.$('progress').querySelector('.msg').textContent); }
      if (again) {   // the write ended whole; the next one loses its cable
        cut = true;
        heard.clear();
        page.click('cardBack');
        await page.clock.advance(300);
        pick(page, FIRST);
        page.$('installGo').click();
        for (let spent = 0; spent < 1200; spent++) { await page.clock.advance(10); heard.add(page.$('progress').querySelector('.msg').textContent); }
      }
      return [...heard].filter(line => /partly written/.test(line)).join();
    };
    check(await said(350) === '', 'at the reset nothing is called interrupted');
    check(await said(350, [], {info: BRIDGE}) !== '', 'a separate USB chip stays through a reset: when it leaves, the cable was pulled');
    check(await said(1, [], {again: true}) !== '', 'a cable pulled during the next write is said');
    check(await said(1, [['    S.resetSent = false;\n', '']], {again: true}) === '', 'mutation: a reset remembered from the write before hides it');
    check(await said(350, [['        if (S.resetSent && isEspressif(signature)) return;', '']]) !== '', 'mutation: without the check the sentence is back');
  });
};

if (require.main === module) {
  let fails = 0;
  const check = (ok, what) => { if (!ok) fails++; console.log((ok ? '  ok    ' : '  FAIL  ') + what); };
  const scenario = async (name, run) => { console.log(name); try { await run(); } catch (error) { fails++; console.log('  THREW ' + (error && error.stack || error)); } };
  module.exports({check, scenario}).then(() => { console.log(fails ? fails + ' failed' : 'all passed'); process.exit(fails ? 1 : 0); });
}
