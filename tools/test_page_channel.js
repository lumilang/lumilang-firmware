// @req WEB-94 @req WEB-96
// The detection flow's channel: Production unless Dev is picked on the safety card, never remembered, and Dev writes the probe beside the
// dev panel in one write; the choice stands in view, and Dev writes nothing before its consent is ticked (tools/test_page.js runs this).

'use strict';
const {detectPage, openDetect, fpSession, probeSteps, BOARDS_FIXTURE} = require('./pageharness');   // namecheck: ok the harness's own exports
const {BOARD} = require('./test_page_fp');

const PROBES = ['probe-esp32.bin', 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin'];
const WITH_DEV = [...PROBES, {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-dev'}, {name: 'panel-esp32-4mb', chain: true}];
const WITHOUT_DEV = [...PROBES, {name: 'panel-esp32s3'}, {name: 'panel-esp32-4mb', chain: true}];
const DEV_PARTS = /^firmware\/panel-esp32s3-dev\//, RELEASE_PARTS = /^firmware\/panel-esp32s3\//, FLASH_16_MB = 0x1840ef;

// Detection's own first flash, the person having picked Dev on the safety card or not.
async function firstFlash(dev, mutate, tick) {
  const page = await detectPage({probe: {mode: 'boot-report'}, builds: WITH_DEV, mutate});
  await openDetect(page);
  if (dev) { page.$('detectDev').click(); if (tick !== false) agree(page, 'detectAgree'); }
  await page.install('probe', {chip: 'ESP32-S3', flashId: FLASH_16_MB});
  return page;
}
// A detection that ends on the install offer for `board`, pressed; the person having picked `pick` on the safety card.
async function accepted(pick, board = 'esp32-4848s040c', mutate) {
  const candidate = {board, line: BOARDS_FIXTURE.lines[board].setup, why: 'pins match the bench sample', source: 'verified'};
  const page = await fpSession({fp: BOARD, identify: true, steps: probeSteps(), page: {builds: WITH_DEV, mutate}, before: pick && (async shown => { shown.$(pick).click(); agree(shown, 'detectAgree'); }),
    svc: fpSession.service({candidates: [candidate]})});
  const before = page.writes.length;
  page.click('fpUse');
  await page.clock.advance(8000);
  return Object.assign(page, {written: page.writes.length - before});
}
const agree = (page, box) => { page.$(box).checked = true; page.$(box).click(); };
// Whether an element sits inside a closed disclosure: a <details> opened before it and not yet closed (the page's markup is static).
const insideDisclosure = (html, id) => {
  const before = html.slice(0, html.indexOf('id="' + id + '"'));
  return (before.match(/<details\b(?![^>]*\bopen\b)/g) || []).length > (before.match(/<\/details>/g) || []).length;
};
const problemsOfFirst = page => (page.parts.includes('firmware/first-esp32s3-dev/probe.bin') && page.parts.includes('firmware/panel-esp32s3-dev/panel.bin') &&
  !page.parts.some(part => RELEASE_PARTS.test(part)) && page.writes.length === 1 ? [] : ['the first flash is not the probe beside the dev panel: ' + page.parts]);
const problemsOfPass = page => [].concat(page.sim.sent.includes('boot panel') ? ['a panel was booted beside the probe'] : [],
  page.written === 1 && page.parts.some(part => DEV_PARTS.test(part)) && !page.parts.some(part => RELEASE_PARTS.test(part)) ? [] : ['not one write of the dev image: ' + page.written + ' ' + page.parts.filter(part => /panel/.test(part))]);
async function problemsOfNextRun(mutate) {
  const page = await detectPage({probe: {mode: 'boot-report'}, builds: WITH_DEV, mutate});
  await openDetect(page);
  page.$('detectDev').click();
  page.click('cardBack');
  await openDetect(page);
  return page.$('detectProd').checked === true && page.$('detectDev').checked === false ? [] : ['the next run does not start on Production'];
}

module.exports = async function channelScenarios({check, scenario, pick, loadSettled, generatePage, PARTS}) {
  await scenario('the safety card offers Production and Development only when a dev build is published, Production first, and says what Development costs, in both languages (WEB-94)', async function offered() {
    for (const [language, words] of [['en-US', /Development boards accept lab and dev builds; switching the signing key later needs USB/], ['de', /Entwicklungs-Boards nehmen Labor- und Entwicklungs-Builds an/]]) {
      const page = await detectPage({probe: {mode: 'boot-report'}, builds: WITH_DEV, lang: language});
      await openDetect(page);
      check(page.$('detectChannel').hidden === false && page.$('detectProd').checked === true && page.$('detectDev').checked === false, language + ': Production is the default');
      check(words.test(page.$('detectChannelNote').textContent) && /<input type="radio" name="detectChannel" id="detectProd"/.test(page.html) && /<input type="radio" name="detectChannel" id="detectDev"/.test(page.html),
            language + ': the cost is said, and the choice is radio inputs, not buttons: ' + page.$('detectChannelNote').textContent);
    }
    const plain = await detectPage({probe: {mode: 'boot-report'}, builds: WITHOUT_DEV});
    await openDetect(plain);
    check(plain.$('detectChannel').hidden === true, 'no choice when no dev build was published');
  });

  await scenario('the firmware choice stands on the safety card, outside every disclosure, labelled for what it is, in both languages (WEB-94)', async function visible() {
    for (const [language, label, dev] of [['en-US', 'Firmware:', 'Development'], ['de', 'Firmware:', 'Entwicklung']]) {
      const page = await detectPage({probe: {mode: 'boot-report'}, builds: WITH_DEV, lang: language});
      await openDetect(page);
      check(!insideDisclosure(page.html, 'detectChannel') && page.$('detectChannel').hidden === false, language + ': the choice is in view without opening any disclosure');
      check(page.$('detectChannelLabel').textContent === label && page.$('detectDevText').textContent === dev, language + ': it is labelled ' + label + ' ... ' + dev + ': ' + page.$('detectDevText').textContent);
    }
    const buried = await detectPage({probe: {mode: 'boot-report'}, builds: WITH_DEV, mutate: [['<div class="chan" id="detectChannel"', '<details id="detectMore2"><div class="chan" id="detectChannel"']]});
    check(insideDisclosure(buried.html, 'detectChannel'), 'mutation: the choice put back inside a disclosure is caught');
  });

  await scenario('Development shows its consent beside the choice and writes nothing until it is ticked; Production asks nothing (WEB-96)', async function consent() {
    for (const [language, words] of [['en-US', /unreviewed and can restart this panel/], ['de', /ungeprüft und kann dieses Panel neu starten/]]) {
      const page = await detectPage({probe: {mode: 'boot-report'}, builds: WITH_DEV, lang: language});
      await openDetect(page);
      check(page.$('detectConsent').hidden === true, language + ': Production asks nothing');
      page.$('detectDev').click();
      check(page.$('detectConsent').hidden === false && words.test(page.$('detectConsentText').textContent) && page.$('detectAgree').checked === false, language + ': Development shows its consent, unticked');
    }
    const refused = await firstFlash(true, undefined, false);
    check(refused.writes.length === 0 && /Tick the box/.test(refused.$('banner').innerHTML), 'unticked, nothing is written and the banner says why: ' + refused.writes.length);
    const ticked = await firstFlash(true);
    check(ticked.writes.length > 0, 'ticked, the probe is written');
    const slipped = await firstFlash(true, [['const devRefusal = () => {\n    if (!S.dev || S.devAgreed) return null;', 'const devRefusal = () => {\n    return null;']], false);
    check(slipped.writes.length > 0, 'mutation: a page that does not gate the write is caught by the refusal check above');
    const page = await detectPage({probe: {mode: 'boot-report'}, builds: WITH_DEV});
    await openDetect(page);
    page.$('detectDev').click(); agree(page, 'detectAgree'); page.$('detectProd').click();
    check(page.$('detectConsent').hidden === true && page.$('detectAgree').checked === false, 'going back to Production hides the consent, and a later Development starts unticked');
  });

  await scenario('the board card offers Production and Development outside Advanced when a dev build exists, and the install writes the one chosen, once its consent is ticked (WEB-94, WEB-96)', async function classic() {
    const builds = [{name: 'panel-esp32s3'}, {name: 'panel-esp32s3-dev'}, 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin'];
    const page = await loadSettled({probe: {mode: 'silent'}, builds});
    pick(page, 'esp32-4848s040c');
    check(page.$('chanRow').hidden === false && page.$('chanProd').classList.contains('on') && page.$('chanConsent').hidden === true, 'Production is the default and asks nothing');
    const markup = generatePage(builds);
    check(!insideDisclosure(markup, 'chanRow') && /switching the signing key later needs USB/.test(markup), 'and says what choosing costs, outside any disclosure');
    check(page.click('chanDev') && page.$('chanDev').classList.contains('on') && page.$('chanConsent').hidden === false, 'Development can be chosen and shows its consent');
    check(await page.install('panel') === null, 'nothing is written before the consent is ticked');
    agree(page, 'chanAgree');
    await page.install('panel');
    check(page.parts.some(part => part.startsWith('firmware/panel-esp32s3-dev/')), 'and the dev image is written: ' + page.parts.join(' '));
    const plain = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
    pick(plain, 'esp32-4848s040c');
    check(plain.$('chanRow').hidden === true, 'no channel choice when no dev build was published');
  });

  await scenario('Production is unchanged: the first flash carries the panel beside the probe, and the pass boots it', async function production() {
    const first = await firstFlash(false);
    check(first.parts.some(part => RELEASE_PARTS.test(part)) && !first.parts.some(part => DEV_PARTS.test(part)), 'the release panel beside the probe, no dev part: ' + first.parts);
    const run = await accepted(null);
    check(run.sim.sent.includes('boot panel') && !run.parts.some(part => DEV_PARTS.test(part)), 'the pass boots the panel beside the probe, nothing dev is fetched: ' + run.sim.sent.slice(-4));
  });

  await scenario('Dev writes the probe beside the dev panel in one write; a probe whose panel this run did not write gets the detected board\'s dev image once, and never boots a panel it does not know (WEB-94)', async function dev() {
    check(!problemsOfFirst(await firstFlash(true)).length, 'the probe beside the dev panel: ' + problemsOfFirst(await firstFlash(true)));
    const problems = problemsOfPass(await accepted('detectDev'));
    check(!problems.length, 'the pass writes the dev image: ' + problems);
    const mutants = [['a first flash that ignores Dev', async () => problemsOfFirst(await firstFlash(true, [['if (!S.dev || !D.panelDev) return release;', 'return release;']]))],
      ['a pass that boots the panel beside the probe', async () => problemsOfPass(await accepted('detectDev', undefined, [["!(S.beside && S.beside.directory.endsWith('-dev'))", 'false']]))]];
    for (const [what, run] of mutants) check((await run()).length > 0, 'mutation: ' + what + ' is caught');
  });

  await scenario('the pick is not remembered: a run starts on Production, and a board with no dev image says so and gets the release one', async function forgotten() {
    check(!(await problemsOfNextRun()).length, 'the next run starts on Production');
    check((await problemsOfNextRun([['    channel(false);   // @req WEB-94 - a run starts on Production, whatever the last one picked\n', '']])).length > 0, 'mutation: a pick that survives into the next run is caught');
    const classic = await accepted('detectDev', 'dis03024h');
    check(classic.sim.sent.includes('boot panel') && !classic.parts.some(part => /-dev\//.test(part)) && classic.$('boardPick').innerHTML.includes('no dev image'),
          'a board with no dev image keeps the release one and says so: ' + classic.$('boardPick').innerHTML.slice(-160));
  });
};
