// @req WEB-35
// @req WEB-81
// @req WEB-82
// The detect card follows the probe: once the probe runs, after a flash this page started or because its state says so, the card
// shows the running sentence in place of Start detection and the session begins once without a press; an idle board keeps the
// button. The progress block leads with a status sentence, the overall percent, a details row and the warning, in English and German.

'use strict';
const {detectPage, openDetect, generatePage, fpSession, probeSteps, FakePort, API} = require('./pageharness');   // namecheck: ok the harness's own export
const {BOARD, STRONG} = require('./test_page_fp');

const FIRST = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const FLASHER = {chip: 'ESP32-S3', flashId: 0x1740ef};
const WORDS = {
  en: {left: seconds => 'Waiting up to ' + seconds + ' s more.', running: 'The probe is running. Do not unplug the board. The next question appears here when the probe asks.', probing: 'Testing your board', slow: 'Still reading; this board is slow to answer.',
    writing: 'Writing the firmware', preparing: 'Preparing the write', unplug: 'Do not unplug the board. Keep this tab in front.', testing: 'Do not unplug the board.', details: /^Installing part \d of \d · [\d.]+ of [\d.]+ (MB|KB) · (\d+|…) KB\/s/},
  de: {left: seconds => 'Wartet noch höchstens ' + seconds + ' s.', running: 'Die Probe läuft. Zieh das Board nicht ab. Die nächste Frage erscheint hier, sobald die Probe fragt.', probing: 'Dein Board wird getestet', slow: 'Ich lese noch; dieses Board antwortet langsam.',
    writing: 'Die Firmware wird geschrieben', preparing: 'Das Schreiben wird vorbereitet', unplug: 'Zieh das Board nicht ab. Lass diesen Tab im Vordergrund.', testing: 'Zieh das Board nicht ab.', details: /^Installiere Teil \d von \d · [\d,]+ von [\d,]+ (MB|KB) · (\d+|…) KB\/s/},
};
const text = html => html.replace(new RegExp('<[^>]*>', 'g'), ' ').replace(new RegExp('\\s+', 'g'), ' ').trim();
const hasButton = page => page.choice().includes('id="fpIdentify"');
const sessions = page => page.requests.filter(request => request.method === 'POST' && request.url === API + '/v1/identify').length;
const fingerprints = page => page.sim.sent.filter(line => line === 'fingerprint silicon').length;
const status = page => ({sentence: page.$('progStatus').textContent, note: page.$('unplug').hidden ? '' : page.$('unplug').textContent});

// A scan of three pairs whose second command the probe never answers: what the card and the bar say at each command.
async function slowScan(language) {
  const others = probeSteps(), seen = [], timeoutMs = 31000;
  let page = null;
  const look = () => ({bar: parseFloat(page.$('progress').querySelector('.bar i').style.width), head: page.$('cardHead').textContent, status: page.$('progStatus').textContent,
                       card: text(page.step()), console: page.consoleLines.slice()});
  const steps = (line, probe) => {
    const words = line.split(' ');
    if (words[0] !== 'i2cscan') return others(line, probe);
    seen.push(look());
    if (words[1] !== '3') probe.say({t: 'i2cscan', sda: +words[1], scl: +words[2], outcome: 'ok', confirmed: {}, acked_only: []});
    return true;
  };
  const scan = {kind: 'scan', commands: ['i2cscan 1 2', 'i2cscan 3 4', 'i2cscan 5 6'], why: 'the pairs boards on this chip use'};
  page = await fpSession({fp: BOARD, identify: true, agree: false, steps, before: opened => { page = opened; }, svc: fpSession.service({candidates: [STRONG], steps: [scan]}), page: {lang: language}});
  await page.clock.advance(timeoutMs);
  return {seen, last: look()};
}

// A write that stays under way for two virtual seconds; `look` runs in the middle of it.
const slowWrite = look => () => [{wait: 1000, index: 0, written: 10, total: 100, look}, {wait: 1000}];

// The pixel size a rule gives a text: the built CSS is the contract, a browser run checks the computed value.
function sizeOf(css, selector) {
  const rule = new RegExp(selector.replace(new RegExp('[.#]', 'g'), '\\$&') + '\\{([^}]*)\\}').exec(css);
  const size = rule && /font-size:([\d.]+)rem/.exec(rule[1]);
  return {rule: rule ? rule[1] : '', px: size ? Number(size[1]) * 16 : 0};
}

module.exports = async function probingScenarios({check, scenario}) {
  for (const language of ['en', 'de']) {
    await scenario('a scan moves the bar per answered command, says in a plain sentence and in the console when one gets no answer, and names the test once (WEB-35, ' + language + ')', async function scan() {
      const {seen, last} = await slowScan(language), slow = WORDS[language].slow;
      check(seen.length === 3, 'three scan commands reached the probe: ' + seen.length);
      check(seen[0].bar < seen[1].bar && seen[1].bar < seen[2].bar && seen[1].bar > 10 && last.bar < 100, 'the bar follows the answers: ' + seen.map(entry => entry.bar).join(' < ') + ', ' + last.bar);
      check(seen.every(entry => entry.head === WORDS[language].probing && entry.status === ''), 'the title is the card heading only, the status line holds none: ' + JSON.stringify(seen.map(entry => [entry.head, entry.status])));
      check(!seen[1].card.includes(slow) && seen[2].card.includes(slow), 'only after the unanswered command the card says the board is slow: ' + seen[2].card);
      check(!/\d+ (of|von) \d+/.test(seen[2].card), 'and shows no step counter: ' + seen[2].card);
      check(last.console.some(line => /i2cscan 3 4/.test(line)) && !seen[1].console.some(line => /i2cscan 3 4/.test(line)), 'the unanswered command is in the console: ' + last.console.join(' | '));
    });
  }
  for (const language of ['en', 'de']) {
    await scenario('a wait the page ends by itself shows what is left of it and ends with it: the probe hello and an unanswered command (WEB-82, ' + language + ')', async function timeLeft() {
      const words = WORDS[language], left = page => (page.$('progLeft').hidden ? '' : page.$('progLeft').textContent);
      const silent = await detectPage({probe: {mode: 'silent'}, lang: language, builds: FIRST, rom: FLASHER});
      await openDetect(silent);
      silent.click('fpIdentify');
      await silent.clock.advance(100);
      check(left(silent) === words.left(6) && silent.$('progress').querySelector('.msg').textContent !== '', 'looking for the probe: the six seconds, beside what is awaited: ' + left(silent));
      await silent.clock.advance(3000);
      check(left(silent) === words.left(3), 'three seconds later: ' + left(silent));
      await silent.clock.advance(3500);
      check(left(silent) === '', 'and gone with the wait: ' + left(silent));
      const seen = [];
      let page = null;
      const steps = (line, probe) => {
        const parts = line.split(' ');
        if (parts[0] !== 'i2cscan') return probeSteps()(line, probe);
        seen.push([line, left(page)]);
        if (parts[1] !== '3') probe.say({t: 'i2cscan', sda: +parts[1], scl: +parts[2], outcome: 'ok', confirmed: {}, acked_only: []});
        return true;
      };
      page = await fpSession({fp: BOARD, identify: true, agree: false, steps, before: opened => { page = opened; }, svc: fpSession.service({candidates: [STRONG], steps: [{kind: 'scan', commands: ['i2cscan 1 2', 'i2cscan 3 4', 'i2cscan 5 6'], why: 'x'}]}), page: {lang: language}});
      check(seen[1] && seen[1][1] === words.left(30), 'a probe command that gets no answer: its bound, thirty seconds: ' + JSON.stringify(seen));
      const before = Number(/\d+/.exec(left(page))[0]);
      await page.clock.advance(10000);
      check(left(page) === words.left(before - 10), 'ten seconds on it has counted down from ' + before + ': ' + left(page));
      await page.clock.advance(21000);
      check(seen.length === 3 && left(page) === '', 'the command timed out, the last one was answered, and no countdown is left: ' + left(page));
      let requests = 0;
      const base = fpSession.service({candidates: [STRONG], steps: [{kind: 'scan', commands: ['i2cscan 1 2'], why: 'x'}]});
      const slow = (url, init) => (/candidates/.test(url) && requests++ > 0 ? new Promise(() => {}) : base(url, init));
      const waitingOnService = await fpSession({fp: BOARD, identify: true, agree: true, svc: slow, page: {lang: language}});
      check(requests > 1 && left(waitingOnService) === '', 'a finished step leaves no countdown while the service is still being asked: ' + left(waitingOnService));
      let asked = null;
      const question = (line, probe) => {
        if (line.split(' ')[0] !== 'i2cscan') return probeSteps()(line, probe);
        probe.say({t: 'ask', seq: 1, id: 'lit', q: 'Is the screen lit?', opts: [{v: 'yes', l: 'Lamp glows'}]});
        return true;
      };
      asked = await fpSession({fp: BOARD, identify: true, agree: false, steps: question, svc: fpSession.service({candidates: [STRONG], steps: [{kind: 'scan', commands: ['i2cscan 1 2'], why: 'x'}]}), page: {lang: language}});
      check(left(asked) === '' && text(asked.step()).includes('Is the screen lit?'), 'a question waits on the person, not on a bound: no countdown beside it: ' + left(asked));
    });
  }
  for (const language of ['en', 'de']) {
    await scenario('after a flash the probe runs on its own: the card says so, has no start button, and the session starts once (WEB-35, ' + language + ')', async function afterFlash() {
      const words = WORDS[language], seen = {};
      let page = null;
      const look = () => { seen.write = Object.assign(status(page), {percent: page.$('progPct').textContent, details: page.$('progress').querySelector('.msg').textContent}); };
      page = await detectPage({probe: {mode: 'boot-report', runsAtBoot: true, fp: BOARD}, lang: language, builds: FIRST, rom: Object.assign({script: slowWrite(look)}, FLASHER)});
      await page.install('probe');   // six virtual seconds: the write is over and the probe has read part of its fingerprint
      check(seen.write && seen.write.sentence === words.writing && seen.write.note === words.unplug && /^\d+%$/.test(seen.write.percent) && words.details.test(seen.write.details),
            'mid-write: sentence, percent, details row and warning: ' + JSON.stringify(seen.write));
      check(page.writes.length === 1, 'the flash ran once: ' + page.writes.length);
      check(!hasButton(page) && text(page.choice()).includes(words.running), 'no start button, the running sentence: ' + text(page.choice()));
      check(JSON.stringify(status(page)) === JSON.stringify({sentence: '', note: words.testing}), 'mid-probe: the card heading names the test, the status line does not, the warning stays: ' + JSON.stringify(status(page)));
      check(generatePage(FIRST).includes('id="progStatus" aria-live="polite"'), 'the status sentence is a polite live region');
      check(fingerprints(page) === 1, 'the fingerprint was asked for once with nothing pressed after Start detection: ' + fingerprints(page));
      await page.clock.advance(60000);
      check(sessions(page) === 1 && fingerprints(page) === 1, 'and no second begin later: ' + sessions(page) + ' ' + fingerprints(page));
      check(!hasButton(page) && !page.step().includes('id="fpRunning"'), 'a candidate card waits on the person: its buttons are the choice, no Start beside it (test_page_onestep.js)');
    });
  }

  await scenario('a probe that is idle after the flash is followed too, and an unplug brings Start detection back', async function idleAfterFlash() {
    const page = await detectPage({probe: {mode: 'boot-report', fp: BOARD}, builds: FIRST, rom: FLASHER});
    await page.clock.advance(60);
    page.click('detectOpen');
    check(hasButton(page), 'before anything: the button');
    await page.install('probe');
    check(!hasButton(page) && sessions(page) === 0 && fingerprints(page) === 1, 'running, the fingerprint is being read: ' + hasButton(page) + sessions(page));
    page.port.unplug();
    page.fireSerial('disconnect', page.port);
    await page.clock.advance(1000);
    check(!hasButton(page), 'no start button while the page looks for the port again');
    await page.clock.advance(65000);
    check(!hasButton(page) && page.$('banner').innerHTML.includes('stuckAgain'), 'a lost port ends the run in the card with a next step, not beside Start detection');
    const replugged = new FakePort(page.sim, {info: page.port.info});
    page.ports.push(replugged);
    page.fireSerial('connect', replugged);
    await page.clock.advance(8000);
    check(!page.$('banner').innerHTML.includes('stuckAgain') && page.sim.sent.filter(line => line === '!sync').length >= 2, 'the board plugged back in is taken without a press and asked where it is');
  });

  await scenario('an idle board keeps the button; a board whose state says running loses it without a session being started', async function reload() {
    const idle = await detectPage({probe: {mode: 'boot-report', fp: BOARD}, builds: FIRST, env: {debug: true}});
    await idle.attach();
    await idle.clock.advance(3000);
    idle.click('detectOpen');
    check(hasButton(idle) && JSON.stringify(status(idle)) === JSON.stringify({sentence: '', note: ''}) && sessions(idle) === 0, 'idle: the button, no status, no session: ' + JSON.stringify(status(idle)));
    const busy = await detectPage({probe: {mode: 'boot-report', runsAtBoot: true, fp: BOARD}, builds: FIRST, env: {debug: true}});
    await busy.attach();
    await busy.clock.advance(3000);
    check(!hasButton(busy) && sessions(busy) === 0 && fingerprints(busy) === 0, 'running: no button, and no session without a press: ' + sessions(busy));
  });

  await scenario('the progress block states what is happening before the numbers, in both languages (WEB-35)', async function block() {
    for (const language of ['en', 'de']) {
      const words = WORDS[language], seen = {};
      let page = null;
      page = await detectPage({probe: {mode: 'boot-report', fp: BOARD}, lang: language, builds: FIRST,
        rom: FLASHER, partReply: (name, count) => (count === 1 ? new Promise(resolve => page.clock.setTimeout(() => { seen.download = Object.assign(status(page), {percent: page.$('progPct').textContent}); resolve(null); }, 500)) : null)});
      await page.install('probe');
      await page.clock.advance(30000);
      check(seen.download && seen.download.sentence === words.preparing && seen.download.percent === '' && seen.download.note !== '', language + ' a download shows no progress of its own: ' + JSON.stringify(seen.download));
    }
  });

  await scenario('the built CSS gives the status sentence 18 px, the percent more, the details 14 px without monospace, and the warning bold', async function css() {
    const css = generatePage(FIRST).match(new RegExp('<style>[^]*?</style>', 'g')).join('');
    const sentence = sizeOf(css, '.prog .pstatus'), percent = sizeOf(css, '.prog .ppct'), details = sizeOf(css, '.prog .msg'), warning = sizeOf(css, '#unplug');
    check(sentence.px >= 18 && /font-weight:700/.test(sentence.rule), 'sentence: ' + sentence.rule);
    check(percent.px > sentence.px && /tabular-nums/.test(percent.rule), 'percent: ' + percent.rule);
    check(details.px >= 14 && /tabular-nums/.test(details.rule) && !/monospace|Mono/.test(details.rule), 'details: ' + details.rule);
    check(warning.px >= 16 && /font-weight:700/.test(warning.rule), 'warning: ' + warning.rule);
  });
};
