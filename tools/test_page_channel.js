// @req WEB-94
// The detection flow's channel: Production unless Dev is picked on the safety card, never remembered, and Dev writes the probe alone,
// then the detected board's dev image in the one write after the pass (tools/test_page.js runs this).

'use strict';
const {detectPage, openDetect, fpSession, probeSteps, BOARDS_FIXTURE} = require('./pageharness');   // namecheck: ok the harness's own exports
const {BOARD} = require('./test_page_fp');

const PROBES = ['probe-esp32.bin', 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin'];
const WITH_DEV = [...PROBES, {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-dev'}, {name: 'panel-esp32-4mb', chain: true}];
const WITHOUT_DEV = [...PROBES, {name: 'panel-esp32s3'}, {name: 'panel-esp32-4mb', chain: true}];
const DEV_PARTS = /^firmware\/panel-esp32s3-dev\//, RELEASE_PARTS = /^firmware\/panel-esp32s3\//, FLASH_16_MB = 0x1840ef;

// Detection's own first flash, the person having picked Dev on the safety card or not.
async function firstFlash(dev, mutate) {
  const page = await detectPage({probe: {mode: 'boot-report'}, builds: WITH_DEV, mutate});
  await openDetect(page);
  if (dev) page.$('detectDev').click();
  await page.install('probe', {chip: 'ESP32-S3', flashId: FLASH_16_MB});
  return page;
}
// A detection that ends on the install offer for `board`, pressed; the person having picked `pick` on the safety card.
async function accepted(pick, board = 'esp32-4848s040c', mutate) {
  const candidate = {board, line: BOARDS_FIXTURE.lines[board].setup, why: 'pins match the bench sample', source: 'verified'};
  const page = await fpSession({fp: BOARD, identify: true, steps: probeSteps(), page: {builds: WITH_DEV, mutate}, before: pick && (async shown => shown.$(pick).click()),
    svc: fpSession.service({candidates: [candidate]})});
  const before = page.writes.length;
  page.click('fpUse');
  await page.clock.advance(8000);
  return Object.assign(page, {written: page.writes.length - before});
}
const problemsOfFirst = page => (page.parts.includes('firmware/probe-esp32s3.bin') && !page.parts.some(part => /^firmware\/(panel|first)-/.test(part)) ? [] : ['the first flash is not the probe alone: ' + page.parts]);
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

module.exports = async function channelScenarios({check, scenario}) {
  await scenario('the safety card offers Production and Dev behind its Details only when a dev build is published, Production first, and says what Dev costs, in both languages (WEB-94)', async function offered() {
    for (const [language, words] of [['en-US', /Dev boards accept lab and dev builds; switching the signing key later needs USB/], ['de', /Entwicklungs-Boards nehmen Labor- und Entwicklungs-Builds an/]]) {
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

  await scenario('Production is unchanged: the first flash carries the panel beside the probe, and the pass boots it', async function production() {
    const first = await firstFlash(false);
    check(first.parts.some(part => RELEASE_PARTS.test(part)) && !first.parts.some(part => DEV_PARTS.test(part)), 'the release panel beside the probe, no dev part: ' + first.parts);
    const run = await accepted(null);
    check(run.sim.sent.includes('boot panel') && !run.parts.some(part => DEV_PARTS.test(part)), 'the pass boots the panel beside the probe, nothing dev is fetched: ' + run.sim.sent.slice(-4));
  });

  await scenario('Dev writes the probe alone first, then the detected board\'s dev image once, and never boots a panel beside the probe (WEB-94)', async function dev() {
    check(!problemsOfFirst(await firstFlash(true)).length, 'the probe alone: ' + problemsOfFirst(await firstFlash(true)));
    const problems = problemsOfPass(await accepted('detectDev'));
    check(!problems.length, 'the pass writes the dev image: ' + problems);
    const mutants = [['a first flash that ignores Dev', async () => problemsOfFirst(await firstFlash(true, [['manifests.first = S.dev ? {builds: []} : await', 'manifests.first = await']]))],
      ['a pass that boots the panel beside the probe', async () => problemsOfPass(await accepted('detectDev', undefined, [['if (S.dev && rec.devManifest && FP.passed(b.id, line)) installBoard(rec, true, null, true, true); else bootPanel(rec, line);', 'bootPanel(rec, line);']]))]];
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
