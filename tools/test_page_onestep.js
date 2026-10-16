// @req WEB-35
// @req WEB-34
// One next step at a time on the detect panel: exactly one primary button in every state the panel can be in, weak proposals worded as such, and no service text on a card, in both languages.

'use strict';
const {detectPage, fpSession, probeSteps, generatePage} = require('./pageharness');   // namecheck: ok the harness's own export
const {BOARD, WEAK, STRONG, SCAN, SIGNED, consentPage, plain, inBox} = require('./test_page_fp');

const BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const LIBRARY_TEXT = 'library sample 2026-09-18a-inv';
const SERVICE_WORDS = new RegExp("shortlist|rank \\d|pin inventory|I2C evidence|2026-09-18a-inv|same_model|library sample|Was der Dienst|wrote the probe alone|no panel image is laid out");
const strong = Object.assign({}, STRONG, {weak: false, why: LIBRARY_TEXT});
const weak = Object.assign({}, WEAK, {weak: true, why: LIBRARY_TEXT});
const stepFor = candidate => SIGNED(candidate.board, '2,1');

// The buttons that look primary on the panel (a `btn` that is not `ghost`), over the card that asks and the panel's own two blocks.
const BUTTON = new RegExp('<button class="btn( [^"]*)?"[^>]*>', 'g');
const primaries = page => ([page.$('banner').innerHTML, page.$('fpChoice').innerHTML, page.$('fpBox').innerHTML].join('')
  .match(BUTTON) || []).filter(tag => !/ghost|disabled/.test(tag)).length;
const visibleText = page => [page.$('banner').innerHTML, page.$('fpChoice').innerHTML, page.$('fpBox').innerHTML].join(' ').replace(new RegExp('<[^>]*>', 'g'), ' ');
const startShown = page => page.$('fpChoice').innerHTML.includes('id="fpIdentify"');
const bootedProbe = page => page.clock.advance(2000);   // the probe has been up for a while: its board line is the one it replays on sync
const FLASHER = {chip: 'ESP32-S3', flashId: 0x1740ef, manualGate: true};
const stateOf = page => page.$('progress').dataset.state;
const asking = (candidate, options = {}) => consentPage(Object.assign({svc: fpSession.service({candidates: [candidate], steps: [SCAN, stepFor(candidate)]})}, options));

module.exports = async function oneStepScenarios({check, scenario}) {
  await scenario('one primary button at a time: idle has Start, a running probe has none, an open card has its own', async function oneButtonPerState() {
    const idle = await detectPage({probe: {mode: 'boot-report', fp: BOARD}});
    await idle.clock.advance(60);
    check(primaries(idle) === 1 && startShown(idle), 'idle: Start detection only');
    const running = await detectPage({probe: {mode: 'boot-report', runsAtBoot: true, fp: BOARD}, env: {debug: true}});
    await running.attach();
    await running.clock.advance(3000);
    check(primaries(running) === 0 && !startShown(running), 'a running probe: no button');
    const open = await asking(strong);
    check(primaries(open) === 1 && !startShown(open) && open.$('fpBox').innerHTML.includes('<button class="btn" id="fpTry"') && open.document.activeElement === open.$('fpTry'),
          'an open card: the step button is the one, focused, and Start is gone: ' + plain(open).join(' | '));
    check(open.$('fpBox').innerHTML.includes('<button class="btn ghost" id="fpNotThis"'), 'Not this board is the secondary one');
    open.click('fpNotThis');
    await open.clock.advance(100);
    check(primaries(open) <= 1, 'the card after it (here: no board, so Start is back) keeps the rule: ' + primaries(open));
  });

  await scenario('a weak proposal says possibly and only the pin readings, and Not this board is its focused primary', async function weakCard() {
    for (const [language, head, why, no] of [['en-US', 'Possibly: NM-EPD-420', 'Only the pin readings point to this board.', 'Not this board'],
                                          ['de-DE', 'Möglicherweise: NM-EPD-420', 'Nur die Pin-Zustände sprechen für dieses Board.', 'Nicht dieses Board']]) {
      const page = await asking(weak, {page: {lang: language}});
      const text = plain(page).join(' | ');
      check(text.includes(head) && text.includes(why) && !text.includes('This looks like') && !text.includes('Das sieht aus wie'), language + ': ' + text);
      check(primaries(page) === 1 && page.$('fpBox').innerHTML.includes('<button class="btn" id="fpNotThis">' + no) && page.document.activeElement === page.$('fpNotThis'), language + ': Not this board is the primary');
      const confident = await asking(strong, {page: {lang: language}});
      check(!plain(confident).join(' ').includes(head.split(':')[0]) && !inBoxText(confident, why), language + ': a strong one keeps This looks like');
    }
    const parsed = await asking(Object.assign({}, WEAK));
    check(inBox(parsed, 'fpConsentWeak'), 'without the flag the existing heuristic decides');
  });

  await scenario('no service text reaches the DOM or the visible text of any card, in English or German', async function noServiceText() {
    const lampText = {kind: 'lamp', commands: ['lamp map clear', 'lamp map id=nm-epd-420 ctrl=SSD1683 bus=spi sig=2,1,-1,46,4,5,-1,6', 'lamp white=1 hold=20000'], question: {id: 'lamp.lit', text: 'Is it lit? (the service)'}, why: LIBRARY_TEXT};
    for (const language of ['en-US', 'de-DE']) {
      const candidate = await asking(strong, {page: {lang: language}});
      check(!SERVICE_WORDS.test(candidate.$('fpBox').innerHTML + visibleText(candidate)), language + ' candidate: ' + plain(candidate).join(' | '));
      const noBoard = await fpSession({fp: BOARD, identify: true, steps: probeSteps(), page: {lang: language},
        svc: fpSession.service({candidates: [], steps: [Object.assign({}, lampText, {kind: 'none', commands: [], why: LIBRARY_TEXT})]})});
      check(inBox(noBoard, 'fpNotFound') && !SERVICE_WORDS.test(noBoard.$('fpBox').innerHTML + visibleText(noBoard)), language + ' no board: ' + plain(noBoard).join(' | '));
      const scanning = await fpSession({fp: BOARD, identify: true, steps: probeSteps(), agree: false, page: {lang: language},
        svc: fpSession.service({candidates: [strong], steps: [Object.assign({}, SCAN, {why: LIBRARY_TEXT})]})});
      check(!SERVICE_WORDS.test(scanning.$('fpBox').innerHTML + visibleText(scanning)), language + ' scan step: ' + plain(scanning).join(' | '));
    }
  });

  await scenario('the card is compact: its buttons come before the pins and the notes, and the German page has none of the leftover English', async function compact() {
    const page = await asking(weak, {page: {lang: 'de-DE'}});
    const html = page.$('fpBox').innerHTML;
    check(html.indexOf('id="fpTry"') < html.indexOf('id="fpConsentPins"') && html.indexOf('id="fpNotThis"') < html.indexOf('id="fpConsentPins"'), 'the actions sit above the closed pins');
    const english = /Install that again|Detect it again|This board was set up here|Waiting for you|wrote the probe|Take it from|rank \d/;
    check(!english.test(html + visibleText(page) + page.progress()), 'no English fragment on the German card: ' + page.progress());
    check(page.progress() === 'Warte auf deine Antwort' && page.document.title.startsWith('●'), 'the status says what is waited for: ' + page.progress());
  });
  await scenario('while the owner is asked the indicator is one static waiting state: no bar, no percent, no working note, no disabled Start', async function ownerWaitState() {
    const waiting = {en: 'Waiting for your answer', de: 'Warte auf deine Antwort'};
    for (const language of ['en-US', 'de-DE']) {
      const said = waiting[language.slice(0, 2)], cases = [];
      cases.push(['candidate card', await asking(strong, {page: {lang: language}})]);
      cases.push(['lamp question', await fpSession({fp: BOARD, identify: true, steps: probeSteps(), page: {lang: language},
        svc: fpSession.service({candidates: [strong], steps: [SCAN, stepFor(strong)]})})]);
      const gate = await detectPage({probe: {mode: 'boot-report', fp: BOARD}, lang: language, builds: BUILDS, rom: FLASHER});
      await gate.install('probe');
      cases.push(['flash question', gate]);
      const failed = await detectPage({probe: {mode: 'silent'}, lang: language, builds: BUILDS, rom: Object.assign({}, FLASHER, {manualGate: false, unreachable: true})});
      await failed.install('probe');
      cases.push(['failure card', failed]);
      for (const [name, page] of cases) {
        const progress = page.$('progress');
        check(stateOf(page) === 'waiting' && page.$('progStatus').textContent === said && page.$('progPct').textContent === '' && page.$('unplug').hidden === true && !startShown(page),
              language + ' ' + name + ': waiting, "' + said + '", no percent, no note, no Start: ' + stateOf(page) + ' / ' + page.$('progStatus').textContent);
        check(['identifyWhy', 'installWhy', 'updateWhy'].every(id => page.$(id).hidden === true), language + ' ' + name + ': no working reason beside the question');
      }
    }
    const idle = await detectPage({probe: {mode: 'boot-report', fp: BOARD}});
    await idle.clock.advance(60);
    check(stateOf(idle) !== 'waiting', 'idle is not the waiting state');
    const css = generatePage().match(new RegExp('<style>[^]*?</style>', 'g')).join('');
    check(/\.prog\[data-state=waiting\] \.prow[^{]*\{display:none\}/.test(css) && !/\.prog\[data-state=(waiting|idle)\][^{]*\{[^}]*animation/.test(css) && /data-state=working\]\[data-step\][^{]*\{animation/.test(css) && /prefers-reduced-motion:reduce\)\{\.prog \.bar i\{transition:none/.test(css),
          'the built CSS hides the bar while waiting, animates only the working state and respects reduced motion');
  });

  await scenario('the detect panel speaks German throughout: heading, probe warning, session summary and what detection writes', async function germanPanel() {
    const page = await detectPage({probe: {mode: 'boot-report', fp: BOARD}, lang: 'de-DE'});
    page.click('detectOpen');
    await page.clock.advance(60);
    const panel = [page.$('detectHead').textContent, page.$('probeWarn').innerHTML, page.$('ssSummary').textContent, page.$('detectWrites').textContent].join(' ');
    check(panel.includes('Board erkennen') && panel.includes('Versorge das Board nur über USB') && panel.includes('Sag uns, was du') && panel.includes('schreibt die Erkennung die Probe'), 'German: ' + panel.slice(0, 200));
    check(!/Detect your board|can drive pins|Power the board|Disconnect any|Never flash|Tell us what|does not answer/.test(panel), 'no English fragment in it');
  });
};

function inBoxText(page, text) { return page.$('fpBox').innerHTML.includes(text); }
