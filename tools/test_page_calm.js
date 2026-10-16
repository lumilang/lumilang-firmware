// @req WEB-33
// @req WEB-35
// @req WEB-39
// @req WEB-44
// A calmer flashing page: the board search counts nothing, the list is short and a "More boards" disclosure holds the rest, "Detect my board"
// is a large primary button, a chosen board's firmware downloads unseen while "Use this board" is already asked, and the page says it is
// working only when the service takes longer than 400 ms to name the next step (tools/test_page.js runs this).

'use strict';
const {loadSettled, fpSession, generatePage, probeSteps} = require('./pageharness');   // namecheck: ok the harness's own exports
const {BOARD} = require('./test_page_fp');

const FIRST = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const LISTED = 'esp32-4848s040c';
const FLASHER = {chip: 'ESP32-S3', flashId: 0x1740ef, manualGate: true};
const COUNT = new RegExp('\\b\\d+\\s*(boards?|verified|experimental)\\b|\\(\\d+\\)|\\b\\d+ (of|von) \\d+\\b|showing|zeige', 'i');
const text = html => html.replace(new RegExp('<[^>]*>', 'g'), ' ').replace(new RegExp('\\s+', 'g'), ' ').trim();
const idsOf = html => [...html.matchAll(new RegExp('data-pick="([^"]+)"', 'g'))].map(found => found[1]);
const MORE = '<details id="pickMoreBox"';
const inline = page => { const html = page.$('boardList').innerHTML, at = html.indexOf(MORE); return at < 0 ? html : html.slice(0, at); };

// Every place the board search could say how many boards there are.
const countTexts = page => [text(page.$('boardList').innerHTML), page.$('chipFilter').innerHTML, page.$('pickUnsupportedCount').textContent, text(page.$('pickNote').innerHTML),
  page.$('pickCount') ? page.$('pickCount').textContent : ''].filter(line => COUNT.test(line));
const typed = (page, value) => { page.$('pickFilter').value = value; page.$('pickFilter').fire('input'); };
async function searchCounts(mutate) {
  const page = await loadSettled({probe: {mode: 'silent'}, mutate}), found = [];
  const step = label => { for (const line of countTexts(page)) found.push(label + ': ' + line.slice(0, 80)); };
  step('first display');
  typed(page, 'esp32'); step('search');
  typed(page, '480x480 s3'); step('narrower search');
  typed(page, ''); page.$('chipFilter').value = 'ESP32-S3'; page.$('chipFilter').onchange(); step('chip');
  page.$('chipFilter').value = ''; page.click('roundChip'); step('round'); page.click('roundChip');
  typed(page, 'no-such-board-anywhere'); step('empty result');
  return {found, empty: page.$('boardList').innerHTML};
}
const listShape = async (mutate, language) => {
  const page = await loadSettled({probe: {mode: 'silent'}, mutate, lang: language}), all = idsOf(page.$('boardList').innerHTML), shown = idsOf(inline(page)), problems = [];
  if (shown.length > 6) problems.push(shown.length + ' boards before More');
  if (all.length <= shown.length || !page.$('boardList').innerHTML.includes(MORE)) problems.push('no More disclosure over ' + all.length + ' boards');
  return {page, all, shown, problems};
};

async function listScenarios({check, scenario}) {
  const html = generatePage();

  await scenario('the board search shows no count on the first display or after any filter step, and an empty result still says so (WEB-33)', async function noCount() {
    check(!html.includes('id="pickCount"'), 'the built page has no count element');
    const {found, empty} = await searchCounts();
    check(found.length === 0, 'no count text anywhere: ' + found);
    check(/No board matches/.test(empty) && /id="detectEmpty"/.test(empty), 'the empty result is kept: ' + empty);
    const german = await loadSettled({probe: {mode: 'silent'}, lang: 'de'});
    typed(german, 'no-such-board-anywhere');
    check(/Kein Board passt zu „no-such-board-anywhere“\./.test(text(german.$('boardList').innerHTML)) && /Mein Board erkennen/.test(german.$('boardList').innerHTML), 'and in German: ' + german.$('boardList').innerHTML);
    const mutant = await searchCounts([["$('pickUnsupportedCount').textContent = FP.say('list.unsupported');", "$('pickUnsupportedCount').textContent = FP.say('list.unsupported') + ' (' + no.length + ')';"]]);
    check(mutant.found.length > 0, 'mutation: a count on the unsupported disclosure is caught: ' + mutant.found.length);
  });

  await scenario('"Detect my board" is a primary button of touch size, the same on a phone, in both languages (WEB-35)', async function detectButton() {
    const css = html.match(new RegExp('<style>[^]*?</style>', 'g')).join('');
    const rule = (css.match(new RegExp('\\.btn\\.detect\\{[^}]*\\}')) || [''])[0];
    check(/min-height:(\d+)px/.test(rule) && Number(/min-height:(\d+)px/.exec(rule)[1]) >= 44 && /width:100%/.test(rule) && Number(/font-size:([\d.]+)rem/.exec(rule)[1]) > 1, 'a rule makes it at least 44 px high and wide: ' + rule);
    const phone = css.split('@media').slice(1).map(block => block.slice(0, block.indexOf('}}') + 1)).filter(block => /\.btn\.detect/.test(block));
    check(phone.length === 0, 'and no phone rule shrinks it: ' + phone);
    check(/<button class="btn detect" id="detectOpen">/.test(html) && !/class="[^"]*(ghost|link|mini)[^"]*" id="detectOpen"/.test(html), 'it carries the primary class');
    for (const [language, label] of [['en', 'Detect my board'], ['de', 'Mein Board erkennen']]) {
      const page = await loadSettled({probe: {mode: 'silent'}, lang: language});
      check(page.$('detectOpen').textContent === label, language + ': ' + page.$('detectOpen').textContent);
      page.click('detectOpen');
      check(page.$('detectPanel').hidden === false, language + ': one press opens the detect panel');
    }
  });

  await scenario('the board list is short: six boards, a detected or verified one first, the rest behind one More disclosure (WEB-33)', async function compact() {
    const {page, all, problems} = await listShape();
    check(problems.length === 0, 'at most six, then More: ' + problems);
    check(/<summary>More boards<\/summary>/.test(page.$('boardList').innerHTML) && all.length > 6, 'the disclosure is named More boards and holds the rest: ' + all.length);
    const flags = page.$('boardList').innerHTML.split('<button class="bpick"').slice(1).map(button => button.includes('>unverified<'));
    check(flags.includes(false) && flags.includes(true) && flags.join().indexOf('true') > flags.join().lastIndexOf('false'), 'verified boards come before unverified ones: ' + flags);
    check(all.length === new Set(all).size, 'no board twice');
    typed(page, '480x480 s3');
    check(!page.$('boardList').innerHTML.includes(MORE) && idsOf(page.$('boardList').innerHTML).includes(LISTED), 'a search that leaves six or fewer needs no disclosure');
    const german = await listShape(undefined, 'de');
    check(/<summary>Weitere Boards<\/summary>/.test(german.page.$('boardList').innerHTML), 'in German: Weitere Boards');
    const mutant = await listShape([['LIST_SHOWN = 6', 'LIST_SHOWN = 600']]);
    check(mutant.problems.length > 0, 'mutation: a list that shows every board is caught: ' + mutant.problems);
  });

  await scenario('a chosen board downloads unseen, Use this board is asked before the download ends, the install waits and a failure waits for the install (WEB-39)', async function prefetch() {
    const held = {};
    held.promise = new Promise(resolve => { held.release = () => resolve(null); });
    let failing = false;
    const page = await loadSettled({probe: {mode: 'silent'}, builds: FIRST, rom: FLASHER, partReply: () => (failing ? {status: 503} : held.promise)});
    page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === LISTED).click();
    await page.clock.advance(200);
    check(page.parts.length > 0, 'the parts start downloading when the board is chosen: ' + page.parts.length);
    check(!/download/i.test(page.$('progStatus').textContent + page.$('progress').querySelector('.msg').textContent) && page.$('progress').dataset.state !== 'working', 'with no progress of their own');
    await page.install('new', {chip: 'ESP32-S3'});
    await page.clock.advance(5000);
    check(page.$('banner').innerHTML.includes('id="flashUse"') && page.writes.length === 0, 'Use this board is asked while the download still runs: ' + text(page.$('banner').innerHTML).slice(0, 80));
    page.$('flashUse').click();
    await page.clock.advance(5000);
    const waiting = page.$('progStatus').textContent + ' | ' + page.$('progress').querySelector('.msg').textContent;
    check(page.writes.length === 0 && /Preparing the write/.test(waiting) && !/download/i.test(waiting), 'the install waits, with no download line: ' + waiting);
    held.release();
    await page.clock.advance(10000);
    check(page.writes.length > 0 && page.parts.length === new Set(page.parts).size, 'and writes once the parts are in, each fetched once: ' + page.writes.length + ' ' + page.parts.length);

    const late = await loadSettled({probe: {mode: 'silent'}, builds: FIRST, rom: FLASHER, partReply: () => (failing ? {status: 503} : null)});
    failing = true;
    late.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === LISTED).click();
    await late.clock.advance(30000);
    check(late.$('banner').innerHTML === '' || late.$('banner').hidden, 'a failed download says nothing while the board is only chosen: ' + late.$('banner').innerHTML.slice(0, 80));
    await late.install('new', {chip: 'ESP32-S3'});
    await late.clock.advance(5000);
    late.$('flashUse').click();
    await late.clock.advance(10000);
    check(/could not be downloaded \(HTTP 503\)/.test(text(late.$('banner').innerHTML)) && late.$('writeAgain') && late.writes.length === 0, 'it is told at the install, with Try again: ' + text(late.$('banner').innerHTML).slice(0, 120));
    failing = false;
    late.$('writeAgain').click();
    await late.clock.advance(20000);
    check(late.writes.length > 0, 'and Try again installs: ' + late.writes.length);
  });
}

// ---------------------------------------------------------------- the working indicator

// The service answers /candidates only when told to; `sampled` records the page at 300 and 450 ms after the request, and again at 5 s.
async function pendingStep(language) {
  const seen = {};
  const base = fpSession.service({steps: []});
  let page = null, release = null;
  const gate = new Promise(resolve => { release = resolve; });
  const service = async (url, init) => {
    if (url.endsWith('/candidates') && !seen.at) {
      seen.at = page.clock.now;
      const sample = () => ({state: page.$('progress').dataset.state, step: page.$('progress').dataset.step, sentence: page.$('progStatus').textContent});
      page.clock.setTimeout(() => { seen.early = sample(); }, 300);
      page.clock.setTimeout(() => { seen.late = sample(); }, 450);
      page.clock.setTimeout(() => { seen.long = sample(); }, 5000);
      await gate;
    }
    return base(url, init);
  };
  page = await fpSession({fp: BOARD, identify: true, agree: false, steps: probeSteps(), svc: service, wait: 1, before: loaded => { page = loaded; }, page: {lang: language}});
  for (let spent = 0; !seen.at && spent < 30000; spent += 250) await page.clock.advance(250);
  await page.clock.advance(6000);
  Object.assign(seen, {page, release});
  return seen;
}

async function workingScenarios({check, scenario}) {
  for (const [language, sentence] of [['en', 'Working out the next step'], ['de', 'Der nächste Schritt wird ermittelt']]) {
    await scenario('while the service works out the next step the page is working, from 400 ms on and not before, in ' + language + ' (WEB-44)', async function working() {
      const seen = await pendingStep(language);
      check(seen.at > 0 && seen.early && seen.late && seen.long, 'the next-step request was pending and sampled: ' + JSON.stringify([seen.at, seen.early, seen.late, seen.long]));
      check(seen.early.step === undefined && seen.early.sentence !== sentence, 'at 300 ms nothing is drawn: ' + JSON.stringify(seen.early));
      check(seen.late.state === 'working' && seen.late.step === 'next' && seen.late.sentence === sentence, 'at 450 ms the working state says so in the page’s own words: ' + JSON.stringify(seen.late));
      check(seen.long.step === 'next' && seen.long.sentence === sentence, 'and keeps saying it: ' + JSON.stringify(seen.long));
      seen.release();
      await seen.page.clock.advance(3000);
      check(seen.page.$('progress').dataset.step === undefined && seen.page.$('progStatus').textContent !== sentence, 'it ends with the answer: ' + seen.page.$('progStatus').textContent);
    });
  }

  await scenario('a quick answer never flickers: no working sentence, and a mutated delay of zero would show it (WEB-44)', async function quick() {
    const states = [], asked = [];
    const base = fpSession.service({});
    let page = null;
    const service = async (url, init) => {
      if (url.endsWith('/candidates')) { asked.push(url); await new Promise(resolve => page.clock.setTimeout(resolve, 200)); }
      return base(url, init);
    };
    const watch = loaded => { page = loaded; loaded.clock.setInterval(() => states.push(loaded.$('progStatus').textContent), 20); };
    await fpSession({fp: BOARD, identify: true, agree: false, steps: probeSteps(), svc: service, wait: 16000, before: watch});
    check(asked.length > 0 && !states.includes('Working out the next step'), 'a 200 ms answer draws nothing: ' + asked.length + ' ' + [...new Set(states)]);
    const mutated = [];
    const fast = async (url, init) => {
      if (url.endsWith('/candidates')) await new Promise(resolve => mutatedPage.clock.setTimeout(resolve, 200));
      return base(url, init);
    };
    let mutatedPage = null;
    await fpSession({fp: BOARD, identify: true, agree: false, steps: probeSteps(), svc: fast, wait: 16000, before: loaded => { mutatedPage = loaded; loaded.clock.setInterval(() => mutated.push(loaded.$('progStatus').textContent), 20); },
      page: {mutate: [['STEP_SHOW_MS = 400', 'STEP_SHOW_MS = 0']]}});
    check(mutated.includes('Working out the next step'), 'mutation: without the delay the same answer flickers: ' + [...new Set(mutated)]);
  });

  await scenario('a card that asks the owner wins over working: the waiting state, no step marker, no animation (WEB-44)', async function owner() {
    const seen = await pendingStep('en');
    seen.page.port.unplug();
    seen.page.fireSerial('disconnect', seen.page.port);
    await seen.page.clock.advance(65000);
    const progress = seen.page.$('progress');
    check(seen.page.$('banner').innerHTML.includes('<button') && progress.dataset.state === 'waiting' && progress.dataset.step === undefined && seen.page.$('progStatus').textContent === 'Waiting for your answer',
          'waiting for the owner while the request is still pending: ' + progress.dataset.state + ' ' + progress.dataset.step + ' ' + seen.page.$('progStatus').textContent);
    seen.release();
  });
}

module.exports = async function calmScenarios(run) {
  await listScenarios(run);
  await workingScenarios(run);
};
