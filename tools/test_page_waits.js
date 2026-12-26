// @req WEB-75
// @req WEB-74
// Every wait of the flashing page on a machine ends at a named deadline with a card that says what did not answer, a working retry and Stop:
// a service that never answers, answers after 150 s or stalls its body, a manifest or part that never arrives, a serial port that stops taking
// bytes, a panel that never reports its verdict; and a reload in the middle of a run says what was running (tools/test_page.js runs this).

'use strict';
const {fpSession, loadSettled, detectPage, probeSteps} = require('./pageharness');   // namecheck: ok the harness's own exports
const {BOARD, STRONG, SCAN} = require('./test_page_fp');

const FIRST = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const FLASHER = {chip: 'ESP32-S3', flashId: 0x1740ef, manualGate: true};
const LISTED = 'esp32-4848s040c';
const text = html => html.replace(new RegExp('<[^>]*>', 'g'), ' ').replace(new RegExp('\\s+', 'g'), ' ').trim();
const pathOf = url => url.slice(url.indexOf('/', 8));
const LANGUAGES = [['en-US', 'did not answer', 'no answer within 20 s', 'Stop'], ['de-DE', 'nicht geantwortet', 'keine Antwort innerhalb von 20 s', 'Abbrechen']];
const pick = page => page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === LISTED).click();

// The board service, except for the requests `match` names: they never answer (`delay` null), answer after `delay` ms of the page's clock, or answer with a body that stalls.
function flaky(match, delay, stallBody = false) {
  const real = fpSession.service(), held = {on: true, clock: null, asked: 0};
  held.svc = (url, init) => {
    if (!held.on || !match(init.method, pathOf(url))) return real(url, init);
    held.asked++;
    if (stallBody) return real(url, init).then(reply => Object.assign({}, reply, {stallBody: true}));
    return delay === null ? new Promise(() => {}) : new Promise(resolve => held.clock.setTimeout(() => resolve(real(url, init)), delay));
  };
  return held;
}
const SESSION = (method, path) => method === 'POST' && path === '/v1/identify';
const CANDIDATES = (method, path) => method === 'POST' && path.endsWith('/candidates');

function stuck(held, language) {
  return fpSession({fp: BOARD, identify: true, agree: false, wait: 1, steps: probeSteps(), svc: held.svc, before: async loaded => { held.clock = loaded.clock; }, page: {lang: language}});
}
const downCard = page => page.step().includes('id="fpLoopDown"') && page.step().includes('id="fpAgain"');
const working = page => page.$('progress').dataset.step === 'next';

module.exports = async function waitScenarios(harness) {
  await serviceScenarios(harness);
  await fileScenarios(harness);
  await serialScenarios(harness);
  await confirmScenarios(harness);
  await reloadScenarios(harness);
};

async function serviceScenarios({check, scenario}) {
  await scenario('a board service that never answers ends on a card that names it, with Try again and Stop, in both languages (WEB-75)', async function neverAnswers() {
    for (const [language, said, why, stop] of LANGUAGES) {
      for (const [name, match] of [['the session', SESSION], ['the next step', CANDIDATES]]) {
        const held = flaky(match, null), page = await stuck(held, language);
        await page.clock.advance(30000);
        const card = text(page.step());
        check(downCard(page), language + ' ' + name + ': the card with Try again stands: ' + card.slice(0, 120));
        check(card.includes(said) && card.includes(why), language + ' ' + name + ': it says what did not answer and for how long: ' + card.slice(0, 160));
        check(page.$('cardBack').textContent.includes(stop) && !working(page), language + ' ' + name + ': Stop is there and the page is not working: ' + page.$('cardBack').textContent + ' | ' + page.progress());
        held.on = false;
        page.click('fpAgain');
        await page.clock.advance(3000);
        check(!downCard(page), language + ' ' + name + ': Try again goes on once the service answers: ' + text(page.step()).slice(0, 100));
      }
    }
  });

  await scenario('a service that answers after 150 s is not waited for, and its late answer changes nothing (WEB-75)', async function lateAnswer() {
    const held = flaky(CANDIDATES, 150000), page = await stuck(held, 'en-US');
    await page.clock.advance(30000);
    check(downCard(page), 'at 30 s the card says the service did not answer: ' + text(page.step()).slice(0, 100));
    const before = page.step();
    await page.clock.advance(130000);
    check(downCard(page) && page.step() === before && page.clock.errors.length === 0, 'the late answer at 150 s leaves the card as it was: ' + text(page.step()).slice(0, 100));
  });

  await scenario('a service that answers its headers and stalls the body is a dropped request: the same card (WEB-75)', async function stalledBody() {
    const held = flaky(CANDIDATES, null, true), page = await stuck(held, 'en-US');
    await page.clock.advance(30000);
    check(downCard(page) && text(page.step()).includes('no answer within 20 s'), 'the card names the silence: ' + text(page.step()).slice(0, 140));
  });
}

async function fileScenarios({check, scenario}) {
  await scenario('a manifest that never arrives ends the write preparation on a card with Try again, and the busy lock is released (WEB-75)', async function manifestHung() {
    const page = await loadSettled({probe: {mode: 'silent'}, builds: FIRST, rom: FLASHER, hungFiles: ['first-manifest.json', 'probe-manifest.json', 'install-' + LISTED + '.json']});
    pick(page);
    await page.clock.advance(200);
    page.click('installGo');
    await page.clock.advance(40000);
    const banner = text(page.$('banner').innerHTML);
    check(/did not answer within 30 seconds/.test(banner) && page.$('writeAgain'), 'the banner names the file list and offers Try again: ' + banner.slice(0, 140));
    check(page.$('progress').dataset.state !== 'working' && page.writes.length === 0 && !page.$('installGo').disabled, 'nothing is written and the controls are free: ' + page.$('progress').dataset.state);
  });

  await scenario('a firmware part that never arrives ends on a card saying the download got no answer, with Try again (WEB-75)', async function partHung() {
    const page = await loadSettled({probe: {mode: 'silent'}, builds: FIRST, rom: FLASHER, partReply: () => new Promise(() => {})});
    pick(page);
    await page.clock.advance(200);
    await page.install('new', {chip: 'ESP32-S3'});
    await page.clock.advance(5000);
    page.$('flashUse').click();
    await page.clock.advance(600000);
    const banner = text(page.$('banner').innerHTML);
    check(/could not be downloaded \(no answer within 120 s\)/.test(banner) && page.$('writeAgain') && page.writes.length === 0, 'the download failure names the silence: ' + banner.slice(0, 160));
  });
}

async function serialScenarios({check, scenario}) {
  await scenario('a serial port that stops taking bytes is said, looked for again, and its hung write holds no later line (WEB-75)', async function writeStalls() {
    const page = await fpSession({fp: BOARD, identify: false, wait: 1, before: async loaded => { loaded.port.stallWrites = 1; }});
    await page.clock.advance(60000);
    check(/did not take what the page sent within 5 s/.test(page.consoleLines.join('\n') + page.screen()), 'the page says the board did not take the line');
    check(page.sim.sent.length > 0, 'a later line reached the board after the port was taken again: ' + page.sim.sent.length);
  });
}

// The panel restarted into its glass confirm: `seconds` is its own deadline, 0 with `paper` an e-paper one.
async function confirming(seconds, paper, lang = 'en') {
  const page = await fpSession({fp: BOARD, identify: true, page: {lang, builds: [{name: 'panel-esp32s3'}, 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin']}});
  page.click('fpUse');
  await page.clock.advance(10);
  page.sim.mode = 'panel';
  await page.install('new');
  page.sim.say({t: 'panel', mac: page.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: LISTED, wifi: false});
  await page.clock.advance(200);
  page.sim.say({t: 'confirm', state: 'asking', input: 'touch', seconds, paper, target_px: 74});
  return page;
}
async function confirmScenarios({check, scenario}) {
  await scenario('a panel that never reports its check leaves Ask again and Stop; Stop ends the wait, a late verdict takes it away (WEB-75)', async function silentCheckStop() {
    for (const [language, stop, back] of [['en', '‹ Stop', '‹ Back'], ['de', '‹ Abbrechen', '‹ Zurück']]) {
      const page = await confirming(30, false, language);
      const before = page.$('cardBack').textContent;
      await page.clock.advance(46000);
      check(before === back && page.shows('fpConfirmAsk') && page.$('cardBack').textContent === stop, language + ': first ' + before + ', then ' + page.$('cardBack').textContent);
      const sent = page.sim.sent.length;
      page.click('cardBack');
      await page.clock.advance(60000);
      check(page.$('cards').dataset.card === 'select' && !page.sim.sent.slice(sent).some(line => /^(setup|screen|boot)/.test(line)), language + ': Stop leads to the list and asks the board nothing more: ' + page.$('cards').dataset.card + ' ' + page.sim.sent.slice(sent).join('|'));
    }
    const late = await confirming(30, false);
    await late.clock.advance(46000);
    late.sim.say({t: 'confirm', state: 'kept', input: 'touch'});
    await late.clock.advance(200);
    check(late.$('cardBack').textContent === '‹ Back', 'a verdict that comes late ends the wait: ' + late.$('cardBack').textContent);
  });
  await scenario('a panel that never reports its verdict stops the countdown and is asked again; an e-paper wait has no timer (WEB-75, WEB-74)', async function verdictSilent() {
    const page = await confirming(30, false);
    await page.clock.advance(30000);
    check(!page.$('fpConfirm').innerHTML.includes('fpConfirmAsk'), 'inside the panel’s own 30 s the page only counts');
    await page.clock.advance(16000);
    check(page.$('fpConfirm').innerHTML.includes('id="fpConfirmAsk"') && text(page.$('fpConfirm').innerHTML).includes('has not said how its check ended'), 'past it the page says the panel has not reported: ' + text(page.$('fpConfirm').innerHTML).slice(0, 100));
    const asked = page.sim.sent.filter(line => line === 'screen').length;
    page.click('fpConfirmAsk');
    await page.clock.advance(100);
    check(page.sim.sent.filter(line => line === 'screen').length === asked + 1, 'Ask again sends one screen line');
    await page.clock.advance(20000);
    check(page.$('fpConfirm').innerHTML.includes('id="fpConfirmAsk"'), 'and a second silence is said again');
    const paper = await confirming(0, true);
    await paper.clock.advance(600000);
    check(!paper.$('fpConfirm').innerHTML.includes('fpConfirmAsk'), 'an e-paper confirm has no timer on the person: ten minutes on, nothing was decided');
  });
}

async function reloadScenarios({check, scenario}) {
  await scenario('a reload in the middle of a detection says what was running and offers to resume or start over (WEB-75)', async function reloadDetecting() {
    for (const [language, head, resume, over] of [['en-US', 'The page was reloaded during a step', 'Open detection again', 'Start over'], ['de-DE', 'Die Seite wurde mitten in einem Schritt neu geladen', 'Erkennung wieder öffnen', 'Von vorn beginnen']]) {
      const page = await stuck(flaky(CANDIDATES, null), language);
      await page.clock.advance(1000);
      const again = await detectPage({session: page.session, lang: language});
      const banner = text(again.$('banner').innerHTML);
      check(banner.includes(head), language + ': the page says what was running: ' + banner.slice(0, 160));
      check(again.$('banner').innerHTML.includes('id="resumeGo"') && again.$('banner').innerHTML.includes('id="resumeOver"') && banner.includes(resume) && banner.includes(over), language + ': Resume and Start over are offered: ' + banner.slice(0, 160));
      again.click('resumeGo');
      await again.clock.advance(100);
      check(again.$('cards').dataset.card === 'detect', language + ': Resume opens the detection card: ' + again.$('cards').dataset.card);
      check([...page.session.entries()].every(([key, value]) => key !== 'df.flow' || /^[a-z]+$/.test(value)), language + ': the entry this adds is one step name');
    }
  });

  await scenario('a reload at a question says which card was running (WEB-75)', async function reloadAsking() {
    const ask = {kind: 'ask', id: 'ask.diagonal', question_key: 'step.ask.diagonal', options: ['lt2', '2to3', '3to4', '4to5', '5to6', '6to8', 'gt8'], answer: 'diagonal'};
    const page = await fpSession({fp: BOARD, identify: true, agree: false, steps: probeSteps(), svc: fpSession.service({candidates: [STRONG, STRONG, STRONG], steps: [ask, SCAN]})});
    check(page.step().includes('data-ask="ask.diagonal"'), 'the question is on screen');
    const again = await detectPage({session: page.session});
    check(text(again.$('banner').innerHTML).includes('\u201cA question about your board\u201d was running') && again.$('banner').innerHTML.includes('id="resumeGo"'), 'the banner names the question card: ' + text(again.$('banner').innerHTML).slice(0, 140));
  });

  await scenario('a reload during a write offers Start over only; a finished run, a second reload and a fresh tab say nothing (WEB-75)', async function reloadWriting() {
    const writing = await loadSettled({probe: {mode: 'silent'}, builds: FIRST, rom: FLASHER, hungFiles: ['install-' + LISTED + '.json']});
    pick(writing);
    await writing.clock.advance(200);
    writing.click('installGo');
    await writing.clock.advance(2000);
    const again = await detectPage({session: writing.session});
    const banner = text(again.$('banner').innerHTML);
    check(banner.includes('The page was reloaded during a step') && again.$('banner').innerHTML.includes('id="resumeOver"') && !again.$('banner').innerHTML.includes('id="resumeGo"') && banner.includes('press Install again'), 'a write: Start over only, and what to press: ' + banner.slice(0, 160));
    again.click('resumeOver');
    await again.clock.advance(100);
    check(again.$('banner').hidden || again.$('banner').innerHTML === '', 'Start over returns to the board list');
    const quiet = await detectPage({session: again.session});
    check(quiet.$('banner').hidden || quiet.$('banner').innerHTML === '', 'a second reload says nothing: the entry is read once');
    const done = await fpSession({identify: true, fp: BOARD});
    check(done.session.get('df.flow') !== undefined, 'a run in progress is marked: ' + [...done.session.entries()].join(' '));
    done.click('cardBack');
    await done.clock.advance(500);
    check(!done.session.has('df.flow'), 'the finished run clears it: ' + [...done.session.entries()].join(' '));
    const idle = await detectPage({});
    check(idle.$('banner').hidden || idle.$('banner').innerHTML === '', 'a fresh tab says nothing');
  });
}
