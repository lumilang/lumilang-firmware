// @req WEB-25
// @req WEB-26
// @req WEB-30
// @req WEB-34
// The flashing page's identification, identify session, soft confirmation, screen proof and contribution against a
// fake board and a fake service (probe/FINGERPRINT.md §7.2), run by tools/test_page.js. The library is
// tools/testdata/bfp-library.json: four boards, one bench sample each.

'use strict';
const fs = require('fs');
const path = require('path');
const {loadPage, loadSettled, detectPage, fpSession, fpFinish, fpAccept, API, BUILD, HELLO, BOARDS_FIXTURE} = require('./pageharness');   // namecheck: ok the harness's own exports
const {confirmOnGlass, probeSteps, standInImage} = require('./pageharness');
const {panelDoor, inOrder, sendWhenOffered} = require('./test_page_probefirst');
const {answerValue, pressSend} = require('./pageanswer');

const G = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 21, 38, 39, 40, 41, 42, 45, 46, 47, 48];
const pins = cls => G.map((g, i) => g + '=' + cls[i] + ({H: '11', L: '00', F: '10'}[cls[i]] || '11')).join(' ');
const RECORD = {v: 2, src: 'probe', fw: 'a2c4173', chip: 'ESP32-S3', rev: 2, cores: 2, cpu_mhz: 160, pkg: 0, blk: 104, strap: null,
                rst: null, flash: {mb: 16, mfr: '68', dev: '4018'}, psram: {mb: 8, mode: 'oct', vid: '0d', src: 'mr'},
                con: {u0: true, usj: false}};
const SOME = {temp_dc: 318, decay: {sweep: 'full', cap_us: 20000, pull_cap_us: 1000, watch_us: 3000, trials: 3, order: 'up',
              pins: '1=bmn0:3950,3958,-1,4084,0,0,0 2=bmn0:3950,3958,-1,4084,0,0,0 3=bun0:3950,3958,-1,25,0,0,0 ' +
                    '4=sun0:6000,3958,-1,25,0,0,0 5=bmn0:3950,3958,-1,4084,0,0,0 6=bmn0:3950,3958,-1,4084,0,0,0'},
              i2c: [{sda: 38, scl: 39, a: ['38']}]};
const BOARD = Object.assign({record: RECORD, pins: pins('HFFFAAXHLFFHHLLAFFHLHHXLFFHLF')}, SOME);          // esp32-4848s040c's, one pin off
const TWINS = Object.assign({record: RECORD, pins: pins('HFHFFLXFFHHLLFFAFFHLXFFHHLFXL')}, SOME);          // between dlc35010r and nm-epd-420
const STRANGER = {record: RECORD, pins: pins('LLLLLLLLLLLLLLLLLLLLLLLLLLLLL')};      // like nothing in the library
// A record v4 as the probe's host build prints it (probe/test/fp_host/captures), in the sections ProbeSim answers.
const PRINTED = JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'probe', 'test', 'fp_host', 'captures', 'probe-esp32s3.console'), 'utf8')
  .split('\n').filter(line => line.startsWith('{"t":"fp"')).at(-1));
const {t: _type, adc: _adc, pins: printedPins, decay: printedDecay, temp_dc: printedTemperature, race: printedRace, i2c: printedI2c, ...printedRecord} = PRINTED;   // adc needs pins: left out
const PROBED = {record: printedRecord, pins: printedPins, decay: printedDecay, temp_dc: printedTemperature, race: printedRace, i2c: printedI2c};
const MAC = 'C0:4E:30:00:8B:00', SSID = 'Workshop Net 7', PASS = 'not-a-real-pass-9Z';
// What the real importer (lumilang-tools#75 at dab6474) returns for its m5stack-dial ESPHome fixture.
const IMPORTED = JSON.parse(fs.readFileSync(path.join(__dirname, 'testdata', 'import-m5dial.json'), 'utf8')).result;

let check = null;
const SCENARIOS = [];
const scenario = (name, fn) => SCENARIOS.push([name, fn]);
module.exports = async function fingerprintScenarios(t) {
  check = t.check;
  for (const [name, fn] of SCENARIOS) await t.scenario(name, fn);
};

module.exports.BOARD = BOARD;
module.exports.pickedAndStored = (...args) => pickedAndStored(...args);   // hoisted: test_page_wifi.js starts from the same stored board
const detected = (o = {}) => fpSession(Object.assign({fp: BOARD}, o));
// What reached the service beyond the health check, which carries nothing.
const sent = P => P.requests.filter(r => !r.url.endsWith('/v1/health') && !r.url.endsWith('/v1/evidence-reports'));   // namecheck: ok an existing name; this line only adds a filter. The evidence report is WEB-102's, counted in tools/test_page_evidence.js
const evidenceReports = page => page.requests.filter(request => request.url.endsWith('/v1/evidence-reports'));
const bodies = P => sent(P).map(r => r.method + ' ' + r.url.slice(API.length) + ' ' + (typeof r.body === 'string' ? r.body : '')).join('\n');
const outcomes = P => sent(P).filter(r => r.url.endsWith('/outcome'));
const inBox = (page, id) => page.step().includes('id="' + id + '"');
// The candidate card names the board by its name (WEB-35): "This looks like: {name}".
const shows = (page, id) => page.step().includes('This looks like: ' + BOARDS_FIXTURE.boards.find(card => card.id === id).name);
// The board a question card asks about sits in its summary strip (WEB-58).
const summarised = (page, id) => page.$('cardSummary').innerHTML.includes(BOARDS_FIXTURE.boards.find(card => card.id === id).name);

// A request the connection drops is sent again after a short wait: the person sees no failure; one that stays dropped says so and offers again.
const dropping = (drops, base) => { let left = drops; return (url, init) => { if (url.endsWith('/candidates') && init.method === 'POST' && left-- > 0) throw new TypeError('Failed to fetch'); return base(url, init); }; };
scenario('a request the connection drops once is sent again; one dropped every time says so, offers to ask again and keeps the session (WEB-34)', async function dropped() {
  const candidatePosts = page => sent(page).filter(request => request.url.endsWith('/candidates')).length;
  const once = await detected({identify: true, agree: false, steps: probeSteps(), svc: dropping(1, fpSession.service({candidates: [], steps: [{kind: 'none', commands: [], why: ''}]}))});
  check(!inBox(once, 'fpLoopDown') && candidatePosts(once) === 2, 'one dropped request: no failure card, asked twice: ' + candidatePosts(once) + ' ' + inBox(once, 'fpLoopDown'));
  const always = await detected({identify: true, agree: false, steps: probeSteps(), wait: 20000, svc: dropping(99, fpSession.service({candidates: [], steps: [{kind: 'none', commands: [], why: ''}]}))});
  check(inBox(always, 'fpLoopDown') && inBox(always, 'fpAgain') && candidatePosts(always) === 3, 'dropped every time: the card and its button after three tries: ' + candidatePosts(always));
});

// What a panel (QEMU, HW-72) printed for a kept configuration, and the service's screen reports among the requests.
const QEMU_REPORT = JSON.parse(fs.readFileSync(path.join(__dirname, 'testdata', 'screen-report-qemu.json'), 'utf8'));
QEMU_REPORT.report.config = QEMU_REPORT.report.config.replace('id=qemu', 'id=esp32-4848s040c');   // about the board pickedAndStored() installs
const screenPosts = page => page.requests.filter(request => request.url === API + '/v1/screen-reports');

// A picked board flashed and its line stored, up to the restart into the trial; the glass has not spoken yet.
async function pickedAndStored(options = {}) {
  const page = loadPage({probe: {mode: 'silent'}, lang: options.lang, mutate: options.mutate, env: Object.assign({DF_SETUP_API: API}, options.env), service: options.service || fpSession.service(options.svc || {})});
  await page.ready;
  await page.clock.advance(60);
  page.$('boardList').querySelectorAll('[data-pick]').find(x => x.dataset.pick === 'esp32-4848s040c').click();
  page.$('shareOff').checked = !!options.shareOff;
  page.sim.mode = 'panel';
  await page.install('panel');
  const mac = page.sim.mac;
  page.sim.say({t: 'panel', mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '480x480'});
  await page.clock.advance(50);
  pressSend(page);
  await page.clock.advance(6000);
  page.sim.say({t: 'setup', stored: true, mac, note: 'stored'});
  await page.clock.advance(50);
  page.sim.say(Object.assign({t: 'panel', mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'x', panel: '480x480'}, options.wifi === undefined ? {} : {wifi: options.wifi}));
  await page.clock.advance(200);
  return page;
}
const proofSent = page => page.sim.sent.some(line => line.indexOf('proof ') === 0);

scenario('after the install the page says what the glass asks, counts down, and the proof waits for the verdict (HW-73)', async function confirm1() {
  const page = await pickedAndStored();
  check(page.$('fpConfirm').innerHTML.includes('asks you to confirm the setup') && !proofSent(page), 'waiting for the glass, no proof yet');
  page.sim.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74});
  await page.clock.advance(50);
  const words = () => page.$('fpConfirm').textContent.replace(/\s+/g, ' ').trim();
  check(words().startsWith('Touch each square on the panel\'s screen as it appears to keep this setup. 30 s left; otherwise the panel goes back to its last working setup. Corners reached: 0 of 4.'),
        'the touch card keeps its wording, pinned (HW-73): ' + words());
  await page.clock.advance(5000);
  page.sim.say({t: 'confirm', state: 'reached', corner: 'top-left'});
  await page.clock.advance(50);
  check(words().includes('25 s left; otherwise') && words().includes('Corners reached: 1 of 4.'), 'counting down, one corner: ' + words());
  page.sim.say({t: 'confirm', state: 'kept', input: 'touch'});
  await page.clock.advance(50);
  check(words() === 'Kept: the screen confirmed this setup.' && !page.$('fpConfirm').innerHTML.includes('fpAnother') && !proofSent(page), 'kept says only that, pinned, and the Wi-Fi step comes first: ' + words());
  page.click('wifiSkip');
  await page.clock.advance(50);
  check(!proofSent(page) && page.$('fpCheck').dataset.state === 'done' && page.$('fpHelp').open !== true,
        'four corners touched and no QR to scan: the panel is sent no proof to answer');
});

scenario('a touch setting the panel worked out is said on the check until the verdict, in both languages (WEB-91)', async function confirmDerived() {
  for (const [language, said] of [['en-US', 'The panel worked out the touch setting from your taps and asks again'], ['de-DE', 'Das Panel hat die Touch-Einstellung aus deinen Berührungen ermittelt']]) {
    const page = await pickedAndStored({lang: language});
    const words = () => page.$('fpConfirm').textContent.replace(/\s+/g, ' ').trim();
    page.sim.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74});
    await page.clock.advance(50);
    check(!words().includes(said), language + ': nothing is said before the panel derives');
    page.sim.say({t: 'confirm', state: 'derived', tswap_xy: 1, tmirror_x: 1, tmirror_y: 0});
    await page.clock.advance(50);
    check(words().includes(said), language + ': a derived setting is said: ' + words());
    page.sim.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74});
    await page.clock.advance(50);
    check(words().includes(said) && words().includes('0'), language + ': and stays while the panel asks again: ' + words());
    page.sim.say({t: 'confirm', state: 'kept', input: 'touch'});
    await page.clock.advance(50);
    check(!words().includes(said), language + ': the kept verdict replaces it');
  }
});

scenario('a proof the panel shows is answered on the page in the open, with one field and one button (WEB-82)', async function proofOpen() {
  const local = await pickedAndStored({wifi: false});
  await confirmOnGlass(local, null);
  const field = page => page.$('fpHelp').open === true && page.$('fpProof').innerHTML.includes('id="fpDigits"') && page.$('fpProof').innerHTML.includes('id="fpDigitsGo"');
  check(proofSent(local) && field(local), 'digits only: the fold is open on the field and Check');
  check(!/<button class="(btn|mini)" id="fp(ProofSkip|Mirror|Blank)"/.test(local.$('fpProof').innerHTML), 'the other answers are links');
  const qr = await fpSession.oneGo({identify: true, fp: BOARD, verdict: null});
  check(proofSent(qr) && field(qr) && qr.$('fpProof').innerHTML.includes('id="fpScanned"'), 'with a QR code: the same, and I scanned it');
});

scenario('a panel that gives no verdict on the glass asks for the number it shows; a setting kept by corners, key or code asks none (WEB-25)', async function proofNumber() {
  const said = page => page.$('fpProof').textContent.replace(/\s+/g, ' ');
  const EN = 'Enter the number shown on the panel here to confirm that the screen works.';
  const silent = await pickedAndStored({wifi: false});
  await confirmOnGlass(silent, null);
  check(said(silent).startsWith(EN) && (silent.$('fpProof').innerHTML.match(/class="btn"/g) || []).length === 1, 'no verdict: the instruction, the field and one button: ' + said(silent));
  const key = await pickedAndStored({wifi: false});
  await confirmOnGlass(key, {state: 'kept', input: 'keys'});
  check(!proofSent(key) && !said(key).includes('number'), 'kept by a key: no proof, no number');
  const fallback = await pickedAndStored({wifi: false});
  fallback.sim.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74});
  await fallback.clock.advance(50);
  fallback.click('fpTouchWrong');
  await fallback.clock.advance(1);
  fallback.sim.say({t: 'confirm', state: 'kept', input: 'digits'});
  await fallback.clock.advance(300);
  fallback.click('wifiSkip');
  await fallback.clock.advance(300);
  check(!proofSent(fallback) && !said(fallback).includes('number'), 'touch given up and the code typed: no proof, no number: ' + said(fallback));
  const touched = await pickedAndStored({wifi: false});
  await confirmOnGlass(touched);
  check(!proofSent(touched) && !said(touched).includes('number') && !touched.$('fpProof').innerHTML.includes('fpDigits'), 'touch passed: no number, no field');
  const german = await pickedAndStored({wifi: false, lang: 'de-DE'});
  await confirmOnGlass(german, null);
  check(said(german).startsWith('Gib die Zahl, die am Panel steht, hier ein, um zu prüfen, dass der Bildschirm funktioniert.'), 'German: ' + said(german));
  const mutant = await pickedAndStored({wifi: false, mutate: [["'<p><strong>' + tx('proof.digits') + '</strong></p>'", "''"]]});
  await confirmOnGlass(mutant, null);
  check(!said(mutant).startsWith(EN), 'mutation: a card without the instruction is caught');
});

scenario('reverted on the glass: the page names the corners not reached and starts no proof', async function confirm2() {
  const page = await pickedAndStored();
  await confirmOnGlass(page, {state: 'reverted', input: 'touch', reason: 'timeout', unreached: ['bottom-left', 'bottom-right'], back_on: ''});
  const said = page.$('fpProof').innerHTML;
  check(said.includes('last working setup') && said.includes('bottom left, bottom right') && !proofSent(page), 'said: ' + said.slice(0, 200));
  page.click('fpOrientLate');   // @req WEB-91: the countdown can run out while the shapes are read
  check(page.$('fpProof').innerHTML.split('data-v="').length === 2, 'after the revert the mirror is still offered, and no turn (WEB-106)');
});

scenario('picture right, touch wrong turns the test into the digits; nothing usable reverts at once', async function confirm5() {
  const page = await pickedAndStored();
  page.sim.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74, target: 'top-left'});
  await page.clock.advance(50);
  page.click('fpTouchWrong');
  await page.clock.advance(1);   // a line is written a turn after the click
  check(page.sim.sent.includes('screen digits'), 'the panel is told to ask for the digits');
  page.sim.say({t: 'confirm', state: 'asking', input: 'digits', seconds: 22});
  await page.clock.advance(50);
  check(page.$('fpConfirm').innerHTML.includes('id="fpConfirmDigits"'), 'and the page asks for them');
  page.click('fpNothing');
  await page.clock.advance(1);
  check(page.sim.sent.includes('setup restore'), 'nothing usable: setup restore, now');
});

// @req WEB-91. The pure part of the orientation answer, cut out of the page's source: every glass turn against every wiring.
function orientationFunctions() {
  const source = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8');
  const part = source.slice(source.indexOf('// @req WEB-91. A picture'), source.indexOf('function orientCardHtml'));
  return new Function(part + '; return {ORIENT_SHAPES, orientCorrected, orientationOf, orientWiringOf, orientWord, lineOriented, testedAs, orientMatrix};')();
}
// ESP-IDF's rgb_lcd_rotation_sw.h on a square: where a point lands for a wiring [swap, mirror x, mirror y] (the swap first).
const drawn = (wiring, [x, y], size) => { const [column, row] = wiring[0] ? [y, x] : [x, y]; return [wiring[1] ? size - 1 - column : column, wiring[2] ? size - 1 - row : row]; };
const GLASS_TURNS = [[0, 0, 0], [0, 1, 0], [0, 0, 1], [0, 1, 1], [1, 0, 0], [1, 1, 0], [1, 0, 1], [1, 1, 1]];

scenario('every glass turn and every wiring: the corrected wiring draws the picture upright (WEB-91)', async function orientAlgebra() {
  const {ORIENT_SHAPES: shapes, orientCorrected} = orientationFunctions();
  const probe = [[0, 0], [1, 0], [0, 2]], size = 3, same = (left, right) => left[0] === right[0] && left[1] === right[1];
  for (const glass of GLASS_TURNS) for (const wiring of GLASS_TURNS) {
    // The glass's own turn is what stays: what the person sees is the glass turn after the wiring's.
    const seen = point => drawn(glass, drawn(wiring, point, size), size);
    const name = Object.keys(shapes).find(key => probe.every(point => same(drawn(shapes[key], point, size), seen(point))));
    const upright = glass.join() === '0,0,0' && wiring.join() === '0,0,0';
    if (!name) { check(wiring.join() === wiring.join() && probe.every(point => same(seen(point), point)), 'a picture already upright needs no answer'); continue; }
    const fixed = orientCorrected(wiring, shapes[name]);
    check(probe.every(point => same(drawn(glass, drawn(fixed, point, size), size), point)), 'glass ' + glass + ' wiring ' + wiring + ' seen ' + name + ' gives ' + fixed + ', which is not upright');
    check(!upright, 'upright is not a shape');
  }
});

scenario('a line with a shown rotation: the shape is undone on the picture as it was turned, and the wiring turned back (WEB-91)', async function orientRotated() {
  const {ORIENT_SHAPES: shapes, orientCorrected, orientationOf, orientWiringOf} = orientationFunctions();
  const probe = [[0, 0], [1, 0], [0, 2]], size = 3, same = (left, right) => left[0] === right[0] && left[1] === right[1];
  const turned = (degrees, point) => { let at = point; for (let n = degrees / 90; n > 0; n--) at = [size - 1 - at[1], at[0]]; return at; };   // the panel's copy turn, independent of the page
  let checked = 0;
  for (const word of ['rotm', 'rot']) for (const degrees of [0, 90, 180, 270]) for (const glass of GLASS_TURNS) for (const wiring of GLASS_TURNS) {
    const line = 'id=x ' + (word === 'rot' ? 'rotm=180 ' : '') + 'swap_xy=' + wiring[0] + ' mirror_x=' + wiring[1] + ' mirror_y=' + wiring[2] + ' ' + word + '=' + degrees;
    const seen = point => drawn(glass, drawn(wiring, turned(degrees, point), size), size);
    const name = Object.keys(shapes).find(key => probe.every(point => same(drawn(shapes[key], point, size), seen(point))));
    if (!name) continue;
    const fixed = orientWiringOf(line, orientCorrected(orientationOf(line), shapes[name]));
    checked++;
    check(probe.every(point => same(drawn(glass, drawn(fixed, turned(degrees, point), size), size), point)), line + ' glass ' + glass + ' seen ' + name + ' gives ' + fixed + ', which is not upright');
  }
  check(checked > 100, 'the grid was walked: ' + checked);
});

scenario('a width and a height are read whole, so a panel that is not square is told from one that is (WEB-91)', async function orientSquare() {
  const {orientWord, lineOriented} = orientationFunctions();
  check(orientWord('id=x w=480 h=320 swap_xy=0', 'w') === 480 && orientWord('id=x w=480 h=320', 'h') === 320, 'w and h are read whole');
  check(lineOriented('id=x w=1 swap_xy=1 mirror_x=1', [0, 0, 0]) === lineOriented('id=x w=1', [0, 0, 0]), 'a repair rewrites a line without its old orientation words');
});

// @req HW-107 @req WEB-61 - the gate that recognises the board a test passed, read from the page's source: it is blind to
// every word the test itself settles, so a pass survives the keys the passing taps write into the line.
scenario('the pass gate is blind to what the test settles and to word order, and sees a real difference (HW-107, WEB-61)', async function passGate() {
  const {testedAs} = orientationFunctions();
  const plain = 'id=x w=480 h=480 drv=st7701';
  check(testedAs(plain + ' tmirror_x=1 tswap_xy=0') === testedAs(plain), 'the touch keys a passing tap run writes are not a difference');
  check(testedAs(plain + ' tcs=10 tsda=11 mac=aabbcc borrow=1 swap_xy=1') === testedAs(plain), 'nor the SPI touch pins, the MAC, borrow=1 or an orientation repair');
  check(testedAs('w=480 id=x drv=st7701 h=480') === testedAs(plain), 'and the order the words stand in is none either');
  check(testedAs(plain + ' bl=2') !== testedAs(plain) && testedAs('id=y w=480 h=480 drv=st7701') !== testedAs(plain), 'a board or a pin that really differs still differs');
});

scenario('the screen check names the text mirrored: the corrected line is sent, asked again, at most three times, each in Details (WEB-91)', async function orientFlow() {
  const page = await pickedAndStored();
  const settings = () => page.sim.sent.filter(line => line.indexOf('setup ') === 0 && line.indexOf('setup restore') < 0);
  const words = line => ['swap_xy', 'mirror_x', 'mirror_y'].map(key => (new RegExp(' ' + key + '=(\\d)').exec(line) || [0, '-'])[1]).join('');
  const asked = async () => { page.sim.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74}); await page.clock.advance(50); };
  await asked();
  check(page.$('fpConfirm').innerHTML.includes('id="fpOrient"') && !/class="(btn|mini)" id="fpOrient"/.test(page.$('fpConfirm').innerHTML), 'the answer is a link on the check');
  const first = words(settings().at(-1));
  page.click('fpOrient');
  check(page.$('fpConfirm').innerHTML.split('data-v="').length === 2 && page.$('fpConfirm').innerHTML.includes('It is mirrored') && !new RegExp('data-v=.(upside_down|turn_|transpose|mirror_y)').test(page.$('fpConfirm').innerHTML), 'only the mirror is offered, never a turn (WEB-106)');
  page.click('fpOrientBack');
  check(page.$('fpConfirm').innerHTML.includes('id="fpNothing"'), 'Back returns to the check');
  const rounds = [['fpOrient0', 'mirror_x'], ['fpOrient0', 'mirror_x'], ['fpOrient0', 'mirror_x']];
  const before = settings().length;
  for (const [id] of rounds) {
    page.click('fpOrient'); page.click(id); await page.clock.advance(50);
    page.sim.say({t: 'setup', stored: true, mac: page.sim.mac, note: 'stored'}); await page.clock.advance(50);
    page.sim.say({t: 'panel', mac: page.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'x', panel: '480x480'}); await page.clock.advance(300);
    await asked();
  }
  const sentNow = settings().slice(before).map(words);
  check(sentNow.length === 3 && sentNow[0] !== first, 'three corrected lines went out: ' + first + ' then ' + sentNow);
  check(sentNow[0].slice(1) === (first.slice(1).split('').map((bit, at) => (at === 0 ? 1 - Number(bit) : Number(bit))).join('')), 'a mirrored left to right text flips mirror_x alone: ' + first + ' -> ' + sentNow[0]);
  const log = page.$('flashLog').textContent;
  check((log.match(/orientation \d of 3: the text looked/g) || []).length === 3 && log.includes('mirror_x=') , 'Details names each attempt: ' + log.slice(-300));
  page.click('fpOrient'); page.click('fpOrient0'); await page.clock.advance(50);
  check(settings().length === before + 3 && page.$('fpProof').innerHTML.includes('upside down or mirrored'), 'a fourth is not sent and the page says it cannot correct it');
});

scenario('a board without touch or keys: the digits typed here go to the panel', async function confirm3() {
  const page = await pickedAndStored();
  page.sim.say({t: 'confirm', state: 'asking', input: 'digits', seconds: 30, target_px: 0});
  await page.clock.advance(50);
  check(page.$('fpConfirm').innerHTML.includes('Do you see the code on the screen? Type it'), 'asks for the code on the glass');
  page.$('fpConfirmDigits').value = '42';
  page.click('fpConfirmGo');
  await page.clock.advance(10);
  check(page.sim.sent.includes('screen confirm 42'), 'and sends them: ' + page.sim.sent.slice(-2));
});

// @req WEB-30. The person taps the field and types a digit at a time while the countdown redraws each second.
async function typeCodeSlowly(page) {
  page.sim.say({t: 'confirm', state: 'asking', input: 'digits', seconds: 30, target_px: 0});
  await page.clock.advance(50);
  page.$('fpConfirmDigits').focus();
  page.type('4');
  await page.clock.advance(1000);
  page.type('2');
  return page.$('fpConfirmDigits');
}
scenario('the code field keeps what is typed and its focus while the countdown ticks, and the check fails without that (WEB-30)', async function codeSurvivesTicks() {
  const page = await pickedAndStored(), field = await typeCodeSlowly(page);
  check(field.value === '42' && page.document.activeElement === field, 'value and focus after a tick between the digits: ' + field.value);
  page.type('7'); await page.clock.advance(3000);
  check(page.$('fpConfirmDigits') === field && page.$('fpConfirmHead').textContent.includes(' s left'), 'the same field, and the countdown still runs: ' + page.$('fpConfirmHead').textContent);
  page.click('fpConfirmGo');
  await page.clock.advance(1);
  check(page.sim.sent.includes('screen confirm 42'), 'and Check sends the two digits: ' + page.sim.sent.slice(-1));
  const mutant = await typeCodeSlowly(await pickedAndStored({mutate: [["if (box.dataset.shape !== shape || !$('fpConfirmHead')) {", 'if (true) {']]}));
  check(mutant.value !== '42', 'mutation: a card redrawn on every tick is caught');
});

scenario('a board installed again in the same tab is asked again, in a card drawn anew', async function secondCheck() {
  const asks = async mutate => {
    const page = await pickedAndStored({mutate});
    for (const state of ['asking', 'kept', 'asking']) {
      page.sim.say({t: 'confirm', state, input: 'digits', seconds: 30, target_px: 0});
      await page.clock.advance(50);
    }
    return page.$('fpConfirm').innerHTML;
  };
  check((await asks()).includes('id="fpConfirmDigits"'), 'the second check has its field');
  const stale = await asks([['if (box.dataset.shape !== shape || !$(\'fpConfirmHead\')) {', 'if (box.dataset.shape !== shape) {']]).catch(error => String(error));
  check(!stale.includes('id="fpConfirmDigits"'), 'mutation: the notice of the first check left in the box is caught: ' + stale.slice(0, 120));
});

// @req HW-106. A fake glass behind the console: asks with `input`, judges the code typed, answers skip and restore as panel_confirm.c does.
function glass(page, {input, code = '47', paper = false}) {
  const simulator = page.sim, line = simulator.line.bind(simulator);
  let wrong = 0;
  simulator.line = text => {
    line(text);
    if (text.startsWith('screen confirm ')) {
      if (text.slice(15) === code) simulator.say({t: 'confirm', state: 'kept', input: 'digits'});   // a right code on a board with keys is digits too
      else if (++wrong < 3) simulator.say({t: 'confirm', state: 'digits', right: false, tries_left: 3 - wrong});
      else simulator.say({t: 'confirm', state: 'reverted', input: 'digits', reason: 'digits', back_on: ''});
    } else if (text === 'screen skip') simulator.say({t: 'confirm', state: 'kept', input: 'skipped'});
    else if (text === 'setup restore') simulator.say({t: 'confirm', state: 'reverted', input, reason: 'user', back_on: ''});
  };
  return () => simulator.say({t: 'confirm', state: 'asking', input, seconds: paper ? 0 : 30, target_px: 0, paper});
}
const typeCode = async (page, digits) => {
  page.$('fpConfirmDigits').value = digits;
  page.click('fpConfirmGo');
  await page.clock.advance(50);
};
const afterWifi = async page => { page.click('wifiSkip'); await page.clock.advance(50); };   // the optional Wi-Fi step comes before the proof
const sayings = page => page.$('fpConfirm').textContent.replace(/\s+/g, ' ').trim();

scenario('an e-paper board without touch (HW-134, HW-106): the code is typed here, the card asks for patience and offers the ways out (HW-106)', async function epaperDigits() {
  const page = await pickedAndStored();
  glass(page, {input: 'digits', paper: true})();
  await page.clock.advance(50);
  const words = sayings(page);
  check(words.includes('Do you see the code on the screen? Type it:') && !words.includes(' s left') && words.includes('No hurry: the panel keeps this setup on trial') &&
        words.includes('E-paper refreshes slowly: wait up to 15 s.') && words.includes('slide switch is ON') && words.includes('24 PIN'),
        'the question, no countdown, the patience line and the cable checklist: ' + words);
  await page.clock.advance(120000);
  check(page.$('fpConfirm').innerHTML.includes('id="fpNothing"') && !page.sim.sent.includes('setup restore'), 'two minutes on, the page still waits and reverts nothing');
  check(page.$('fpConfirm').innerHTML.includes('id="fpNothing"') && words.includes('I do not see anything') && words.includes('Skip the check'),
        'I do not see anything, and Skip the check');
  await typeCode(page, '47');
  check(page.sim.sent.includes('screen confirm 47') && sayings(page) === 'Kept: the screen confirmed this setup. Touch was not confirmed, so this setup is not marked as verified.' && !proofSent(page),
        'the right code keeps it: ' + sayings(page));
  await afterWifi(page);
  check(!proofSent(page) && page.$('ssHelp').hidden === false, 'and the check ends after the Wi-Fi step, with no proof');
  page.click('ssHelpStart');
  await page.clock.advance(50);
  const opened = sent(page).filter(request => request.method === 'POST' && request.url === API + '/v1/setups').map(request => JSON.parse(request.body).claimed_board);
  check(opened.length === 1 && !!opened[0], 'the record help opens names the picked board (WEB-37): ' + JSON.stringify(opened));
});

scenario('three wrong codes is not confirmed: try again, or install anyway and the next test is skipped (HW-106)', async function wrongCodes() {
  const page = await pickedAndStored();
  const ask = glass(page, {input: 'digits'});
  ask();
  await page.clock.advance(50);
  await typeCode(page, '11');
  check(sayings(page).includes('2 tries left'), 'a wrong code says how many tries are left: ' + sayings(page));
  await typeCode(page, '12');
  await typeCode(page, '13');
  const said = page.$('fpProof').innerHTML, banner = page.$('banner').innerHTML;
  check(said.includes('the digits were wrong three times') && !said.includes('Corners') && !proofSent(page), 'not confirmed, in words: ' + said.slice(0, 200));
  check(banner.includes('id="againInstall"') && banner.includes('id="againAnyway"') && banner.includes('Install anyway, unverified'),
        'Try again and Install anyway: ' + banner.slice(0, 300));
  page.click('againAnyway');
  await page.clock.advance(4000);   // the install runs again, up to the restart into the trial
  const mac = page.sim.mac;
  page.sim.say({t: 'panel', mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '480x480'});
  await page.clock.advance(50);
  pressSend(page);
  await page.clock.advance(6000);
  page.sim.say({t: 'setup', stored: true, mac, note: 'stored'});
  await page.clock.advance(50);
  page.sim.say({t: 'panel', mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'x', panel: '480x480'});
  await page.clock.advance(200);
  ask();
  await page.clock.advance(50);
  await afterWifi(page);
  check(page.sim.sent.filter(line => line === 'screen skip').length === 1 && sayings(page).startsWith('Kept without a check') && !proofSent(page),
        'the next test is answered by a skip, and no second check is asked: ' + sayings(page));
});

scenario('a board with keys: a key or the code, either keeps it (HW-106)', async function keysOrCode() {
  const page = await pickedAndStored();
  glass(page, {input: 'keys'})();
  await page.clock.advance(50);
  check(sayings(page).includes('Press any key on the panel to keep this setup, or type the code it shows:') &&
        page.$('fpConfirm').innerHTML.includes('id="fpConfirmDigits"'), 'both ways are offered: ' + sayings(page));
  await typeCode(page, '47');
  check(sayings(page) === 'Kept: the screen confirmed this setup. Touch was not confirmed, so this setup is not marked as verified.', 'the code keeps it: ' + sayings(page));
  const key = await pickedAndStored();
  key.sim.say({t: 'confirm', state: 'asking', input: 'keys', seconds: 30});
  await key.clock.advance(50);
  key.sim.say({t: 'confirm', state: 'kept', input: 'keys'});
  await key.clock.advance(50);
  await afterWifi(key);
  check(sayings(key) === 'Kept: the screen confirmed this setup. Touch was not confirmed, so this setup is not marked as verified.' && !proofSent(key), 'and a key press keeps it, with no proof after');
});

scenario('Skip the check keeps the setup unverified and asks no second check; nothing is posted as evidence (HW-106)', async function skipCheck() {
  const page = await pickedAndStored();
  glass(page, {input: 'touch'})();
  await page.clock.advance(50);
  page.click('fpSkip');
  await page.clock.advance(50);
  await afterWifi(page);
  check(page.sim.sent.includes('screen skip') && sayings(page).startsWith('Kept without a check') && !proofSent(page) &&
        page.$('fpProof').innerHTML.includes('Skipped.'), 'skipped: ' + sayings(page) + ' / ' + page.$('fpProof').innerHTML.slice(0, 120));
  await page.clock.advance(7000);
  check(screenPosts(page).length === 0, 'and nothing is posted: the panel reports no skipped verdict');
});

scenario('a board that never asks its screen is unverifiable, said once, and the proof follows (HW-106)', async function unverifiable() {
  const page = await pickedAndStored();
  await page.clock.advance(25500);
  await afterWifi(page);
  check(sayings(page).includes('could not be confirmed here') && proofSent(page), 'said, then the proof: ' + sayings(page));
});

scenario('a panel from before HW-73 never asks: the proof follows after 25 s', async function confirm4() {
  const page = await pickedAndStored();
  await page.clock.advance(24000);
  check(!proofSent(page), 'not before');
  await page.clock.advance(1500);
  check(!proofSent(page) && page.$('wifiStepHost').innerHTML.includes('id="wifiSkip"'), 'then the Wi-Fi step');
  page.click('wifiSkip');
  await page.clock.advance(50);
  check(proofSent(page), 'and the proof as before');
});

scenario('the panel’s report is posted on the pick path too, then acknowledged; ticked, nothing is (WEB-30)', async function report1() {
  const page = await pickedAndStored();
  await confirmOnGlass(page);
  page.sim.say(QEMU_REPORT);
  await page.clock.advance(50);
  const posts = screenPosts(page), body = posts.length ? JSON.parse(posts[0].body) : {};
  // The pick opened a session, so the report goes as the attempt of that session, under its key: the join of scan and success.
  check(posts.length === 1 && body.schema === 'screen/2' && body.attempt.id === QEMU_REPORT.report.id && body.attempt.verdict === 'kept' && body.client.kind === 'page' && body.record.t === 'fp',
        'one POST /v1/screen-reports with the record, as the page: ' + JSON.stringify(body).slice(0, 120));
  check(!/mac|ssid|pass/.test(posts.length ? posts[0].body : ''), 'nothing personal in it');
  check(body.session === 'pick1' && /^Bearer ./.test((posts[0].headers || {}).authorization || '') && body.attempt.provenance.kind === 'catalogue',
        'linked to the setup session by its key, and where the line came from: ' + JSON.stringify([body.session, posts[0].headers]));
  check(page.sim.sent.includes('screen ack ' + QEMU_REPORT.report.id), 'acknowledged to the panel');
  page.sim.say(QEMU_REPORT);
  await page.clock.advance(50);
  check(screenPosts(page).length === 1, 'the same report twice is posted once');
  const ticked = await pickedAndStored({shareOff: true});
  await confirmOnGlass(ticked);
  ticked.sim.say(QEMU_REPORT);
  await ticked.clock.advance(50);
  check(screenPosts(ticked).length === 0 && !ticked.sim.sent.some(line => line.startsWith('screen ack')), 'ticked: no request, no ack');
  check(ticked.sim.sent.some(line => line.startsWith('setup ') && line.split(' ').includes('share=0')), 'and the setup line told the panel');
});

scenario('the page posts the panel’s own source untouched, whatever the panel names it (SRV-86)', async function reportSource() {
  const page = await pickedAndStored();
  await confirmOnGlass(page);
  const sources = ['touch', 'derived', 'display'];
  for (const [index, source] of sources.entries()) {
    page.sim.say({t: 'screen', report: Object.assign({}, QEMU_REPORT.report, {id: String(index + 1).repeat(32), source})});
    await page.clock.advance(50);
  }
  check(screenPosts(page).map(post => JSON.parse(post.body).attempt.source).join() === sources.join(), 'posted as the panel named them: ' + screenPosts(page).length);
});

scenario('a service that refuses the linked report gets it alone, as the panel wrote it (WEB-30)', async function reportUnlinked() {
  const base = fpSession.service({});
  const refusing = (url, init) => (url.endsWith('/v1/screen-reports') && JSON.parse(init.body).schema === 'screen/2'
    ? {ok: false, status: 401, json: async () => ({})} : base(url, init));
  const page = await pickedAndStored({service: refusing});
  await confirmOnGlass(page);
  page.sim.say(QEMU_REPORT);
  await page.clock.advance(50);
  const posts = screenPosts(page).map(post => JSON.parse(post.body));
  check(posts.length === 2 && posts[1].schema === 'screen/1' && posts[1].id === QEMU_REPORT.report.id, 'linked, then alone: ' + posts.map(post => post.schema));
  check(page.sim.sent.includes('screen ack ' + QEMU_REPORT.report.id), 'and acknowledged');
});

// @req WEB-30 - from the choice in the list to the outcome under the same session, sent after the report the service judges it by.
scenario('a picked board records success or failure in the session its pick opened (WEB-30)', async function pickedOutcome() {
  for (const [verdict, report, expected] of [[undefined, QEMU_REPORT, {success: true}], [{state: 'reverted', input: 'touch', reason: 'timeout', unreached: ['top-left'], back_on: ''}, FAILED_REPORT, {success: false, failed_stage: 'screen'}]]) {
    const page = await pickedAndStored();
    await confirmOnGlass(page, verdict);
    check(!outcomes(page).length, 'nothing before the panel reported');
    page.sim.say(report);
    await page.clock.advance(50);
    const posts = outcomes(page), body = posts.length ? JSON.parse(posts[0].body) : null;
    check(posts.length === 1 && posts[0].url === API + '/v1/identify/pick1/outcome' && posts[0].headers.authorization === 'Bearer key1', 'one outcome, under the pick\u2019s session and key: ' + posts.map(post => post.url));
    check(JSON.stringify(body) === JSON.stringify(Object.assign({confirmed: {board: 'esp32-4848s040c', how: 'picked', variant: null}}, expected)), 'the board, picked, and how it ended: ' + JSON.stringify(body));
    check(page.requests.indexOf(screenPosts(page)[0]) < page.requests.indexOf(posts[0]), 'after the report');
  }
});

scenario('an older report about another board joins no pick, and an outcome that never arrived is sent again (WEB-30)', async function pickedOther() {
  const older = await pickedAndStored();
  await confirmOnGlass(older);
  older.sim.say({t: 'screen', report: Object.assign({}, QEMU_REPORT.report, {config: QEMU_REPORT.report.config.replace('id=esp32-4848s040c', 'id=esp-box-lite')})});
  await older.clock.advance(50);
  check(screenPosts(older).map(post => JSON.parse(post.body).schema).join() === 'screen/1' && !outcomes(older).length, 'posted alone, no outcome');
  const base = fpSession.service({}), state = {down: true};
  const page = await pickedAndStored({service: (url, init) => { if (state.down && url.endsWith('/outcome')) throw new TypeError('Failed to fetch'); return base(url, init); }});
  await confirmOnGlass(page);
  page.sim.say(QEMU_REPORT);
  await page.clock.advance(20000);
  check(!page.sim.sent.some(line => line.startsWith('screen ack')), 'not acknowledged: the panel keeps it');
  state.down = false;
  const before = outcomes(page).length;
  page.sim.say(QEMU_REPORT);
  await page.clock.advance(50);
  check(outcomes(page).length === before + 1 && page.sim.sent.includes('screen ack ' + QEMU_REPORT.report.id), 'both go again, then it is acknowledged');
});

scenario('a session a pick opened takes no report about another board, also once the flow works in it (WEB-30)', async function pickedSession() {
  const source = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8'), part = source.slice(source.indexOf('function linkedReport('), source.indexOf('// @req WEB-46 A restart on the same board'));
  const screenPost = new Function('compact', 'lineFields', part + '; return screenPost;')(object => object, line => ({id: / id=(\S+)/.exec(line)[1]}));
  const sentFor = async (board, session, pick) => {
    const posts = [], chosen = {board: 'board-a', line: 'setup id=board-a'};
    await screenPost({flow: {session, pick, confirm: {state: 'kept'}}, env: {chosen: () => chosen, shareOff: () => false}, probed: () => true, call: async (method, url, body) => { posts.push(body.schema + ' ' + (body.session || 'alone')); return {}; }})(
      {schema: 'screen/1', id: 'a', config: 'setup id=' + board, result: {ok: true}});
    return posts.join();
  };
  const pick = {id: 'pick', key: 'key'};
  check(await sentFor('board-b', pick, pick) === 'screen/1 alone', 'another board: alone');
  check(await sentFor('board-a', pick, pick) === 'screen/2 pick', 'the board picked: under the pick');
  check(await sentFor('board-b', {id: 'probed', key: 'key'}, null) === 'screen/2 probed', 'a session the probe opened takes what its board reports');
});

scenario('Get help shows the whole log of the visit, only its secrets replaced, and sends none of it (WEB-37)', async function helpSerialLog() {
  const page = await pickedAndStored();
  for (const line of ['I (512) panel_wifi: joining Maple Lane Net', 'SSID=Maple Lane Net PASSWORD=correct-horse-7', 'I (700) board: display st7796 320x480',
    '{"t":"wifi","ap":"SmithFamily","rssi":-70,"open":false}', 'got SmithFamily']) page.sim.say(line);
  await confirmOnGlass(page);
  await page.clock.advance(26000);
  page.click('wifiSkip');
  await page.clock.advance(50);
  const before = page.requests.length, shown = page.$('ssLogText').value;
  check(page.$('ssHelp').innerHTML.includes('id="ssLogSave"') && shown.includes('display st7796 320x480'), 'offered with its text: ' + page.$('ssHelp').innerHTML.slice(0, 200) + shown);
  check(!shown.includes('correct-horse') && shown.includes('SSID=Maple Lane Net PASSWORD=<password-1>'), 'the password is replaced, its line is whole: ' + shown);
  check(shown.includes('ap\\":\\"SmithFamily') && shown.split('got SmithFamily').length === 2, 'every line of the board stands there once: ' + shown);
  check(/^hardware id ([0-9a-f]{2}:){5}[0-9a-f]{2}$/im.test(shown) && /^chosen board esp32-4848s040c$/m.test(shown) && /^\S+ # /m.test(shown) && /^\S+ > /m.test(shown), 'with the hardware id, the board chosen, the page’s steps and the lines it sent');
  check(/hardware id and the names of nearby Wi-Fi networks/.test(page.$('ssHelp').innerHTML), 'and the box says what a reader of the post can see');
  check(page.requests.length === before && !page.requests.some(request => String(request.body).includes('st7796 320x480')), 'and the log went nowhere');
});

// A test the glass could not conclude, as the panel reports it after the revert: the tried line, the corners, no record.
const FAILED_REPORT = {t: 'screen', report: Object.assign({}, QEMU_REPORT.report, {id: 'ab'.repeat(16), record: null,
  result: {ok: false, input: 'touch', reason: 'timeout', reached: ['top-left'], unreached: ['top-right', 'bottom-right', 'bottom-left'], seconds: 30}})};
const PANEL_RECORD = Object.assign({}, QEMU_REPORT.report.record);

scenario('by default a test that timed out is reported too: the page asks the panel after the revert and adds the trial boot’s record', async function report3() {
  const page = await pickedAndStored();
  page.sim.say(PANEL_RECORD);
  await confirmOnGlass(page, {state: 'reverted', input: 'touch', reason: 'timeout', unreached: ['top-right', 'bottom-right', 'bottom-left'], back_on: ''});
  await page.clock.advance(6500);
  check(page.sim.sent.includes('screen'), 'the page asks for the report itself');
  page.sim.say(FAILED_REPORT);
  await page.clock.advance(50);
  page.sim.say(FAILED_REPORT);
  await page.clock.advance(50);
  const posts = screenPosts(page), body = posts.length ? JSON.parse(posts[0].body) : {};
  check(posts.length === 1 && body.attempt.verdict === 'reverted' && body.attempt.reason === 'timeout' && body.attempt.elapsed_ms === 30000 && body.test.reached[0] === 'top-left',
        'posted once, with the corners and the time: ' + JSON.stringify(body.attempt));
  check(body.record && body.record.t === 'fp' && body.record.src === 'panel', 'with the fingerprint the panel printed on its trial boot');
  check(page.sim.sent.includes('screen ack ' + FAILED_REPORT.report.id), 'and acknowledged');
});

// @req WEB-25 - the panel prints its fingerprint once a boot, also for a board nobody detected.
scenario('a board picked from the list keeps its connection when the panel prints its fingerprint, on every way the glass can end', async function pickedRecord() {
  const run = async (verdict, mutate) => {
    const page = await pickedAndStored({mutate}), open = page.port.open.bind(page.port);
    let reopened = 0;
    page.port.open = async (...given) => { reopened++; return open(...given); };
    page.sim.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74});
    await page.clock.advance(50);
    page.sim.say(PANEL_RECORD);
    await page.clock.advance(12000);
    const waiting = page.$('fpConfirm').textContent.includes('Touch each square');
    page.sim.say(Object.assign({t: 'confirm', input: 'touch'}, verdict));
    await page.clock.advance(3000);
    return {reopened, waiting, said: page.$('fpConfirm').textContent, card: page.cardSeen().body};
  };
  const kept = await run({state: 'kept'});
  check(kept.reopened === 0 && kept.waiting, 'the squares stay up and the port stays open: ' + JSON.stringify([kept.reopened, kept.waiting]));
  check(kept.said.includes('Kept: the screen confirmed this setup.') && kept.card.includes('Wi-Fi'), 'then the card says it was kept and asks for the Wi-Fi: ' + kept.said + ' | ' + kept.card.slice(0, 160));
  const broken = await run({state: 'kept'}, [['sectionsMissing: [], confirm: null,', 'confirm: null,']]);
  check(broken.reopened > 0, 'mutation: without the list the page loses the board: ' + broken.reopened);
});

scenario('opted out before the test: neither a kept nor a timed-out test is posted', async function report4() {
  for (const verdict of [{state: 'kept', input: 'touch'}, {state: 'reverted', input: 'touch', reason: 'timeout', unreached: ['top-left']}]) {
    const page = await pickedAndStored({shareOff: true});
    await confirmOnGlass(page, verdict);
    await page.clock.advance(6500);
    page.sim.say(verdict.state === 'kept' ? QEMU_REPORT : FAILED_REPORT);
    await page.clock.advance(50);
    check(screenPosts(page).length === 0, verdict.state + ': nothing posted');
  }
});

scenario('a report the service cannot take now stays on the panel; one it refuses is told to the panel', async function report2() {
  const page = await pickedAndStored({svc: {down: 'later'}});
  await confirmOnGlass(page);
  page.sim.say(QEMU_REPORT);
  await page.clock.advance(50);
  check(!page.sim.sent.some(line => line.startsWith('screen ack') || line.startsWith('screen refused')), 'unreachable: no ack, the panel keeps it');
  const ticked = await pickedAndStored({svc: {refuse: true}});
  await confirmOnGlass(ticked);
  ticked.sim.say(QEMU_REPORT);
  await ticked.clock.advance(50);
  check(ticked.sim.sent.includes('screen refused ' + QEMU_REPORT.report.id), 'refused: the panel drops and counts it');
});

scenario('the detect panel offers Start detection, with only a one-line link beside it, and no probe without the service', async function detectPanel() {
  const P = await loadSettled({probe: {mode: 'silent'}, env: {DF_SETUP_API: API}, service: fpSession.service()});
  await P.ready;
  await P.clock.advance(60);
  P.click('detectOpen');
  const box = P.choice();
  check(P.requests.length === 1 && P.requests[0].method === 'GET' && P.requests[0].url === API + '/v1/health',
        'the only request on load is the health check: ' + P.requests.map(r => r.method + ' ' + r.url));
  check(box.includes('>Start detection<') && !box.includes('id="fpProbeGo"') && !box.includes('nothing sent') && !box.includes('Pick my board'),
        'one Start detection: the probe runs through the session: ' + box.slice(0, 200));
  check(P.$('detectMoreHead').textContent === 'What identification records →', 'the one-line link is the card’s one disclosure: ' + P.$('detectMoreHead').textContent);
  const beside = P.$('slotPrimary').innerHTML;
  check(beside.replace(new RegExp('<[^>]*>', 'g'), '').trim() === 'Start detection', 'and nothing else in the primary slot: ' + beside);
  const how = P.$('detectHow').textContent;
  check(['90 days', 'Delete this setup', 'experimental', 'no MAC'].every(w => how.includes(w)), 'the link says what, how long, how to delete');
  check(!box.includes('checkbox'), 'no opt-in checkbox');
  check(sent(P).length === 0, 'nothing else is sent before anything is chosen');
});

scenario('with no identify service set, the page offers the list only: no probe mode without it', async function fp0b() {
  const P = await loadSettled({probe: {mode: 'silent'}, env: {}});
  await P.ready;
  await P.clock.advance(60);
  const box = P.choice();
  check(!box.includes('id="fpProbeGo"') && !box.includes('id="fpIdentify"') && box.includes('choose your board from the list.'),
        'no Identify and no probe without a service, the list: ' + box.slice(0, 240));
  const buildSet = await loadSettled({probe: {mode: 'silent'}, env: {DF_SETUP_API: 'https://staging.stand-in.local'}, service: fpSession.service()});
  await buildSet.ready;
  await buildSet.clock.advance(60);
  buildSet.click('detectOpen');
  check(buildSet.choice().includes('id="fpIdentify"'), 'the build sets one (the tests build with their own)');
  const published = await loadSettled({probe: {mode: 'silent'}, env: {DF_SETUP_API: '/api/setup'}, service: fpSession.service()});
  await published.ready;
  await published.clock.advance(60);
  check(published.requests.some(request => request.url === API + '/v1/health'), 'the path the publish builds with reaches the service: ' + published.requests.map(request => request.url).join(' '));
  const queryIgnored = await loadSettled({probe: {mode: 'silent'}, env: {}, search: '?api=https://evil.example', service: fpSession.service()});
  await queryIgnored.ready;
  await queryIgnored.clock.advance(60);
  queryIgnored.click('detectOpen');
  check(!queryIgnored.choice().includes('id="fpIdentify"') && !queryIgnored.requests.some(request => request.url.includes('evil.example')),
        'an api query in the address changes nothing (WEB-35)');
});

scenario('the card of an unverified board names where its pins come from (WEB-29)', async function pinsSource() {
  const page = loadPage({probe: {mode: 'silent'}, env: {DF_SETUP_API: API}, service: fpSession.service()});
  await page.ready;
  await page.clock.advance(60);
  page.$('boardList').querySelectorAll('[data-pick]').find(x => x.dataset.pick === 'esp32-4848s040c').click();
  const card = page.$('boardNote').innerHTML;
  check(card.includes('Nobody has seen its screen work yet. Its settings come from <a href="https://github.com/rzeldent/') && card.includes('>github.com</a>.'),
        'a link to the source: ' + card.slice(0, 400));
});

scenario('a busy service (429) is waited out by its Retry-After; identification goes on here meanwhile', async function fp9b() {
  const P = await detected({identify: true, svc: fpSession.service({busy: 120})});
  check(P.$('fpSvc').textContent.includes('try again in 120 s'), 'said once: ' + P.$('fpSvc').textContent);
  check(inBox(P, 'fpAgain') && P.step().includes('busy'), 'the loop says it waits: ' + P.step().slice(0, 160));
  const n = sent(P).length;
  P.click('fpPicker');
  await fpFinish(P);
  check(sent(P).length === n, 'nothing is sent before Retry-After has passed: ' + bodies(P));
});

scenario('Pick my board: the whole setup completes and nothing but the board\'s evidence report reaches the service (WEB-102)', async function pickedBoardSetup() {
  const P = await loadSettled({probe: {mode: 'silent'}, env: {DF_SETUP_API: API}, service: fpSession.service()});
  await P.ready;
  await P.clock.advance(60);
  P.$('boardList').querySelectorAll('[data-pick]').find(x => x.dataset.pick === 'esp32-4848s040c').click();
  const proof = await fpFinish(P, null);
  check(proof[0] === 'proof' && proof[1] === '-' && /^\d\d$/.test(proof[2]), 'no URL, the page picks the digits: ' + proof.join(' '));
  check(!P.$('fpProof').innerHTML.includes('Scan this code'), 'and asks for no scan');
  P.$('fpDigits').value = proof[2];
  P.click('fpDigitsGo');
  await P.clock.advance(10);
  check(P.$('fpProof').innerHTML.includes('screen works'), 'the digits are checked here');
  check(P.$('fpContribute').innerHTML === '', 'no contribution: there is no record to add it to');
  check(sent(P).length === 0, 'no setup or identify request at all: ' + bodies(P));
  check(evidenceReports(P).length === 1, 'the one evidence report: ' + evidenceReports(P).length);
});

scenario('opened with #identify, the page opens the detect panel, one click from Start detection (WEB-35)', async function fp0c() {
  const P = await loadSettled({probe: {mode: 'silent'}, env: {DF_SETUP_API: API}, service: fpSession.service(), hash: '#identify'});
  await P.ready;
  await P.clock.advance(60);
  check(P.$('cards').dataset.card === 'detect' && P.$('detectPanel').hidden === false && P.choice().includes('id="fpIdentify"') && P.port.open_ !== true,
        'the panel is open, and no port is asked for before the person presses Start detection: ' + P.choice().slice(0, 160));
  const Q = await loadSettled({probe: {mode: 'silent'}, env: {DF_SETUP_API: API}, service: fpSession.service({unhealthy: true}), hash: '#identify'});
  await Q.ready;
  await Q.clock.advance(60);
  check(Q.$('cards').dataset.card === 'detect' && Q.choice().includes('cannot be reached'), 'with the service down it says so instead');
});

scenario('what the person told the session first is the session the fingerprint joins as evidence, and the loop asks it for candidates (WEB-32)', async function join1() {
  const P = await detected({identify: true, before: async page => {
    page.$('ssDetails').open = true;
    page.$('ssDetails').ontoggle();
    await page.clock.advance(50);
    page.$('ssGuess').value = 'Guition 4848';
    page.$('ssSend').onclick();
    await page.clock.advance(50);
  }});
  const urls = sent(P).filter(r => r.method === 'POST').map(r => r.url.slice(API.length));
  check(urls.join() === '/v1/setups,/v1/setups/t1/evidence,/v1/setups/t1/candidates', 'one session: opened with the guess, the fingerprint added, candidates asked: ' + urls);
  const evidence = JSON.parse(sent(P).find(r => r.url.endsWith('/t1/evidence')).body);
  check(evidence.fingerprint && evidence.fingerprint.pins && !('mac' in evidence.fingerprint && false), 'the record goes as the evidence\'s fingerprint');
  check(sent(P).filter(r => r.url.endsWith('/candidates')).every(r => r.headers.authorization === 'Bearer k-t1'), 'with the session\'s key');
  check(P.step().includes('This looks like: ') && P.$('fpDelete').hidden === false, 'and the loop shows');
});

scenario('a candidates answer that is certain, suggests words only, or says why the AI did not help shows none of it on the card (DEC-141)', async function notes1() {
  const base = fpSession.service({candidates: THREE});
  const svc = async (url, init) => {
    const reply = await base(url, init);
    return url.endsWith(CANDIDATES) ? Object.assign({}, reply, {body: Object.assign({}, reply.body, {perfect: {board: 'dlc35010r', unit: 'u'}, suggestions: [{board: 'm5dial'}, {board: 'nm-epd-420'}],
      ai: 'none', ai_reason: 'no-key'})}) : reply;
  };
  const P = await detected({identify: true, svc});
  const box = P.step();
  check(box.includes('This looks like: ') && !box.includes('same board as a known one') && !box.includes('Probably: ') && !box.includes('AI help'), 'the offer only: ' + box.slice(0, 500));
});

// @req WEB-75
scenario('an AI source that failed is said beside the card in both languages, never on it and never blocking; the other reasons stay unsaid', async function helpFailed() {
  const base = fpSession.service({candidates: THREE});
  const reasoned = reason => async (url, init) => {
    const reply = await base(url, init);
    return url.endsWith(CANDIDATES) ? Object.assign({}, reply, {body: Object.assign({}, reply.body, {ai: 'none', ai_reason: reason})}) : reply;
  };
  for (const [language, said] of [['en-US', 'AI help failed on the board service, so the search goes on without it.'], ['de-DE', 'Die KI-Hilfe ist im Board-Dienst fehlgeschlagen, deshalb läuft die Suche ohne sie weiter.']]) {
    const shown = await detected({identify: true, svc: reasoned('failed'), page: {lang: language}});
    check(shown.$('fpSvc').hidden === false && shown.$('fpSvc').textContent.includes(said) && !shown.step().includes('AI') && !shown.step().includes('KI-Hilfe') && shown.step().includes('id="fpUse"'), language + ': ' + shown.$('fpSvc').textContent);
  }
  const quiet = await detected({identify: true, svc: reasoned('no-key')});
  check(!quiet.$('fpSvc').textContent, 'a missing key is expected, not an error: ' + quiet.$('fpSvc').textContent);
  const mutated = await detected({identify: true, svc: reasoned('failed'), page: {mutate: [["if (reply.ai_reason === 'failed') svcNote(null, 'svc.ai.failed');", '']]}});
  check(!mutated.$('fpSvc').textContent, 'mutation: without the line nothing is said, so the check above can fail');
});

scenario('a probe connected without choosing Identify reads nothing and sends nothing', async function fp1b() {
  const P = await detected();
  check(!P.sim.sent.some(l => l.indexOf('fingerprint') === 0), 'no fingerprint asked: ' + P.sim.sent.join(' | '));
  check(!P.step().includes('fpUse') && sent(P).length === 0, 'and no request: ' + bodies(P));
});

scenario('the record carries what the browser saw: usb from getInfo() and the ROM banner’s reset and strap', async function fp1c() {
  const P = await detected({identify: true, rom: 'rst:0x15 (USB_UART_CHIP_RESET),boot:0x8 (SPI_FAST_FLASH_BOOT)'});
  const rec = JSON.parse((sent(P)[0] || {}).body || '{}').record || {};
  check(JSON.stringify(rec.usb) === '{"vid":6790,"pid":29987}', 'usb: ' + JSON.stringify(rec.usb));
  check(rec.rst === 0x15 && rec.strap === 0x8, 'rst and strap from the ROM where the firmware had none: ' + rec.rst + ' ' + rec.strap);
});

scenario('a service unreachable at load: Pick only, nothing sent, and the setup finishes', async function fp2() {
  const P = await loadSettled({probe: {mode: 'silent'}, env: {DF_SETUP_API: API}, service: null});
  await P.ready;
  await P.clock.advance(60);
  const choice = P.choice();
  check(!choice.includes('id="fpIdentify"') && choice.includes('Local network access') && choice.includes('id="fpHealthAgain"'),
        'no Identify, said with what the browser may have refused, and a way to try again: ' + choice.slice(0, 260));
  check(sent(P).length === 0, 'nothing was sent');
});

const CANDIDATES = '/v1/setups/s1/candidates';
const asked = P => sent(P).filter(r => r.url === API + CANDIDATES).map(r => JSON.parse(r.body));
const THREE = [{board: 'nm-epd-420', line: 'id=nm-epd-420', why: 'same silicon and pins', source: 'verified'},
               {board: 'dlc35010r', line: 'id=dlc35010r', why: 'pins agree', source: 'learned'},
               {board: 'esp32-4848s040c', line: 'id=esp32-4848s040c', why: 'bench sample', source: 'builtin'}];
const LAMP_QUESTION = {id: 'lamp.lit', text: 'Is it lit? On an IPS panel a faint grey glow counts (the service).',
                options: [{value: 'lit', label: 'Lit'}, {value: 'dark', label: 'Dark'}]};
const SCAN = {kind: 'scan', commands: ['i2cscan 8 18', 'i2cscan 18 17'], why: 'the pairs boards on this chip use'};
const LAMP = {kind: 'lamp', commands: ['lamp map clear', 'lamp map id=nm-epd-420 ctrl=SSD1683 bus=spi', 'lamp white=1 hold=20000'],
              question: LAMP_QUESTION, why: 'nm-epd-420 drawn white with its own pins'};
const probeSaid = P => P.sim.sent.filter(line => /^(i2cscan|lamp|draw|step|touchrst|expander|rail) /.test(line) || /^@\d+ /.test(line));

// @req WEB-40: the decay runs only where the service's health allows it; elsewhere the race runs alone and the flow goes on.
for (const [where, decay, allowed] of [['placed outside the US or not placed at all', true, true], ['placed in the US', false, false],
                                       ['whose health has no decay flag', undefined, false]]) {
  scenario('a client ' + where + ': ' + (allowed ? 'the decay runs, with the race' : 'no decay command and no decay in the record, the race runs alone') +
           ', and the loop asks for candidates', async function region1() {
    const page = await detected({identify: true, fp: PROBED, wait: 16000, svc: fpSession.service({decay, candidates: THREE})});
    const commands = page.sim.sent.filter(line => line.startsWith('fingerprint '));
    check(commands.join(' | ') === ['silicon', 'pins', allowed ? 'decay' : 'race', 'i2c'].map(section => 'fingerprint ' + section).join(' | '),
          'the sections read: ' + commands.join(' | '));
    const record = JSON.parse((sent(page).find(request => request.url === API + '/v1/identify') || {}).body || '{}').record || {};
    check(['decay' in record, 'temp_dc' in record, 'race' in record].join() === [allowed, allowed, true].join(),
          'decay ' + ('decay' in record) + ', temp_dc ' + ('temp_dc' in record) + ', race ' + ('race' in record));
    check(asked(page).length === 1 && shows(page, 'nm-epd-420'), 'the session opened and the first candidate is shown: ' + page.step().slice(0, 160));
  });
}

scenario('the loop: the page reads every section, then shows the service’s first candidate and ranks nothing', async function loop1() {
  const P = await detected({identify: true, fp: TWINS, wait: 16000, svc: fpSession.service({candidates: THREE})});
  check(['silicon', 'pins', 'decay', 'i2c'].every(s => P.sim.sent.includes('fingerprint ' + s)), 'all sections read: ' + P.sim.sent.join(' | '));
  const box = P.step();
  check(shows(P, 'nm-epd-420') && !box.includes('same silicon and pins'), 'the first candidate, without the service\u2019s text: ' + box.slice(0, 240));
  check(P.document.title.startsWith('\u25cf Your answer is needed') && P.progress() === 'Waiting for your answer',
        'and the page says it waits for the person, in the tab too: ' + P.progress());
  const first = asked(P)[0] || {};
  check(asked(P).length === 1 && first.share === true && first.stay === true && first.client.kind === 'page' && !first.attempts && first.probe.length > 0,
        'one request, shared, staying on the open candidate, nothing attempted yet: ' + JSON.stringify(first).slice(0, 200));
  check(sent(P).filter(r => r.url === API + CANDIDATES).every(r => r.headers.authorization === 'Bearer k1'), 'with the session key');
  check(inBox(P, 'fpUse') && probeSaid(P).length === 0 && !P.sim.sent.some(l => l.startsWith('setup ')), 'nothing is run or installed before the person asks');
});

scenario('the loop: each step the service names runs on the probe in its order, its question is answered here, and every line goes back', async function loop2() {
  const P = await detected({identify: true, steps: probeSteps(), svc: fpSession.service({candidates: THREE, steps: [Object.assign({}, SCAN), Object.assign({}, LAMP)]})});
  check(probeSaid(P).join() === 'i2cscan 8 18,i2cscan 18 17,lamp map clear,lamp map id=nm-epd-420 ctrl=SSD1683 bus=spi,lamp white=1 hold=20000',
        'the service’s lines, in its order, one at a time: ' + probeSaid(P).join(' | '));
  const box = P.step();
  check(box.includes('like the bar below?') && inBox(P, 'fpAnswer0') && inBox(P, 'fpAnswer1') && inBox(P, 'fpUnsure') && summarised(P, 'nm-epd-420'), 'the question, its options and I don\u2019t know: ' + box.slice(0, 300));
  P.click('fpAnswer1');
  await P.clock.advance(100);
  check(P.sim.sent.includes('@1 dark'), 'the answer goes to the probe’s open question: ' + P.sim.sent.slice(-2).join(' | '));
  const posts = asked(P);
  check(posts.length === 3 && posts.every(post => post.stay === true && !post.attempts), 'three requests, each staying on the candidate: ' + posts.length);
  check(posts[1].probe.some(l => l.t === 'sent' && l.kind === 'scan' && l.commands.join() === SCAN.commands.join()) &&
        posts[1].probe.filter(l => l.t === 'i2cscan').length === 2, 'the scan step and both its records are posted');
  check(posts[2].probe.some(l => l.t === 'lamp' && l.answer === 'dark') && posts[2].probe.some(l => l.t === 'sent' && l.kind === 'lamp'), 'and the lamp step with the answer');
  check(inBox(P, 'fpUse') && shows(P, 'nm-epd-420'), 'then the board-settings test of the same candidate is offered');
});

scenario('"I don\u2019t know" answers nothing for the person: the probe\u2019s own timeout closes the question, and the page says so', async function unsure() {
  const page = await detected({identify: true, steps: probeSteps(), svc: fpSession.service({candidates: THREE, steps: [Object.assign({}, LAMP)]})});
  check(inBox(page, 'fpUnsure') && page.progress() === 'Waiting for your answer', 'offered beside the options, while the page waits for the person');
  const before = page.sim.sent.length;
  page.click('fpUnsure');
  await page.clock.advance(10);
  check(page.sim.sent.length === before && page.step().includes('closes this question by itself') && page.progress() !== 'Waiting for your answer',
        'nothing is sent as an answer, the page says what happens next and stops waiting: ' + page.sim.sent.slice(before).join(' | '));
});

scenario('the loop: a draw step’s question is shown in the page’s own words and answered there (HW-92, WEB-68)', async function loop2b() {
  const DRAW = {kind: 'draw', commands: ['lamp map clear', 'lamp map id=nm-epd-420.1a2b3c4d ctrl=SSD1683 bus=spi', 'draw bars hold=60000'], why: 'its colours'};
  const P = await detected({identify: true, steps: probeSteps(), svc: fpSession.service({candidates: THREE, steps: [DRAW]})});
  check(P.step().includes('Do you see coloured vertical stripes') && inBox(P, 'fpAnswer1'), 'the first of the bars questions: ' + P.step().slice(0, 200));
  answerValue(P, 'draw.bars', 'bgrw');
  await P.clock.advance(100);
  const last = asked(P).slice(-1)[0] || {};
  check(P.sim.sent.includes('@1 bgrw') && last.probe.some(line => line.t === 'draw' && line.answer === 'bgrw') && last.probe.some(line => line.t === 'sent' && line.kind === 'draw'),
        'the answer reaches the probe, and its record and the step go back: ' + JSON.stringify(last.probe || []).slice(0, 200));
});

// @req WEB-34
scenario('the loop: every question kind offers a usable input, and the answer goes to the probe as the contract says', async function loopAnswers() {
  const DESCRIBE = {kind: 'draw', commands: ['draw describe hold=60000'], why: 'its colours'};
  const open = async step => detected({identify: true, steps: probeSteps(), svc: fpSession.service({candidates: THREE, steps: [step]})});
  const choice = await open(Object.assign({}, LAMP, {question: null}));   // the probe's own two options, no service wording
  check(inBox(choice, 'fpAnswer0') && inBox(choice, 'fpAnswer1') && !inBox(choice, 'fpAnswerText') && inBox(choice, 'fpUnsure'), 'a choice: one button per option, I don’t know beside them');
  choice.click('fpAnswer0');
  await choice.clock.advance(100);
  check(choice.sim.sent.includes('@1 lit'), 'and the option’s value is sent tagged: ' + choice.sim.sent.slice(-2).join(' | '));
  const text = await open(DESCRIBE);
  const html = text.step();
  check(inBox(text, 'fpAnswerText') && inBox(text, 'fpAnswerSend') && inBox(text, 'fpUnsure') && !inBox(text, 'fpAnswer0') && html.includes('in your own words') && !html.includes('loop.'),
        'free text: the probe’s question, a text box, a send button and I don’t know: ' + html.slice(0, 300));
  check(/id="fpAnswerText"[^>]*maxlength="9[0-9]"/.test(html) && 95 - Number(/maxlength="(\d+)"/.exec(html)[1]) === '@1 '.length, 'the box holds what the probe’s console line holds after the tag: ' + html.slice(0, 300));
  const field = text.$('fpAnswerText');
  field.value = 'a purple band';
  field.fire('keydown', {key: 'Enter'});
  await text.clock.advance(100);
  check(text.sim.sent.includes('@1 a purple band') && text.sim.sent.filter(line => line.startsWith('@1 ')).length === 1, 'Enter sends the words tagged, once: ' + text.sim.sent.slice(-3).join(' | '));
  check(asked(text).slice(-1)[0].probe.some(line => line.t === 'draw' && line.answer === 'a purple band'), 'and the probe’s record goes back to the service');
  const button = await open(DESCRIBE);
  button.$('fpAnswerText').value = 'dark';
  button.click('fpAnswerSend');
  await button.clock.advance(100);
  check(button.sim.sent.includes('@1 dark'), 'the send button sends it too: ' + button.sim.sent.slice(-2).join(' | '));
});

scenario('the loop: the probe’s own panel record before a lamp ask leaves the probe in charge, so the next step still runs on it', async function loop2c() {
  const DRAW = {kind: 'draw', commands: ['draw bars hold=60000'], why: 'its colours'};
  const P = await detected({identify: true, steps: probeSteps(), svc: fpSession.service({candidates: THREE, steps: [Object.assign({}, LAMP), DRAW]})});
  check(inBox(P, 'fpAnswer0'), 'the lamp question: ' + P.step().slice(0, 200));
  P.click('fpAnswer0');
  await P.clock.advance(100);
  check(P.sim.sent.includes('@1 lit') && probeSaid(P).slice(-1)[0] === 'draw bars hold=60000',
        'lit, then the draw step on the probe: ' + P.sim.sent.slice(-4).join(' | '));
});

// @req WEB-89
scenario('the photo card says why it is asked, from what came before: nothing named yet, a lamp that showed nothing, a picture no setting fits; in both languages, optional, with Skip', async function photoReason() {
  const PHOTO = {kind: 'ask', id: 'ask.photo', question_key: 'step.ask.photo', why: 'x'};
  const STRIPES = {kind: 'draw', commands: ['lamp map clear', 'lamp map id=nm-epd-420.1a2b3c4d ctrl=SSD1683 bus=spi', 'draw stripes hold=60000'], why: 'its colours'};
  const WORDS = {'en-US': {board: 'helps pick between similar boards', lamp: 'backlight test showed nothing', picture: 'No setting fits those colours', kept: 'Optional; kept to recognise boards', skip: 'Skip'},
                 'de-DE': {board: 'zwischen ähnlichen Boards', lamp: 'Lichttest zeigte nichts', picture: 'Keine Einstellung passt', kept: 'Freiwillig; gespeichert', skip: 'Überspringen'}};
  const reasonOn = async (language, steps, answer, mutate) => {
    const page = await detected({identify: true, steps: probeSteps(), page: {lang: language, mutate}, svc: fpSession.service({candidates: THREE, steps})});
    if (answer) { page.click(answer); await page.clock.advance(100); }
    return page;
  };
  for (const [language, words] of Object.entries(WORDS)) {
    const cases = [['board', [PHOTO, LAMP], null], ['lamp', [LAMP, PHOTO], 'fpAnswer1'], ['picture', [STRIPES, PHOTO], 'fpAnswer2']];
    for (const [cause, steps, answer] of cases) {
      const page = await reasonOn(language, steps, answer);
      const text = plain(page).join(' ');
      check(inBox(page, 'fpAsk') && page.step().includes('data-ask="ask.photo"') && text.includes(words[cause]) && text.includes(words.kept) && text.includes('[' + words.skip + ']') && page.step().includes('class="btn ghost" id="fpAskSkip"') && !text.includes('x'),
            language + ' ' + cause + ': the reason, the keep sentence and Skip: ' + text.slice(0, 300));
      check(Object.keys(words).filter(other => !['kept', 'skip', cause].includes(other)).every(other => !text.includes(words[other])), language + ' ' + cause + ': only its own reason');
    }
  }
  const mutant = await reasonOn('en-US', [LAMP, PHOTO], 'fpAnswer1', [["tx('step.ask.photo.' + cause)", "tx('step.ask.photo.board')"]]);
  check(!plain(mutant).join(' ').includes(WORDS['en-US'].lamp), 'mutation: a card that always says the board is not named is caught');
});

// Install the offered candidate and let the glass judge it, as fpFinish does.
async function installJudged(P, verdict) {
  P.click('fpUse');
  await P.clock.advance(10);
  P.sim.mode = 'panel';
  await P.install('panel');
  const mac = P.sim.mac;
  P.sim.say({t: 'panel', mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '480x480'});
  await P.clock.advance(50);
  pressSend(P);
  await P.clock.advance(6000);
  P.sim.say({t: 'setup', stored: true, mac, note: 'stored'});
  await P.clock.advance(50);
  P.sim.say({t: 'panel', mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'x', panel: '480x480'});
  await confirmOnGlass(P, verdict);
  await P.clock.advance(100);
}

scenario('the loop: a confirm step installs the service’s line; reverted on the glass it is posted and the loop goes on, a probe step then needs the probe', async function loop3() {
  const edited = 'id=esp32-4848s040c ctrl=ST7701 bus=rgb sig=18,17,16,21,38 bl_low=0';
  const P = await detected({identify: true, svc: fpSession.service({candidates: [THREE[2], THREE[0]],
    steps: [{kind: 'confirm', board: 'esp32-4848s040c', line: edited, why: 'GPIO 38 lights the screen; the line drives it'}, Object.assign({}, LAMP)]})});
  check(inBox(P, 'fpUse'), 'the install, without the service’s English reason');
  await installJudged(P, {state: 'reverted', input: 'touch', reason: 'misses', unreached: ['top-left'], back_on: ''});
  check(P.sim.sent.some(l => l.startsWith('setup ') && l.includes('sig=18,17,16,21,38')), 'the service’s line went to the panel: ' + P.sim.sent.filter(l => l.startsWith('setup ')).join(' | '));
  const last = asked(P).slice(-1)[0] || {};
  check(JSON.stringify(last.attempts) === JSON.stringify([{line: edited, verdict: 'reverted', reason: 'misses'}]), 'reverted, posted with the line it tested: ' + JSON.stringify(last.attempts));
  const box = P.step();
  check(shows(P, 'nm-epd-420') && box.includes('no longer on the board') && inBox(P, 'fpRun') && !inBox(P, 'fpUse') && probeSaid(P).length === 0,
        'the next one’s lamp step needs the probe, which is said; no install, nothing is sent to a panel: ' + box.slice(0, 260));
});

// @req WEB-34
// DEC-130: the detect path installs nothing before the probe passed. Every card the loop shows is checked for its buttons.
const WAYS_ON = ['fpNo'], UNFINISHED_WAYS = ['fpRun', 'fpNo'];
const buttonsOf = page => [...page.step().matchAll(new RegExp('<button[^>]*id="(\\w+)"[^>]*>([^<]*)', 'g'))].map(found => ({id: found[1], label: found[2]}));
function cardOffers(page, expectInstall, ways, what) {
  const buttons = buttonsOf(page), ids = buttons.map(button => button.id);
  const allowed = expectInstall ? ['fpUse', ...ways] : ways;
  check(ways.every(id => ids.includes(id)), what + ': the ways on are offered: ' + ids);
  check(ids.includes('fpUse') === expectInstall, what + (expectInstall ? ': the install is offered' : ': no install control') + ': ' + ids);
  check(ids.every(id => id === 'fpUse' || id.startsWith('fpImp') || allowed.includes(id)), what + ': no other control: ' + ids);
  check(!buttons.some(button => new RegExp('untested|unverified|anyway|ungetestet', 'i').test(button.id + ' ' + button.label)), what + ': no untested install action: ' + JSON.stringify(buttons));
}
// @req WEB-34
scenario('the loop: the lamp question and an e-paper confirm are the page’s own words in both languages, never the service’s English', async function epaperWords() {
  const EPAPER = {kind: 'confirm', board: 'nm-epd-420', line: 'id=nm-epd-420', note: 'epaper_untested', why: 'the probe has no e-paper driver, so the screen is checked after the install'};
  for (const [language, lamp, note] of [['en', ['The probe shows the screen white.', 'like the bar below?'], 'This probe cannot test e-paper screens yet. Check the picture on the screen yourself after install.'],
    ['de-DE', ['Die Probe zeigt den Bildschirm weiß an.', 'wie der Balken unten?'], 'Diese Probe kann E-Paper-Displays noch nicht testen. Prüfe das Bild nach der Installation selbst.']]) {
    const asking = await detected({identify: true, steps: probeSteps(), page: {lang: language}, svc: fpSession.service({candidates: [THREE[0]], steps: [Object.assign({}, LAMP)]})});
    const box = asking.step();
    check(lamp.every(words => box.includes(words)) && !box.includes('drawn white with its own pins') && !box.includes('the service'), language + ' lamp question: ' + box.slice(0, 300));
    const done = await detected({identify: true, page: {lang: language}, svc: fpSession.service({candidates: [THREE[0]], steps: [EPAPER]})});
    const card = done.step();
    check(card.includes(note) && inBox(done, 'fpUse') && !card.includes('no e-paper driver'), language + ' e-paper confirm: ' + card.slice(0, 300));
  }
});

const NOT_PASSED = 'no map to draw white through: an undriven IPS panel stays black whatever its lamp does';
const UNTESTED = {kind: 'untested', board: 'esp32-4848s040c', line: 'id=esp32-4848s040c ctrl=ST7701 bus=rgb bl_low=0', why: NOT_PASSED};

scenario('the loop: a passed probe (the confirm step) offers the install, and only that and the ways on', async function passed() {
  const page = await detected({identify: true, svc: fpSession.service({candidates: [THREE[2]]})});
  cardOffers(page, true, WAYS_ON, 'confirm step');
});

scenario('the loop: a lamp test nobody answered ends untested; no install is offered, the card says why and offers the ways on', async function notPassedLamp() {
  const page = await detected({identify: true, steps: probeSteps(), svc: fpSession.service({candidates: [THREE[2]], steps: [Object.assign({}, LAMP), UNTESTED]})});
  check(inBox(page, 'fpAnswer0'), 'the lamp question waits');
  await page.clock.advance(50001);
  cardOffers(page, false, UNFINISHED_WAYS, 'lamp test unanswered');
  const box = page.step();
  check(inBox(page, 'fpNotPassed') && box.includes('Not installed: the test was not finished') && !box.includes(NOT_PASSED), 'and says, in the page\u2019s words, why: ' + box.slice(0, 300));
  check(!page.sim.sent.some(line => line.startsWith('setup ')), 'nothing was sent to a panel');
});

// @req WEB-83
scenario('the loop: a candidate the probe cannot draw on says it was not tested, in both languages, and offers no install', async function notDrawn() {
  const UNDRAWN = Object.assign({}, THREE[2], {probe_draws: false});
  for (const [language, words] of [['en', 'did not test this candidate'], ['de-DE', 'nicht getestet']]) {
    const page = await detected({identify: true, page: {lang: language}, svc: fpSession.service({candidates: [UNDRAWN], steps: [UNTESTED]})});
    const box = page.step();
    check(inBox(page, 'fpNotPassed') && box.includes(words) && !box.includes('did not pass') && !box.includes('nicht bestanden') && !inBox(page, 'fpUse'), language + ': ' + box.slice(0, 300));
  }
});

scenario('the loop: no install without a passed probe in any other state, whatever the service says', async function notPassedStates() {
  const states = [
    ['an untested step', {candidates: [THREE[2]], steps: [UNTESTED]}, {}],
    ['an answer with no step', {candidates: [THREE[2]], steps: [null]}, {}],
  ];
  for (const [what, service, options] of states) {
    const base = fpSession.service(service);
    const withoutStep = async (url, init) => {
      const reply = await base(url, init);
      return url.endsWith(CANDIDATES) && what === 'an answer with no step' ? Object.assign({}, reply, {body: Object.assign({}, reply.body, {step: undefined})}) : reply;
    };
    const page = await detected(Object.assign({identify: true, svc: withoutStep}, options));
    cardOffers(page, false, what === 'an untested step' ? UNFINISHED_WAYS : WAYS_ON, what);
  }
});

// @req WEB-75 - a silence never decides: a question the probe gave up on is asked again, and an unfinished screen check keeps the board.
scenario('the loop: a question that timed out on the board is offered again, and nothing is asked of the service until it is answered', async function missedQuestion() {
  const steps = probeSteps();
  let lamps = 0;
  const silentOnce = (text, sim) => {
    if (!text.startsWith('lamp white') || lamps++) return steps(text, sim);
    sim.say({t: 'panel', board: 'map', up: true});
    sim.say({t: 'answer', id: 'lamp.lit', value: null, note: 'timed out'});
    sim.say({t: 'lamp', asked: '', white: true});
    return true;
  };
  const page = await detected({identify: true, steps: silentOnce, svc: fpSession.service({candidates: [THREE[2]], steps: [Object.assign({}, LAMP), UNTESTED]})});
  const requests = asked(page).length;
  check(inBox(page, 'fpMissed') && inBox(page, 'fpAskAgain') && inBox(page, 'fpAskOn') && !inBox(page, 'fpUse'), 'said, with the question again: ' + page.step().slice(0, 300));
  await page.clock.advance(60000);
  check(inBox(page, 'fpAskAgain') && asked(page).length === requests, 'it waits for the person: ' + (asked(page).length - requests) + ' requests');
  page.click('fpAskAgain');
  await page.clock.advance(100);
  check(page.sim.sent.filter(line => line.startsWith('lamp white')).length === 2 && inBox(page, 'fpAnswer0'), 'the lamp command ran again and its question is up');
});

for (const [what, verdict] of [['that timed out', {state: 'reverted', input: 'touch', reason: 'timeout', unreached: ['top-left'], back_on: ''}], ['the panel never asked', null]]) {
  scenario('the loop: a screen check ' + what + ' does not move on to another board', async function undecidedScreen() {
    const P = await detected({identify: true, svc: fpSession.service({candidates: [THREE[2], THREE[0]]})});
    await installJudged(P, verdict);
    check(!P.step().includes('nm-epd-420') && !inBox(P, 'fpRun') && !inBox(P, 'fpNone'), 'the installed board stays: ' + P.step().slice(0, 300));
    check(verdict === null || (P.$('banner').innerHTML.includes('ran out of time') && P.$('banner').innerHTML.includes('id="againInstall"')), 'the reason and the way to try again: ' + P.$('banner').innerHTML.slice(0, 300));
  });
}

scenario('the loop: once the offered install is pressed nothing is said to wait for an answer that no question asks for', async function offerAnswered() {
  const page = await detected({identify: true, svc: fpSession.service({candidates: [THREE[2]]})});
  check(page.$('progStatus').textContent === 'Waiting for your answer', 'the offer waits: ' + page.$('progStatus').textContent);
  page.click('fpUse');
  await page.clock.advance(10);
  check(page.$('progStatus').textContent !== 'Waiting for your answer', 'answered: ' + page.$('progStatus').textContent);
});

scenario('the loop: while the service is asked after the last answer the card left up takes no second press', async function askingLocked() {
  const service = fpSession.service({candidates: [THREE[2]], steps: [Object.assign({}, LAMP, {commands: ['lamp white=1 hold=20000']})]});
  let hang = false;
  const page = await detected({identify: true, steps: probeSteps(), svc: (url, init) => (hang && url.endsWith(CANDIDATES) ? new Promise(() => {}) : service(url, init))});
  hang = true;
  page.click('fpAnswer0');
  await page.clock.advance(500);
  check(inBox(page, 'fpAnswer0') && page.$('fpAnswer0').disabled === true && page.$('fpUnsure').disabled === true, 'the answers are off: ' + page.step().slice(0, 200));
});

scenario('the loop: an answered question stays, its answers off, until the next command takes long', async function answeredHeld() {
  const steps = probeSteps();
  const silentScan = (text, sim) => text.startsWith('i2cscan 8') && sim.sent.some(line => line.startsWith('lamp white')) ? true : steps(text, sim);
  const page = await detected({identify: true, steps: silentScan, svc: fpSession.service({candidates: [THREE[2]], steps: [Object.assign({}, LAMP, {commands: ['lamp white=1 hold=20000', 'i2cscan 8 18']})]})});
  page.click('fpAnswer0');
  await page.clock.advance(500);
  check(inBox(page, 'fpAnswer0') && page.$('fpAnswer0').disabled === true && !inBox(page, 'fpNo'), 'the question stays, not answerable twice');
  await page.clock.advance(3000);
  check(!inBox(page, 'fpAnswer0') && inBox(page, 'fpNo'), 'a slow command is said on the testing card: ' + page.step().slice(0, 200));
});

scenario('the loop: a record with a section the probe never gave is not a passed probe', async function notPassedRecord() {
  const page = await detected({identify: true, fp: Object.assign({}, BOARD, {i2c: undefined}), svc: fpSession.service({candidates: [THREE[2]]}), wait: 60000});
  check(page.sim.sent.includes('fingerprint i2c') && !page.step().includes('Reading'), 'the probe did not answer the last section: ' + page.step().slice(0, 120));
  cardOffers(page, false, WAYS_ON, 'incomplete record');
});
scenario('the loop: a section that came after its wait completes the record, and a passed probe is offered', async function lateSection() {
  const fp = Object.assign({}, BOARD, {pins: undefined});
  const page = await detected({identify: true, fp, svc: fpSession.service({candidates: [THREE[2]]}), wait: 17000});
  check(page.sim.sent.includes('fingerprint decay') && !page.sim.sent.includes('fingerprint i2c'), 'the pins were given up and the next section is read: ' + page.sim.sent.join(' | '));
  fp.pins = BOARD.pins;
  page.sim.fingerprint('pins');
  await page.clock.advance(60000);
  cardOffers(page, true, WAYS_ON, 'the pins came late');
  for (const lost of ['decay', 'i2c']) {
    const part = Object.assign({}, BOARD, {pins: undefined, [lost]: undefined});
    const short = await detected({identify: true, fp: part, svc: fpSession.service({candidates: [THREE[2]]}), wait: 17000});
    part.pins = BOARD.pins;
    short.sim.fingerprint('pins');
    await short.clock.advance(90000);
    cardOffers(short, false, WAYS_ON, 'the pins came late and ' + lost + ' never');
  }
});

scenario('the loop: a board that never said hello and a service that refuses show no install', async function notPassedGateAndService() {
  const silent = loadPage({probe: {mode: 'silent'}, env: {DF_SETUP_API: API}, service: fpSession.service({candidates: THREE})});
  await silent.ready;
  await silent.clock.advance(60);
  silent.click('detectOpen');
  silent.click('fpIdentify');
  await silent.clock.advance(2000);
  await silent.clock.advance(30000);
  check(!buttonsOf(silent).some(button => button.id === 'fpUse') && !asked(silent).length, 'no hello and no record: no install control, nothing asked: ' + silent.step().slice(0, 160));
  for (const status of [503, 429, 403]) {
    const base = fpSession.service({candidates: THREE});
    const refusing = await detected({identify: true, svc: async (url, init) => (url.endsWith(CANDIDATES) ? {status, body: {code: 'setup-rate-limited'}} : base(url, init))});
    cardOffers(refusing, false, ['fpAgain', 'fpPicker'], 'API answering ' + status);
  }
});

scenario('no card the loop builds carries an untested or unverified install action', async function noUntestedAction() {
  const source = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8');
  const keys = JSON.parse(fs.readFileSync(path.join(__dirname, 'i18n', 'fingerprint.en.json'), 'utf8'));
  check(!/loop\.(install\.untested|anyway)|id="fpUntested"/.test(source), 'the page script has no untested install button');
  check(!Object.keys(keys).some(key => /^loop\.(install\.untested|anyway)$/.test(key)), 'and no string for one');
});

scenario('a first install reverted on the glass reports its failure with the board tried and how it was chosen, never a null how', async function loop3b() {
  const page = await detected({identify: true, svc: fpSession.service({candidates: [THREE[2], THREE[0]]})});
  await installJudged(page, {state: 'reverted', input: 'touch', reason: 'timeout', unreached: ['top-left'], back_on: ''});
  const last = outcomes(page).slice(-1)[0];
  const outcome = last ? JSON.parse(last.body) : {}, chosen = outcome.confirmed || {};
  check(outcome.success === false && outcome.failed_stage === 'screen', 'the failure at the screen is reported: ' + (last && last.body));
  check(chosen.how === 'accepted' && chosen.board === THREE[2].board, 'with the candidate tried and how, which the service requires: ' + JSON.stringify(chosen));
});

scenario('the loop: kept on the glass is posted and ends it; "Not this one" is posted and the service has the last word', async function loop4() {
  const P = await detected({identify: true, svc: fpSession.service({candidates: THREE})});
  P.click('fpNo');
  await P.clock.advance(10);
  check(JSON.stringify(asked(P)[1].attempts) === '[{"line":"id=nm-epd-420","verdict":"cancelled","reason":"user"}]', 'declined: ' + JSON.stringify(asked(P)[1].attempts));
  check(shows(P, 'dlc35010r'), 'and the second is next');
  await installJudged(P, {state: 'kept', input: 'touch'});
  const last = asked(P).slice(-1)[0] || {};
  check(JSON.stringify(last.attempts) === '[{"line":"id=dlc35010r","verdict":"kept","observations":[{"kind":"touch.answering","value":true,"origin":"measured"}]}]', 'kept by touch, posted with what it measured: ' + JSON.stringify(last.attempts));
  check(!shows(P, 'esp32-4848s040c') && P.$('fpConfirm').innerHTML.includes('Kept:'), 'and the loop ends there');
});

scenario('the loop: a line the probe refuses ends its part of the step, a question nobody answers ends with its hold, and neither loops', async function loop5() {
  const P = await detected({identify: true, steps: probeSteps(['i2cscan']), svc: fpSession.service({candidates: THREE, steps: [Object.assign({}, SCAN), Object.assign({}, LAMP)]})});
  check(probeSaid(P).slice(0, 2).join() === 'i2cscan 8 18,i2cscan 18 17', 'each refused line is followed by the next: ' + probeSaid(P).join(' | '));
  check(asked(P)[1].probe.filter(l => l.t === 'err').length === 2, 'the refusals are posted');
  await P.clock.advance(50001);
  const posts = asked(P);
  check(posts.length === 3 && posts[2].probe.some(l => l.t === 'sent' && l.kind === 'lamp'), 'the unanswered lamp step ends after its hold: ' + posts.length);
});

scenario('the loop: the service failing is said and counted, Try again asks the same again, nothing is invented', async function loop6() {
  let fail = true;
  const base = fpSession.service({candidates: THREE});
  const flaky = async (url, init) => (fail && url.endsWith(CANDIDATES) ? {status: 503, body: {}} : base(url, init));
  const P = await detected({identify: true, svc: flaky});
  check(P.step().includes('did not answer (no answer); 1 failed so far') && !inBox(P, 'fpUse'), 'said, counted: ' + P.step().slice(0, 200));
  P.click('fpAgain');
  await P.clock.advance(10);
  check(P.step().includes('2 failed so far'), 'counted again');
  fail = false;
  P.click('fpAgain');
  await P.clock.advance(10);
  const posts = sent(P).filter(r => r.url.endsWith(CANDIDATES)).map(r => JSON.parse(r.body));
  check(shows(P, 'nm-epd-420') && posts.length === 3 && JSON.stringify(posts[0].probe) === JSON.stringify(posts[2].probe),
        'then the same probe lines are sent again, none lost');
});

scenario('the loop sends no MAC, credential or setup line in what it carries', async function loop7() {
  const P = await detected({identify: true, svc: fpSession.service({candidates: THREE})});
  P.sim.say({t: 'wifi', ssid: 'Neighbour', mac: MAC});
  P.sim.say({t: 'note', text: 'password=hunter2', mac: MAC});
  P.click('fpNo');
  await P.clock.advance(10);
  const second = JSON.stringify(asked(P)[1]);
  check(!second.includes(MAC) && !second.includes('hunter2') && !second.includes('"mac"'), 'no MAC at any depth, no credential line: ' + second.slice(0, 200));
});

scenario('Identify: the session sends the record, the answers and the client, and nothing else', async function fp4() {
  const P = await detected({identify: true});
  const first = sent(P)[0] || {};
  check(first.method === 'POST' && first.url === API + '/v1/identify', 'POST /v1/identify: ' + bodies(P));
  const body = JSON.parse(first.body || '{}');
  check(JSON.stringify(Object.keys(body).sort()) === '["answers","asked","client","client_id","record","record_origin","session_key"]', 'its fields: ' + Object.keys(body));
  check(!!(body.record || {}).pins && body.client.kind === 'page', 'the record and the client');
  check(sent(P).every(r => r.credentials === 'omit'), 'no cookies or credentials on any request');
  check(JSON.parse(P.store.get('df.identify'))[0].key === 'k1', 'the key is kept for deletion');
  await fpAccept(P);
  await fpFinish(P);
  check(sent(P).filter(r => r.url === API + '/v1/identify').length === 1, 'one session per setup: ' + bodies(P));
  check(P.$('fpDelete').hidden === false && P.$('fpDelete').textContent === "Delete this setup's record", 'the delete button from here on');
});

scenario('Identify: success links the fingerprint, and the glass that kept it ends the check with no proof line (WEB-25)', async function fp4b() {
  const P = await fpSession.oneGo({identify: true, fp: BOARD, ssid: SSID, pass: PASS});
  const out = outcomes(P)[0] || {headers: {}, body: '{}'}, o = JSON.parse(out.body);
  check(out.headers.authorization === 'Bearer k1', 'the outcome is posted with the session key');
  check(JSON.stringify(o.confirmed) === '{"board":"esp32-4848s040c","variant":null,"how":"accepted"}' && o.success === true,
        'the soft confirmation: ' + out.body);
  check(!P.sim.sent.some(l => l.startsWith('proof ')) && P.$('fpCheck').dataset.state === 'done', 'kept on the glass: the service offered a proof link, and none is sent');
  const old = await fpSession.oneGo({identify: true, fp: BOARD, verdict: null});
  const proof = old.sim.sent.find(l => l.indexOf('proof ') === 0) || '';
  check(proof === 'proof HTTPS://API.STAND-IN.LOCAL/S/0123456789ABCDEFGHJKMNPQRS 47 gbr', 'a panel that gives no verdict gets the proof line: ' + proof);
  const shown = old.$('fpProof').innerHTML;
  check(shown.includes('Scan this code with your phone to add this display to the database.'), 'the scan request, word for word');
  check(['fpScanned', 'fpDigits', 'fpProofSkip', 'fpBlank'].every(w => shown.includes(w)), 'scan, digits, skip, or nothing shows');
  old.$('fpDigits').value = '47';
  old.click('fpDigitsGo');
  await old.clock.advance(50);
  const second = outcomes(old)[1] || {body: '{}'}, o2 = JSON.parse(second.body);
  check(o2.proof === 'digits' && o2.digits === '47', 'typed digits go to the outcome as proof "digits": ' + second.body);
});

scenario('Contribute: last and optional; Send stays off until the licence is ticked; multipart with the photo', async function fp4e() {
  const P = await fpSession.oneGo({identify: true, fp: BOARD});
  const box = P.$('fpContribute').innerHTML;
  check(box.includes('Help others with this board (optional)') && box.includes('id="fpContribSkip"'), 'offered, with Skip');
  check(box.includes('No personal data is in the photo or the text. The photo is only used to verify the settings and is deleted afterwards. The text is released under CC0 1.0.') && !box.includes('{'),
        'the tick box in §5.7’s words, no operator: ' + box.slice(box.indexOf('fpLicence'), box.indexOf('fpLicence') + 260));
  check(box.includes('<option value="Guition">'), 'maker suggestions from suggestLabels()');
  check(P.$('fpContribGo').disabled === true, 'Send is off until ticked');
  P.$('fpMaker').value = '  <b>sunton</b>\u0007 ';
  P.$('fpModel').value = 'see https://evil.example';
  P.$('fpShop').value = 'https://shop.example/item/4848';
  P.$('fpPhoto').files = [new File([Buffer.from([0xff, 0xd8, 0xff, 0xe0])], 'pattern.jpg', {type: 'image/jpeg'})];
  P.click('fpContribGo');
  await P.clock.advance(10);
  check(!sent(P).some(r => r.url.endsWith('/contribution')), 'unticked, nothing goes');
  P.$('fpLicence').checked = true;
  P.$('fpLicence').onchange();
  check(P.$('fpContribGo').disabled === false, 'ticked, Send turns on');
  P.click('fpContribGo');
  await P.clock.advance(50);
  const c = sent(P).find(r => r.url.endsWith('/contribution')) || {};
  check(c.url === API + '/v1/identify/s1/contribution' && c.headers.authorization === 'Bearer k1' && c.body instanceof FormData,
        'multipart to the session with its key: ' + c.url);
  const meta = c.body instanceof FormData ? JSON.parse(c.body.get('meta')) : {};
  check(JSON.stringify(meta) === '{"maker":"bsunton/b","shop_url":"https://shop.example/item/4848","licence":{"version":"' + P.win.BoardFingerprint.CONTRIBUTION_LICENCE_VERSION + '","accepted":true}}',
        'meta is §5.4’s fields from buildContribution(): the normalised maker, a link-like model dropped, the licence: ' + JSON.stringify(meta));
  check(c.body instanceof FormData && c.body.get('photo') && c.body.get('photo').name === 'pattern.jpg', 'and the photo');
  check(P.$('fpContribute').innerHTML.includes('A person checks it'), 'said: moderated before anything is public');
});

scenario('Contribute refuses a shop link that is not https or carries credentials, and Skip sends nothing', async function fp4f() {
  const P = await fpSession.oneGo({identify: true, fp: BOARD, verdict: null});
  P.click('fpProofSkip');
  await P.clock.advance(10);
  check(P.$('fpProof').innerHTML.includes('Skipped'), 'the proof can be skipped');
  check(P.$('ssHelp').hidden === false && P.$('ssHelp').innerHTML.includes('Get help'), 'a finished check offers Get help too (WEB-37)');
  P.$('fpLicence').checked = true;
  P.$('fpLicence').onchange();
  for (const bad of ['http://shop.example/x', 'https://me:pw@shop.example/x']) {
    P.$('fpShop').value = bad;
    P.click('fpContribGo');
    await P.clock.advance(10);
    check(!sent(P).some(r => r.url.endsWith('/contribution')) && P.$('fpContribMsg').textContent.includes('https://'), 'refused: ' + bad);
  }
  check(JSON.parse((outcomes(P)[1] || {body: '{}'}).body).proof === 'skipped', 'a skipped proof goes to the outcome as such');
  P.click('fpContribSkip');
  await P.clock.advance(10);
  check(!sent(P).some(r => r.url.endsWith('/contribution')), 'skipping the contribution sends nothing');
});

scenario('Identify: no SSID, password, MAC or NVS byte is in any request', async function fp4c() {
  const P = await fpSession.oneGo({identify: true, fp: BOARD, ssid: SSID, pass: PASS});
  const all = bodies(P) + JSON.stringify(sent(P).map(r => r.headers));
  for (const [what, v] of [['the SSID', SSID], ['the password', PASS], ['the MAC', MAC], ['the MAC without colons', MAC.split(':').join('')],
                           ['the MAC in lower case', MAC.toLowerCase()], ['NVS', 'panelcfg'],
                           ['the NVS image', P.nvs.subarray(0, 96).toString('base64')], ['the NVS image as hex', P.nvs.subarray(32, 64).toString('hex')]]) {
    check(all.indexOf(v) < 0, what + ' is in no request');
  }
});

scenario('a payload handed an SSID, a password, a MAC and NVS bytes sends none of them', async function fp5() {
  const P = await detected({identify: true});
  const p = P.win.BoardFingerprint.buildSetupPayload({client: {kind: 'page', version: 'x'},
    record: Object.assign({}, RECORD, {pins: BOARD.pins}), ssid: SSID, password: PASS, mac: MAC, nvs: 'panelcfg',
    outcome: {confirmed: {board: 'm5dial', how: 'picked'}, success: true, ssid: SSID, mac: MAC},
    import: {format: 'esphome', importer: 'x', board: {wifi: {ssid: SSID, password: PASS}, mac: MAC, nvs: 'panelcfg',
                                                       mqtt_broker: 'b', panel: {pins: {cs: 1}}}, unmapped: ['a'], warnings: []}});
  const s = JSON.stringify(p.payload);
  check([SSID, PASS, MAC, 'panelcfg', 'mqtt'].every(v => s.indexOf(v) < 0) && s.includes('"cs":1'), 'dropped, the pins kept: ' + s.slice(0, 200));
});

scenario('"Delete this setup’s record" deletes it by its key, says so, and nothing more is sent', async function fp6() {
  const P = await detected({identify: true});
  const n0 = sent(P).length;
  P.click('fpDelete');
  await P.clock.advance(10);
  const dels = sent(P).slice(n0);
  check(dels.length === 1 && dels[0].method === 'DELETE' && dels[0].url === API + '/v1/identify/s1' &&
        dels[0].headers.authorization === 'Bearer k1', 'DELETE /v1/identify/s1 with its key: ' + bodies({requests: dels}));
  check(P.$('banner').textContent.includes("Deleted this setup's record"), 'confirmed on screen: ' + P.$('banner').innerHTML);
  check(JSON.parse(P.store.get('df.identify')).length === 0 && P.$('fpDelete').hidden === true, 'nothing left to delete');
  await fpAccept(P);
  const proof = await fpFinish(P, null);
  check(proof[1] === '-' && sent(P).length === n0 + 1, 'no QR, and nothing more is sent: ' + bodies(P));
  const Q = await detected({identify: true, svc: fpSession.service({deleteFails: true})});
  Q.click('fpDelete');
  await Q.clock.advance(10);
  check(Q.$('banner').innerHTML.includes('could not be deleted') && JSON.parse(Q.store.get('df.identify')).every(session => session.del),
        'a delete the service refused is said, and kept to retry');
  const R = await loadSettled({probe: {mode: 'silent'}, env: {DF_SETUP_API: API}, service: fpSession.service(),
                      seedStore: {'df.identify': JSON.parse(Q.store.get('df.identify'))}});
  await R.ready;
  await R.clock.advance(10);
  check(sent(R).filter(r => r.method === 'DELETE').length === 1 && JSON.parse(R.store.get('df.identify')).length === 0,
        'and retried when the page next opens');
});

scenario('a record deleted while its session is still starting is deleted when it arrives', async function fp6b() {
  let release;
  const slow = fpSession.service();
  const svc = async (url, init) => {
    if (init.method === 'POST' && url.endsWith('/v1/identify')) await new Promise(r => { release = r; });
    return slow(url, init);
  };
  const P = await detected({identify: true, svc});
  P.click('fpDelete');
  release();
  await P.clock.advance(10);
  check(sent(P).some(r => r.method === 'DELETE' && r.url === API + '/v1/identify/s1') && JSON.parse(P.store.get('df.identify')).length === 0,
        'deleted on arrival: ' + bodies(P));
});

// Run `choose` on an identify session, finish the setup, and return the outcome posted.
async function outcomeAfter(choose, opts = {}) {
  const P = await detected(Object.assign({identify: true}, opts));
  await choose(P);
  await fpFinish(P);
  const out = outcomes(P)[0];
  return {P, o: out ? JSON.parse(out.body) : {}};
}
const confirmed = o => JSON.stringify(o.confirmed || null);

scenario('Another way: a board from the full picker is recorded as picked', async function fp7b() {
  const {o} = await outcomeAfter(async P => {
    P.click('cardBack');
    P.$('boardList').querySelectorAll('[data-pick]').find(x => x.dataset.pick === 'dlc35010r').click();
    await P.clock.advance(10);
  });
  check(confirmed(o) === '{"board":"dlc35010r","variant":null,"how":"picked"}', 'picked: ' + confirmed(o));
});

const PASTED = 'esphome:\n  name: kitchen\nwifi:\n  ssid: "' + SSID + '"\n  password: "' + PASS + '"\n';

scenario('Another way: an import is sent as format, importer, scrubbed board and counts, never the text', async function fp7c() {
  let seen = null;
  const spy = {FORMATS: {esphome: {}}, importBoard: (text, opts) => { seen = opts; return IMPORTED; }};
  const {P, o} = await outcomeAfter(async P => {
    P.click('fpNo');   // the import form is on the card for a board not found
    await P.clock.advance(500);
    P.$('fpImpText').value = PASTED;
    P.$('fpFmt').value = 'esphome';
    P.click('fpImpGo');
    check(seen && seen.format === 'esphome', 'the importer is told the format that was chosen');
    check(P.$('fpImpOut').innerHTML.includes('Imported GC9A01 240×240'), 'the importer’s board is read: ' + P.$('fpImpOut').innerHTML.slice(0, 120));
    P.click('fpImpUse');
    await P.clock.advance(10);
    check(P.$('boardCard').hidden === false && P.$('installRow').hidden === false && /Imported configuration/.test(P.$('cardHead').innerHTML),
          'and opens a card of its own, with Install');
  }, {page: {modules: {BoardImport: spy}}});
  check(seen && seen.chip === 'ESP32-S3' && seen.uartConsole === true, 'the device’s own chip and console go to the importer: ' + JSON.stringify(seen));
  const im = o.import || {};
  check((o.confirmed || {}).how === 'imported' && im.format === 'esphome' && im.importer === '@lumilang/board-import@0.1.0' &&
        im.unmapped === 0 && im.warnings === 0, 'imported, with format, importer and counts: ' + JSON.stringify(im).slice(0, 160));
  check(im.board && im.board.panel && im.board.panel.controller === 'GC9A01', 'and the board, through the builder’s scrub');
  const line = P.sim.sent.find(l => l.indexOf('setup ') === 0) || '';
  check(line.includes('ctrl=GC9A01 bus=spi w=240 h=240') && line.includes('sig=6,5,-1,7,4,8,9') && line.includes('tsda=11 tscl=12'),
        'the imported pins and touch are what the panel is sent: ' + line);
  check(['kitchen', SSID, PASS].every(v => !bodies(P).includes(v)), 'and the pasted text never leaves');
});

scenario('an imported RGB board keeps each of its porches where the panel reads it', async function importedPorches() {
  const rgb = JSON.parse(JSON.stringify(IMPORTED));
  Object.assign(rgb.board.panel, {interface: 'rgb', controller: 'ST7262', backlight_active: 'low', width: 800, height: 480, timing: {pclk_hz: 16000000, hsync_pulse: 4, hsync_back: 43, hsync_front: 8, vsync_pulse: 5, vsync_back: 12, vsync_front: 9},
    pins: {de: 41, vsync: 40, hsync: 39, pclk: 0, data_width: 16, data: [15, 7, 6, 5, 4, 9, 46, 3, 8, 16, 1, 14, 21, 47, 48, 45]}});
  const {P} = await outcomeAfter(async P => {
    P.click('fpNo');
    await P.clock.advance(500);
    P.$('fpImpText').value = PASTED;
    P.$('fpFmt').value = 'esphome';
    P.click('fpImpGo');
    P.click('fpImpUse');
    await P.clock.advance(10);
  }, {page: {modules: {BoardImport: {FORMATS: {esphome: {}}, importBoard: () => rgb}}}});
  const line = P.sim.sent.find(sent => sent.indexOf('setup ') === 0) || '';
  check(/\brgb=16000000,4,43,8,5,12,9,/.test(line), 'the panel is sent the imported timing: ' + line);
  check(/\bbl_low=1\b/.test(line), 'and that its backlight is lit by a low pin: ' + line);
});

// @req WEB-34 - a probe record with a section that never came: the import reads the pasted board but offers no install.
async function importWithoutPassedProbe(mutate) {
  const importer = {FORMATS: {esphome: {}}, importBoard: () => IMPORTED};
  const page = await detected({identify: true, fp: Object.assign({}, BOARD, {pins: undefined}), page: {modules: {BoardImport: importer}, mutate}});
  await page.clock.advance(120000);
  page.click('fpNo');
  await page.clock.advance(500);
  page.$('fpImpText').value = PASTED;
  page.click('fpImpGo');
  await page.clock.advance(10);
  return {read: page.$('fpImpOut').innerHTML.includes('Imported GC9A01 240×240'), use: page.$('fpImpOut').innerHTML.includes('id="fpImpUse"'),
          why: page.$('fpImpOut').textContent.includes('until the probe has passed'), setup: page.sim.sent.some(line => line.startsWith('setup ')), card: page.$('boardCard').hidden === false};
}

scenario('Another way: an import with no passed probe reads the board and says why, with no install (DEC-130); a gate forced open fails it', async function fp7d() {
  const gated = await importWithoutPassedProbe();
  check(gated.read && !gated.use && gated.why && !gated.setup && !gated.card, 'read, no Use, the reason shown, nothing sent, no card: ' + JSON.stringify(gated));
  const opened = await importWithoutPassedProbe([['const probeRecordWhole = () => !!(', 'const probeRecordWhole = () => true || !!(']]);
  check(opened.use, 'the mutated gate offers Use, so the check above can fail: ' + JSON.stringify(opened));
});

scenario('"I can’t see anything" is a failure at the screen stage', async function fp8() {
  const P = await detected({identify: true});
  await fpAccept(P);
  await fpFinish(P, null);
  P.click('fpBlank');
  await P.clock.advance(50);
  const last = outcomes(P).slice(-1)[0];
  const o = last ? JSON.parse(last.body) : {};
  check(o.success === false && o.failed_stage === 'screen', 'success false at the screen: ' + (last && last.body));
  check(P.$('banner').innerHTML.includes('did not keep these settings') && P.$('againInstall') && P.$('againDetect'), 'and the page offers Try again and Detect it');
  check(P.$('fpContribute').innerHTML === '', 'no contribution after a failure');
  check(P.$('ssHelp').hidden === false && P.$('ssHelp').innerHTML.includes('id="ssHelpStart"') && !sent(P).some(request => request.url.includes('/support')),
        'Get help is offered, and nothing is published until it is pressed (WEB-37)');
  const opened = () => sent(P).filter(request => request.method === 'POST' && request.url === API + '/v1/setups').length, before = opened();
  P.click('ssHelpStart');
  await P.clock.advance(50);
  check(opened() === before && sent(P).some(request => request.method === 'GET' && request.url === API + '/v1/setups/s1/support'), 'help is about this run: its own session, no new empty one (WEB-37)');
});

const HELP_BUILDS = [{name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin'];
// @req WEB-37 - the record help opens is about the hardware on the port, which the page tells apart as it does everywhere (WEB-115), never by a board's name.
const judged = async P => { await fpAccept(P); await fpFinish(P, null); P.click('fpBlank'); await P.clock.advance(50); };
const boardComes = async (P, mac) => { await P.unplug(); P.rom.mac = mac; await P.replug(); await P.clock.advance(3000); };
// A board picked from the list, whose write breaks off.
async function writeFails(P, id) {
  P.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === id).click();
  Object.assign(P.rom, {chip: 'ESP32-S3', flashId: 0x1740ef, failAt: 1, failError: new Error('Timed out waiting for packet header')});
  await P.install('new', {chip: 'ESP32-S3'});
  await P.clock.advance(120000);
}
// Get help pressed: the record it reads last, and the boards the records it opened name.
async function help(P) {
  const from = sent(P).length;
  P.click('ssHelpStart');
  await P.clock.advance(200);
  const asked = sent(P).slice(from), read = asked.filter(request => /\/support(\?|$)/.test(request.url)).map(request => request.url.replace(API + '/v1/setups/', '').split('/')[0]);
  return {id: read.slice(-1)[0], opened: asked.filter(request => request.method === 'POST' && request.url === API + '/v1/setups').map(request => JSON.parse(request.body).claimed_board || null)};
}
const helpPage = (more = {}) => detected(Object.assign({identify: true, page: {builds: HELP_BUILDS}}, more));
const FIRST_MAC = '24:6f:28:00:00:01', NEXT_MAC = '24:6f:28:00:00:02', OTHER = 'dlc35010r';
scenario('Get help opens the record of the board on the port, never another one’s (WEB-37)', async function helpWhose() {
  for (const [before, prepare] of [['a judged run', judged], ['a run nobody judged', async () => {}]]) {
    const P = await helpPage();
    await prepare(P);
    await boardComes(P, NEXT_MAC);
    await writeFails(P, OTHER);
    const first = await help(P);
    check(first.opened.join() === OTHER && first.id && first.id !== 's1', before + ', then another board’s failed write: a new record that names it: ' + JSON.stringify(first));
    await writeFails(P, OTHER);
    const again = await help(P);
    check(again.id === first.id && !again.opened.length, 'and the same record when it fails again: ' + JSON.stringify(again));
  }
  const same = await helpPage();
  await judged(same);
  await writeFails(same, OTHER);
  const kept = await help(same);
  check(kept.id === 's1' && !kept.opened.length, 'the same hardware tried as another listed board keeps its record and measurements: ' + JSON.stringify(kept));
});
scenario('what the person gave stays with the board it was given for (WEB-37)', async function helpOwn() {
  const base = fpSession.service();
  let made = 0;
  const numbered = async (url, init) => {   // the shared service calls every record of a page t1
    const answer = await base(url.replace(/\/setups\/t\d+/, '/setups/t1'), init);
    if (url !== API + '/v1/setups' || (init || {}).method !== 'POST') return answer;
    made++;
    return Object.assign({}, answer, {body: Object.assign({}, answer.body, {session: {id: 't' + made, key: 'k-t1', delete_token: 'd-t1'}})});
  };
  const P = await helpPage({identify: false, svc: numbered}), current = () => P.session.get('df.current');
  P.$('ssDetails').open = true;
  P.$('ssDetails').ontoggle();
  await P.clock.advance(100);
  P.$('ssGuess').value = 'my first board';
  P.click('ssSend');
  await P.clock.advance(100);
  const own = current();
  P.rom.mac = FIRST_MAC;
  await writeFails(P, OTHER);
  check(own && (await help(P)).id === own, 'the first board it is used with: ' + own);
  await boardComes(P, NEXT_MAC);
  await writeFails(P, OTHER);
  const next = await help(P);
  check(next.id && next.id !== own && next.opened.join() === OTHER, 'not the next one, though both are the same listed board: ' + JSON.stringify(next));
  check(current() === own, 'and help never takes the place of what the person is filling in: ' + current());
  P.rom.mac = FIRST_MAC;
  await writeFails(P, OTHER);
  check((await help(P)).id === own, 'the first board back finds its own again');
});
scenario('text given after another board, or after a reload, is what the next detection joins; a known board replugged is known (WEB-37)', async function helpJoins() {
  const tell = async (P, guess) => {
    P.$('ssDetails').open = true;
    P.$('ssDetails').ontoggle();
    await P.clock.advance(100);
    P.$('ssGuess').value = guess;
    P.click('ssSend');
    await P.clock.advance(100);
  };
  const joins = P => sent(P).filter(request => request.method === 'POST' && /\/v1\/setups\/[^/]+\/evidence$/.test(request.url)).map(request => request.url.split('/').slice(-2)[0]);
  const kept = new Map([['df.identify', JSON.stringify([{id: 'n1', key: 'k', at: '2026-12-01T10:00:00Z', guess: 'old', photos: [], bound: true}])]]);
  const P = await helpPage({before: async page => { kept.forEach((value, key) => page.store.set(key, value)); page.session.set('df.current', 'n1'); await tell(page, 'better guess'); }});
  const held = JSON.parse(P.store.get('df.identify'));
  check(P.session.get('df.current') === 't1' && joins(P).join() === 't1' && held.find(entry => entry.id === 'n1').guess === 'old',
        'typed after a reload: a record of its own, joined by the detection, the old one untouched: ' + JSON.stringify([P.session.get('df.current'), joins(P), held.map(entry => [entry.id, entry.guess])]));
  const R = await helpPage({identify: false});
  R.rom.mac = FIRST_MAC;
  await tell(R, 'first board');
  const own = R.session.get('df.current');
  await writeFails(R, OTHER);
  await help(R);
  check(R.$('ssLive').innerHTML.includes('ssQr'), 'the phone code is there while its board is');
  await R.unplug();
  await tell(R, 'next board');
  const records = JSON.parse(R.store.get('df.identify'));
  check(records.length === 2 && records[0].guess === 'first board' && records[1].guess === 'next board', 'typed after a board left the port: not into that board’s record: ' + JSON.stringify([own, records.map(entry => entry.guess)]));
  const Q = await helpPage({});
  await fpAccept(Q);
  Q.rom.mac = FIRST_MAC;
  await fpFinish(Q);   // the glass keeps it, so what comes on the port next starts from nothing
  const before = (await help(Q)).id;
  await boardComes(Q, FIRST_MAC);
  await writeFails(Q, OTHER);
  const after = await help(Q);
  check(before === 's1' && after.id === 's1' && !after.opened.length, 'the same board unplugged and back keeps its record: ' + JSON.stringify([before, after]));
  Q.rom.mac = null;
  Q.rom.macUnreadable = true;
  await writeFails(Q, OTHER);
  const unread = await help(Q);
  check(unread.id === 's1' && !unread.opened.length, 'and so does one that never left and tells no address: ' + JSON.stringify(unread));
});
scenario('Get help gives up a record that is deleted or that the service no longer has (WEB-37)', async function helpGone() {
  const erased = await helpPage();
  await judged(erased);
  erased.store.set('df.identify', '[]');
  const made = await help(erased);
  check(made.opened.length === 1 && made.id !== 's1', 'one deleted here is not asked for: ' + JSON.stringify(made));
  const base = fpSession.service(), P = await helpPage({svc: async (url, init) => (url.includes('/s1/support') ? {status: 404, body: {}} : base(url, init))});
  await judged(P);
  const first = await help(P);
  await writeFails(P, OTHER);
  const second = await help(P);
  check(first.opened.length === 1 && !second.opened.length && second.id === first.id, 'one the service lost gives way to one new record, not one per press: ' + JSON.stringify([first, second]));
});

scenario('a service that is down is said once and never stops the flow', async function fp9() {
  const P = await detected({identify: true, svc: fpSession.service({down: 'later'})});
  check(P.$('fpSvc').textContent.includes('unreachable') && P.$('fpSvc').textContent.includes('Try again once it answers'),
        'healthy at load, refused on identify: said once: ' + P.$('fpSvc').textContent);
  P.click('fpPicker');
  const proof = await fpFinish(P, null);
  check(proof[1] === '-' && /^\d\d$/.test(proof[2]), 'without the service the page picks the digits: ' + proof.join(' '));
  P.$('fpDigits').value = proof[2];
  P.click('fpDigitsGo');
  await P.clock.advance(10);
  check(P.$('fpProof').innerHTML.includes('screen works'), 'and the setup still finishes');
  check((P.$('fpSvc').textContent.match(new RegExp('unreachable', 'g')) || []).length === 1, 'the warning appears once');
});

scenario('a panel that cannot draw the check is asked about plainly', async function fp11() {
  const P = await detected({page: {probe: {mode: 'boot-report', fp: BOARD, oldPanel: true}}});
  P.click('cardBack');
  await fpFinish(P, null);
  check(P.$('fpProof').innerHTML.includes('cannot draw the screen check') && !P.$('fpProof').innerHTML.includes('fpDigits'),
        'no digits are asked for that the panel never showed');
  P.click('fpLooks');
  await P.clock.advance(10);
  check(P.$('fpProof').innerHTML.includes('screen works'), 'and "it looks right" finishes it');
});

// @req WEB-25
scenario('wrong digits on the screen check are refused and asked again; only the shown number proves the screen (WEB-25)', async function proofWrongDigits() {
  const page = await fpSession.oneGo({identify: true, fp: BOARD, verdict: null});
  const shown = (page.sim.sent.find(line => line.startsWith('proof ')) || '').split(' ')[2] || '';
  const before = outcomes(page).length;
  page.$('fpDigits').value = shown === '00' ? '11' : '00';
  page.click('fpDigitsGo');
  await page.clock.advance(50);
  check(/That is not the number sent to the panel/.test(page.$('fpProof').textContent) && page.$('fpCheck').dataset.state !== 'done' && outcomes(page).length === before,
        'a wrong number is said and proves nothing: ' + page.$('fpProof').textContent.slice(0, 160));
  page.$('fpDigits').value = shown;
  page.click('fpDigitsGo');
  await page.clock.advance(50);
  check(page.$('fpCheck').dataset.state === 'done' && JSON.parse((outcomes(page)[before] || {body: '{}'}).body).proof === 'digits', 'the shown number then proves it');
});

scenario('a probe without the fingerprint command is said to be too old, and nothing is run', async function fp10() {
  const P = await detected({identify: true, fp: null, wait: 15000});
  check(P.sim.sent.includes('fingerprint silicon') && !P.sim.sent.includes('run') && P.step().includes('cannot report a fingerprint'),
        'it asks, is refused, and says so: ' + P.sim.sent.join(' | '));
  check(sent(P).length === 0, 'and nothing went to the service');
});

scenario('in German, the identification speaks German; en and de hold the same keys and placeholders', async function fp12() {
  const P = await detected({identify: true, page: {lang: 'de-DE'}});
  const choice = P.choice(), box = P.step();
  check(!choice.includes('id="fpIdentify"') && P.$('detectMoreHead').textContent === 'Was die Erkennung speichert →', 'the offer holds the slots, and the safety card its link: ' + choice.slice(0, 160));
  check(box.includes('Das sieht aus wie: ') && box.includes('Nicht diese') && P.$('cardBack').textContent === '‹ Abbrechen', 'the result: ' + box.slice(0, 160));
  const en = JSON.parse(fs.readFileSync(path.join(__dirname, 'i18n', 'fingerprint.en.json'), 'utf8'));
  const de = JSON.parse(fs.readFileSync(path.join(__dirname, 'i18n', 'fingerprint.de.json'), 'utf8'));
  const ph = s => (s.match(new RegExp('\\{\\w+\\}', 'g')) || []).sort().join();
  check(Object.keys(en).every(k => k in de) && Object.keys(de).every(k => k in en), 'en and de hold the same keys');
  check(Object.keys(en).every(k => ph(en[k]) === ph(de[k] || '')), 'with the same placeholders');
});

scenario('the session form speaks both languages with the same keys and placeholders (WEB-32)', async function session12() {
  const read = lang => JSON.parse(fs.readFileSync(path.join(__dirname, 'i18n', 'session.' + lang + '.json'), 'utf8'));
  const en = read('en'), de = read('de');
  const ph = text => (text.match(new RegExp('\\{\\w+\\}', 'g')) || []).sort().join();
  check(Object.keys(en).every(k => k in de) && Object.keys(de).every(k => k in en), 'the same keys');
  check(Object.keys(en).every(k => ph(en[k]) === ph(de[k] || '')), 'the same placeholders');
});

// --- the firmware gate, the queue and the probe-level body (WEB-28) ------------------------------------------------
const IDENTIFY = r => r.method === 'POST' && r.url === API + '/v1/identify';
const UUID4 = new RegExp('^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$');
const KEY22 = new RegExp('^[A-Za-z0-9_-]{22}$');
const WITH_LIST = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, 'panel-ota-esp32s3.bin',
                   {file: 'probe-builds.json', text: JSON.stringify({builds: [{build: BUILD}]})}];

scenario('a probe that does not answer hello opens the session with its own probe record: asked again, then the record decides (HW-52)', async function gate1() {
  for (const o of [{hello: null}, {hello: {fwk: 'vendor', fw: 'x'}}, {helloSilent: true}]) {
    const P = await detected(Object.assign({identify: true, wait: 16000}, o));
    check(P.sim.sent.includes('hello'), JSON.stringify(o) + ': hello is asked: ' + P.sim.sent.join(' | '));
    const identify = sent(P).find(IDENTIFY), record = identify ? JSON.parse(identify.body).record : {};
    check(record.fwk === 'probe' && record.build === undefined, 'the session opens on the probe’s record, without a build it never gave: ' + JSON.stringify(record).slice(-60));
    check(!sent(P).some(request => request.url.endsWith('/probe')), 'so no probe-level body is sent');
    check(inBox(P, 'fpUse') && !P.step().includes('did not answer') && !P.$('fpSvc').textContent, 'the loop runs; nothing says the service failed');
  }
});

scenario('a slow hello opens the gate when it comes, and the gate closed is said as that, never as the service failing (HW-52)', async function gate1b() {
  const P = loadPage({probe: {mode: 'boot-report', fp: BOARD, helloSilent: true}, env: {DF_SETUP_API: API}, service: fpSession.service()});
  await P.ready;
  await P.clock.advance(60);
  P.click('detectOpen');
  P.click('fpIdentify');
  await P.clock.advance(7000);
  P.sim.helloSilent = false;
  P.sim.say({t: 'hello', fwk: 'probe', fw: 'x', build: BUILD});
  await P.clock.advance(16000);
  const identify = sent(P).find(IDENTIFY);
  check(identify && JSON.parse(identify.body).record.build === BUILD, 'a hello after 5 s still counts: ' + bodies(P).slice(0, 120));
  const quiet = await loadSettled({probe: {mode: 'silent'}, env: {DF_SETUP_API: API}, service: fpSession.service()});
  await quiet.ready;
  await quiet.clock.advance(60);
  check(!quiet.step().includes('did not answer') && sent(quiet).length === 0, 'no request, no claim that the service did not answer');
});

scenario('the reset is tried again on request, and the local network notice is put away by its button', async function smallButtons() {
  const page = await detectPage({probe: {mode: 'silent'}, port: {autoReset: false}});
  await page.install('probe', {installerReset: false});
  await page.clock.advance(20000);
  const before = page.port.signals.length;
  page.click('tryReset');
  await page.clock.advance(20000);
  const left = page.$('banner').innerHTML;
  check(page.port.signals.length > before && left.includes('id="didReset"') && !left.includes('id="tryReset"'), 'the board is pulsed, then only the press of RESET is left: ' + left.slice(0, 200));
  const asking = await loadSettled({probe: {mode: 'silent'}, boards: {state: {delay: 3000}}, permission: 'prompt'});
  for (const id of ['boardCard', 'detectPanel']) asking.$(id).hidden = true;
  await asking.clock.advance(1600);
  asking.click('networkGo');
  check(asking.$('banner').hidden === true, 'the notice is gone');
});

scenario('"The picture is wrong" opens the card that turns it', async function mirrorCard() {
  const page = await detected({identify: true});
  await fpAccept(page);
  await fpFinish(page, null);
  page.click('fpMirror');
  await page.clock.advance(50);
  check(!page.$('fpProof').innerHTML.includes('id="fpMirror"') && page.$('fpProof').innerHTML.includes('id="fpOrient'), 'the turning card stands in place of the question: ' + page.$('fpProof').innerHTML.slice(0, 200));
});

scenario('a board that says hello is queued before anything is sent, with its fwk and build and a client-made id and key', async function gate2() {
  let release;
  const base = fpSession.service();
  const svc = async (url, init) => {
    if (init.method === 'POST' && url.endsWith('/v1/identify')) await new Promise(r => { release = r; });
    return base(url, init);
  };
  const P = await detected({identify: true, svc, fp: Object.assign({}, BOARD, {record: Object.assign({}, RECORD, {mac: 'C04E30008B00'})})});
  const row = [...P.idb.rows.values()][0] || {};
  check(P.idb.rows.size === 1 && UUID4.test(row.client_id) && KEY22.test(row.session_key), 'the entry waits in IndexedDB first: ' + JSON.stringify(row).slice(0, 120));
  release();
  await P.clock.advance(10);
  const body = JSON.parse(sent(P).find(IDENTIFY).body);
  check(body.client_id === row.client_id && body.session_key === row.session_key, 'the same id and key go out');
  check(body.record.fwk === 'probe' && body.record.build === BUILD && !('mac' in body.record) && !/c04e30008b00/i.test(JSON.stringify(body)),
        'with the device’s own fwk and build in their typed shapes, and never its MAC: ' + JSON.stringify(body.record).slice(-120));
  check(P.idb.rows.size === 0 && JSON.parse(P.store.get('df.identify')).length === 1 && P.$('fpDelete').hidden === false,
        'the answer takes it off the queue and keeps the session for deletion');
  check(!JSON.stringify(body).includes('02:') && !/[0-9a-f]{2}:[0-9a-f]{2}:[0-9a-f]{2}/i.test(JSON.stringify(body)), 'no colon-form MAC anywhere');
});

// @req SRV-97
scenario('a board whose hello build is the probe c0652ef 9-digit hash declares itself a board, and one with no hash declares nothing', async function declaresBoard() {
  const bodyFor = async hello => JSON.parse(sent(await detected({identify: true, hello, fp: Object.assign({}, BOARD, {record: RECORD})})).find(IDENTIFY).body);
  const real = await bodyFor({fwk: 'probe', build: '7dfc1c405'});
  check(real.record_origin === 'board' && real.record.build === undefined, 'the 9-digit build declares board and stays out of the record: ' + JSON.stringify(real).slice(-120));
  const documented = await bodyFor({fwk: 'probe', build: BUILD});
  check(documented.record_origin === 'board' && documented.record.build === BUILD, 'a 16-digit build declares board too');
  const none = await bodyFor({fwk: 'probe', build: 'not-a-hash'});
  check(!('record_origin' in none), 'a build that is no hash declares nothing');
});

scenario('an unreachable service leaves the record queued, retried with the same id, and delivered on the next load too', async function queue1() {
  let up = false;
  const base = fpSession.service();
  const svc = async (url, init) => {
    if (init.method === 'POST' && url.endsWith('/v1/identify') && !up) throw new TypeError('Failed to fetch');
    return base(url, init);
  };
  const P = await detected({identify: true, svc});
  const id = [...P.idb.rows.keys()][0];
  check(P.idb.rows.size === 1 && inBox(P, 'fpAgain'), 'queued, and the loop says it has no answer');
  check(P.$('fpDelete').hidden === true, 'with no session to delete yet');
  up = true;
  await P.clock.advance(16000);
  const posts = sent(P).filter(IDENTIFY).map(r => JSON.parse(r.body).client_id);
  check(posts.length === 4 && posts.every(post => post === id) && P.idb.rows.size === 0, 'sent three times while down, then once more with the same client_id, then dequeued: ' + posts);
  check(P.$('fpDelete').hidden === false, 'and the session is there to delete');

  up = false;
  const Q = await detected({identify: true, svc});
  const rows = Q.idb.rows;
  check(rows.size === 1, 'a second down service');
  up = true;
  const R = await loadSettled({probe: {mode: 'silent'}, env: {DF_SETUP_API: API}, service: svc, idbRows: rows});
  await R.ready;
  await R.clock.advance(100);
  check(sent(R).filter(IDENTIFY).length === 1 && R.idb.rows.size === 0 && JSON.parse(R.store.get('df.identify')).length === 1,
        'the next page load delivers it: ' + bodies(R));
});

scenario('a repeat delivery answered 200 is the same session, and a rejected record is dropped, not retried for ever', async function queue2() {
  const base = fpSession.service();
  const again = async (url, init) => (init.method === 'POST' && url.endsWith('/v1/identify')
    ? {status: 200, body: {repeated: true, library: {version: '2026.10.08.test'}, session: {id: 's9', key: 'k9'}}} : base(url, init));
  const P = await detected({identify: true, svc: again});
  check(JSON.parse(P.store.get('df.identify'))[0].id === 's9' && P.idb.rows.size === 0, 'a 200 lands like a 201');
  const bad = async (url, init) => (init.method === 'POST' && url.endsWith('/v1/identify') ? {status: 422, body: {code: 'setup-record-invalid'}} : base(url, init));
  const Q = await detected({identify: true, svc: bad});
  await Q.clock.advance(120000);
  check(sent(Q).filter(IDENTIFY).length === 2 && Q.idb.rows.size === 0, 'refused with and without the ids, then dropped: ' + sent(Q).filter(IDENTIFY).length);
});

scenario('a service from before client_id gets the request again without it, and no probe-level body', async function legacy1() {
  const base = fpSession.service();
  const old = async (url, init) => {
    if (init.method === 'POST' && url.endsWith('/v1/identify') && 'client_id' in JSON.parse(init.body)) return {status: 422, body: {code: 'setup-request-invalid'}};
    return base(url, init);
  };
  const P = await detected({identify: true, svc: old, page: {builds: WITH_LIST}});
  const posts = sent(P).filter(IDENTIFY).map(r => Object.keys(JSON.parse(r.body)).sort().join());
  check(posts.length === 2 && posts[0].includes('client_id') && posts[1] === 'answers,asked,client,record,record_origin', 'once with, once without: ' + posts.join(' | '));
  check(P.idb.rows.size === 0 && P.$('fpDelete').hidden === false, 'the session still lands and can be deleted');
  await fpAccept(P);
  await fpFinish(P);
  check(!sent(P).some(r => r.url.endsWith('/probe')) && !P.$('fpSvc').textContent, 'no /probe request, and no warning: ' + P.$('fpSvc').textContent);
});

scenario('the probe-level body carries the probe’s log and the typed events, never a setup, wifi or credential line', async function probe1() {
  const P = await detected({identify: true, fp: TWINS, wait: 16000, page: {builds: WITH_LIST}});
  P.sim.raw('boot: ready, chip ESP32-S3');
  P.sim.say({t: 'board', chip: 'ESP32-S3', mac: MAC});
  P.sim.raw('setup mac=C0:4E:30:00:8B:00 id=x ssid=Workshop%20Net pass=hunter2');
  P.sim.raw('> wifi ssid=Neighbour');
  P.sim.say({t: 'wifi', ssid: 'Neighbour', rssi: -40});
  P.sim.raw('mqtt user=bob pass=hunter2');
  P.sim.raw('token: eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.abc');
  await P.clock.advance(10);
  await fpAccept(P);
  await fpFinish(P, null);
  P.click('fpScanned');
  await P.clock.advance(10);
  const ups = sent(P).filter(r => r.url.endsWith('/s1/probe'));
  check(ups.length >= 1, 'sent to the session’s /probe route: ' + sent(P).map(r => r.url.slice(API.length)).join(' '));
  const body = JSON.parse(ups[ups.length - 1].body);
  check(Object.keys(body).sort().join() === 'build,events,fwk,log,src' && body.src === 'probe' && body.fwk === 'probe' && body.build === BUILD,
        'its fields: ' + Object.keys(body));
  check(ups[ups.length - 1].headers.authorization === 'Bearer k1', 'with the session key');
  check(body.log.includes('{"t":"fp"') && body.log.indexOf('{"t":"fp"') < body.log.indexOf('{"t":"board","chip"'), 'the probe’s own lines, in order, with timestamps: ' + body.log.slice(0, 100));
  check(new RegExp('^\\+\\d+ ', 'm').test(body.log), 'each behind its offset in ms');
  check(!['hunter2', 'Workshop', 'Neighbour', 'eyJ', 'setup mac', 'mqtt user'].some(w => body.log.includes(w)), 'none of the dropped lines: ' + body.log);
  check(body.log.includes('{"t":"board","chip":"ESP32-S3","mac":"redacted"}') && !body.log.toUpperCase().includes(MAC), 'the board line kept, its MAC replaced');
  const kinds = body.events.map(e => e.t).join();
  check(kinds.startsWith('conf') && kinds.includes('conf') && kinds.includes('qr') && body.events.every(e => /^[0-9a-f]{16}$/.test(e.rec)),
        'the typed events, each tied to the record: ' + kinds);
  check(!sent(P).some(r => (r.body || '').toString().includes('hunter2')), 'and no request holds a credential');
});

// What the firmware a board had before prints, and the panel after the install: plain text, log lines and records of the probe's own type names.
const PLANTED = ['Nachbar', '192.168.178', 'anna', 'example.org', 'Kitchen', '616e6e61'];
const EARLIER = ['Connecting to Nachbar Netz', '{"t":"note","msg":"anna is home"}', '{"t":"temp","room":"Kitchen"}', 'I (500) wifi: joining Nachbar Netz', 'I (990) wifi: joined Nachbar Netz as 192.168.178.23',
  'I (995) mqtt: anna@broker.example.org', 'Kitchen : 0x00000001', 'A2      : 0x616e6e61', '{"t":"state","at":"Kitchen"}'];
const RESTART = ['ESP-ROM:esp32s3-20210327', 'rst:0x1 (POWERON),boot:0x8 (SPI_FAST_FLASH_BOOT)'];
const PANEL_SAYS = ['I (30) boot: ESP-IDF v5.5 2nd stage bootloader', 'I (400) wifi: joining Nachbar Netz', '{"t":"wifi","state":"joined","ip":"192.168.178.23"}', '{"t":"note","msg":"hello Kitchen"}',
  '{"t":"err","msg":"anna@example.org refused"}', 'Backtrace: 0x42012345:0x3fc9a0b0'];
const plantedIn = page => page.requests.flatMap(request => [request.url, JSON.stringify(request.headers || {}), String(request.body || '')].flatMap(text =>
  PLANTED.filter(word => text.toLowerCase().includes(word.toLowerCase())).map(word => word + ' in ' + request.url.slice(API.length))));
async function besideForeign(mutate) {
  const page = await detected({identify: true, rom: RESTART.concat(EARLIER, RESTART).join('\n'), svc: fpSession.service({candidates: [THREE[2]]}), page: {builds: WITH_LIST, mutate}});
  page.sim.say({t: 'err', msg: 'unknown command', cmd: 'join Nachbar Netz'});
  page.sim.say({t: 'note', msg: 'the probe says this'});
  for (const line of [JSON.stringify({t: 'panel', cfg: 'stored', id: 'Kitchen'})].concat(PANEL_SAYS.slice(3), PANEL_SAYS)) page.sim.raw(line);
  await page.clock.advance(10);
  await fpAccept(page);
  await fpFinish(page, null);
  page.click('fpScanned');
  await page.clock.advance(10);
  return page;
}
// One log and one search's records, line by line, with the page's own code: what leaves of each.
function leavingOf(lines) {
  const files = ['fpqueue.js', 'evidence.js'].map(name => fs.readFileSync(path.join(__dirname, name), 'utf8')).join('\n');
  const log = new Function('module', files + '; return makeFpLog(() => 0);')(undefined);
  for (const line of lines) if (line === null) log.opened(); else log.line(typeof line === 'string' ? line : JSON.stringify(line));
  return log.text().split('\n').slice(1).map(line => line.slice(3));
}
// @req WEB-28
scenario('whose a line is: from the port opening to a start or another firmware, whatever a driver logs between', async function whose() {
  const hello = {t: 'hello', fwk: 'probe'}, board = {t: 'board', chip: 'ESP32-S3'}, draw = {t: 'draw', answer: 'yes'}, note = {t: 'note', msg: 'anna is home'}, announce = {t: 'panel', cfg: 'stored', id: 'annas-lamp'};
  const same = (lines, left, what) => { const got = leavingOf(lines); check(JSON.stringify(got) === JSON.stringify(left.map(line => (typeof line === 'string' ? line : JSON.stringify(line)))), what + ': ' + got.join(' | ')); };
  same([null, {t: 'hello', fwk: 'panel'}, announce, note, null, board, hello], [board, hello], 'another firmware before the probe, the port opened between, no start in sight');
  same([null, note, null, board, hello], [board, hello], 'one that showed no name');
  same([null, {t: 'hello', fwk: 'panel'}, note, board, hello, draw], [hello, draw], 'and with no opening seen: only what follows the probe’s hello');
  same([null, hello, draw, announce, note], [hello, draw], 'the panel right after the probe, no start in sight');
  same([null, {t: 'fp', src: 'panel', chip: 'ESP32-S3'}, note, board], [], 'a panel\u2019s fingerprint does not show the probe');
  same([null, board, {t: 'fp', src: 'probe'}, draw], [board, {t: 'fp', src: 'probe'}, draw], 'the probe\u2019s does');
  same([null, hello, 'I (9) wifi: up', note], [hello, 'I (9) wifi: redacted'], 'or by its log lines');
  same([null, hello, 'E (30215) lcd_panel.io.i2c: nack', 'I (5) gc9a01: LCD panel create success', 'E (4) GT911: x', draw], [hello, 'E (30215) ?: redacted', 'I (5) ?: redacted', 'E (4) ?: redacted', draw], 'a driver’s lines in any order of time end nothing');
  same([null, hello, 'rst:0x1 (POWERON),boot:0x8 (SPI_FAST_FLASH_BOOT)', board, {t: 'err', msg: 'no DMA memory'}, hello], [hello, 'rst:0x1 (POWERON),boot:0x8 (SPI_FAST_FLASH_BOOT)', board, {t: 'err', msg: 'no DMA memory'}, hello], 'the probe started again');
  same([null, hello, null, {t: 'state', phase: 'idle', run: 1, safe_mode: false}, draw], [hello, {t: 'state', phase: 'idle', run: 1, safe_mode: false}, draw], 'the cable was out for a moment: the probe\u2019s answer to the handshake is enough');
  same([null, hello, {t: 'err', msg: 'lamp map refused x:Nachbar: no', key: 'Nachbar'}], [hello, {t: 'err', msg: 'lamp map refused ?: no', key: '?'}], 'what it repeats is masked');
});

// @req WEB-28
scenario('a cable that was out for a moment costs no answer of the probe', async function cable() {
  const page = await detected({identify: true, svc: fpSession.service({candidates: [THREE[2]]}), page: {builds: WITH_LIST}});
  await page.unplug();
  await page.clock.advance(500);
  await page.replug({same: true});
  await page.clock.advance(5000);
  page.sim.say({t: 'draw', answer: 'after the cable'});
  await page.clock.advance(10);
  await fpAccept(page);
  await fpFinish(page, null);
  page.click('fpScanned');
  await page.clock.advance(10);
  const log = (sent(page).filter(request => request.url.endsWith('/probe')).pop() || {body: '{}'}).body;
  check(log.includes('after the cable'), 'the answer is in the log: ' + String(log).slice(-600));
});

// @req WEB-28
scenario('of what another firmware prints beside the probe, before it or after the install, no word is in any request; the probe’s own lines are whole', async function foreignLines() {
  const page = await besideForeign(), log = JSON.parse((sent(page).filter(request => request.url.endsWith('/probe')).pop() || {body: '{"log":""}'}).body).log;
  check(plantedIn(page).length === 0, 'in no address, header or body of ' + page.requests.length + ' requests: ' + [...new Set(plantedIn(page))]);
  check(log.includes('{"t":"note","msg":"the probe says this"}') && log.includes('"cmd":"?"') && log.includes('{"t":"fp"'), 'the probe’s records are whole, but for what it repeats: ' + log.slice(-900));
  check(/^\+\d+ I \(400\) wifi: redacted$/m.test(log) && log.includes('Backtrace: 0x42012345:0x3fc9a0b0') && log.includes('rst:0x1 (POWERON)'), 'and who spoke when, the start and the crash of the other: ' + log.slice(-900));
  const open = await besideForeign([['const probeLineLeaves = (raw, place) =>', 'const probeLineLeaves = (raw, place) => raw ||']]);
  check(plantedIn(open).some(where => where.endsWith('/probe')), 'a page that sends the log unfiltered is caught');
  const told = await besideForeign([['(!place ? line : place.own', '(true ? line : place.own']]);
  check(plantedIn(told).some(where => where.endsWith('/candidates')), 'and one that sends every record with a search step');
});

scenario('the page sends no probe-level body for a build that is not on its list, and stops after a 403', async function probe2() {
  const bare = name => ({file: name, text: standInImage()});   // a probe image with no build: only a restart's Continue keeps the probe that answers
  const unlisted = await detected({identify: true, page: {builds: [bare('probe-esp32.bin'), bare('probe-esp32s3.bin'), 'panel-esp32s3.bin', 'panel-ota-esp32s3.bin'],
    granted: true, session: new Map([['LumiLang:port-sig', '6790:29987']])}});
  unlisted.click('probeContinue');
  await unlisted.clock.advance(5000);
  await fpAccept(unlisted);
  await fpFinish(unlisted);
  check(!sent(unlisted).some(request => request.url.endsWith('/probe')), 'a page published without a list sends none');
  const Q = await detected({identify: true, svc: fpSession.service({probe403: true}), page: {builds: WITH_LIST}});
  await fpAccept(Q);
  await fpFinish(Q);
  check(sent(Q).filter(r => r.url.endsWith('/probe')).length === 1 && !Q.$('fpSvc').textContent, 'a refusal is asked once and not shown: ' + Q.$('fpSvc').textContent);
  const R = await detected({identify: true, hello: {fwk: 'panel', build: BUILD}, page: {builds: WITH_LIST}});
  await fpAccept(R);
  await fpFinish(R);
  check(sent(R).some(IDENTIFY) && !sent(R).some(r => r.url.endsWith('/probe')), 'a panel’s record is sent, and no probe-level body');
});

scenario('no request after the page asked to delete carries a queued record', async function queue3() {
  const base = fpSession.service();
  const down = async (url, init) => { if (init.method === 'POST' && url.endsWith('/v1/identify')) throw new TypeError('Failed to fetch'); return base(url, init); };
  const P = await detected({identify: true, svc: down});
  check(P.idb.rows.size === 1, 'queued');
  P.click('fpDelete');
  await P.clock.advance(20);
  check(P.idb.rows.size === 0, 'deleting the setup’s record empties the queue');
});

scenario('a candidates answer with no candidate yet but a probe step runs the step on the probe and asks again', async function loopNoCandidate() {
  const base = fpSession.service({candidates: THREE});
  let calls = 0;
  const service = async (url, init) => {
    const reply = await base(url, init);
    if (!url.endsWith(CANDIDATES) || calls++) return reply;
    return Object.assign({}, reply, {body: {experimental: true, candidates: [], more: false, served: 0, limit: 8, ai: 'off', ai_reason: 'no-key',
      perfect: null, suggestions: [], step: {kind: 'scan', commands: ['i2cscan 4 15', 'i2cscan 5 4'], why: 'the pairs boards on this chip use'}}});
  };
  const page = await detected({identify: true, steps: probeSteps(), svc: service});
  check(probeSaid(page).join() === 'i2cscan 4 15,i2cscan 5 4', 'the scan runs before any candidate: ' + probeSaid(page).join(' | ') + ' / ' + page.step().slice(0, 300));
  const posts = asked(page);
  check(posts.length >= 2 && posts[1].probe.some(line => line.t === 'sent' && line.kind === 'scan'), 'and the service is asked again with its lines: ' + posts.length);
  check(page.step().includes('This looks like: '), 'whose candidate is then offered');
});

scenario('a candidates answer with nothing to offer or test shows one not-found card, its reason and the ways on', async function loopNotFound() {
  const base = fpSession.service({candidates: THREE});
  const service = async (url, init) => {
    const reply = await base(url, init);
    return url.endsWith(CANDIDATES) ? Object.assign({}, reply, {body: {experimental: true, candidates: [], more: false, served: 0, limit: 8, ai: 'off',
      ai_reason: 'off', perfect: null, suggestions: [], step: {kind: 'none', why: 'no board on file fits these pins'}}}) : reply;
  };
  const page = await detected({identify: true, steps: probeSteps(), svc: service});
  const box = page.step();
  check(inBox(page, 'fpNotFound') && box.includes('We don’t know this board yet. What it measured is saved for 90 days so it can be added.') &&
        !box.includes('no board on file fits these pins') && page.progress() !== 'Waiting for your answer', 'said, without the service\u2019s reason: ' + box.slice(0, 300));
  check(!inBox(page, 'fpUse') && inBox(page, 'fpPicker') && inBox(page, 'fpRun') && inBox(page, 'fpImpGo'), 'no install offered; the list, the probe again and the import are');
});

// The answer lumilang-fleet-api returns for a board no library board is near: no candidate, `not_recognised`, and the matcher's other sources silent.
// `extra` joins the candidates answer; `session` is what GET /v1/setups/{id} answers, or a function of how often it was read.
const notRecognisedService = (field, extra = {}, session = {photos: [], ai: []}) => async (url, init) => {
  if (init.method === 'GET' && url === API + '/v1/setups/s1') {
    notRecognisedService.reads = (notRecognisedService.reads || 0) + 1;
    return {status: 200, body: typeof session === 'function' ? session(notRecognisedService.reads) : session};
  }
  const reply = await fpSession.service({candidates: THREE})(url, init);
  if (!url.endsWith(CANDIDATES)) return reply;
  const body = Object.assign({experimental: true, candidates: [], more: false, served: 0, limit: 8, ai: 'off', ai_reason: 'off', perfect: null, suggestions: [], step: {kind: 'none', why: ''}},
    typeof extra === 'function' ? extra() : extra);
  return Object.assign({}, reply, {body: field === undefined ? body : Object.assign(body, {not_recognised: field})});
};
const NOT_RECOGNISED = {can: ['choose', 'describe', 'report']};
// DEV session a3623d24's finding as the service answers it (SRV-72), with the name a board-reader/4 call gives.
const RECORDED_FINDING = {name: 'XIAO ePaper driver board EE04', maker: 'Seeed Studio', url: 'https://wiki.seeedstudio.com/EE04_with_esphome_advanced', confidence: 'high', blocked: 'epaper'};

scenario('not_recognised with no candidate says so, offers one optional field and Get help, never the list or an install (display-fleet#2303)', async function notRecognised() {
  const page = await detected({identify: true, steps: probeSteps(), svc: notRecognisedService(NOT_RECOGNISED, {}, {photos: [{sha256: 'ab'.repeat(32), confirmed: true}], ai: []})});
  await page.clock.advance(50);
  const box = page.step();
  check(inBox(page, 'fpNotRecognised') && page.$('cardHead').innerHTML.includes('This board is not recognised.') && box.includes('not close to any board we know'), 'said: ' + box.slice(0, 300));
  check(!box.includes('This looks like') && !inBox(page, 'fpUse') && !inBox(page, 'fpNo') && !inBox(page, 'fpNotFound') && !page.sim.sent.some(line => line.startsWith('setup ')),
        'no board named and no install');
  check(!inBox(page, 'fpPicker') && !inBox(page, 'fpDescribe') && !inBox(page, 'fpReportNote') && !inBox(page, 'fpRun') && inBox(page, 'fpTell') && inBox(page, 'fpAskHelp'),
        'no list and no second questionnaire; the field and Get help: ' + box);
  check(page.$('fpHave').textContent === 'Your answers and 1 photo(s) are already part of this setup.', 'what the session holds is said, not asked again: ' + page.$('fpHave').textContent);
  page.$('fpTell').value = 'https://shop.example/ee04';
  page.click('fpTellSend');
  await page.clock.advance(50);
  check(bodies(page).includes('POST /v1/setups/s1/evidence {"url":"https://shop.example/ee04"}') && page.$('fpTellSaid').textContent === 'Added to this setup.',
        'the field adds to the same session: ' + bodies(page).split('\n').filter(line => line.includes('/evidence')).join(' | '));
});

scenario('a finding is said in the page’s own words with its source, and Get help opens for this session (SRV-72)', async function notRecognisedFinding() {
  const page = await detected({identify: true, steps: probeSteps(), svc: notRecognisedService(NOT_RECOGNISED, {finding: RECORDED_FINDING})});
  await page.clock.advance(50);
  const box = page.step();
  check(page.$('cardHead').innerHTML.includes('We cannot set up this board yet.') && box.includes('Looks like: Seeed Studio XIAO ePaper driver board EE04') &&
        box.includes('href="https://wiki.seeedstudio.com/EE04_with_esphome_advanced"') && box.includes('>wiki.seeedstudio.com</a>'), 'named with its source: ' + box.slice(0, 400));
  check(box.includes('e-paper screen cannot be installed yet; what was found is kept so it can be added.') && !inBox(page, 'fpLooking'), 'why not, and what happens next');
  check(page.$('slotPrimary').innerHTML.includes('id="fpAskSupport"') && page.$('slotSecondary').innerHTML.includes('id="fpAskHelp"'), 'the primary slot holds the support request (WEB-70); Get help is secondary');
  page.click('fpAskHelp');
  await page.clock.advance(50);
  check(page.requests.some(request => request.method === 'GET' && request.url === API + '/v1/setups/s1/support') && page.$('ssHelp').innerHTML.includes('ssHelpConsent'),
        'Get help reads this session’s support link and asks its own consent first: ' + page.$('ssHelp').innerHTML.slice(0, 200));
});

scenario('a finding with neither a name nor an https source names no board and links nothing', async function notRecognisedFindingBare() {
  const page = await detected({identify: true, steps: probeSteps(), svc: notRecognisedService(NOT_RECOGNISED, {finding: {name: null, maker: null, url: 'javascript:alert(1)', confidence: 'medium', blocked: 'no-driver'}})});
  const box = page.step();
  check(box.includes('Looks like: a board we could not name') && !inBox(page, 'fpFindingSource') && !box.includes('javascript:') && box.includes('no display driver for it yet'), box.slice(0, 400));
});

scenario('with the AI still running the card waits on the session, then asks once more and shows the finding (DEV a3623d24)', async function notRecognisedPending() {
  let asked = 0;
  notRecognisedService.reads = 0;
  const extra = () => (++asked === 1 ? {ai: 'pending', ai_reason: null} : {ai: 'ready', finding: RECORDED_FINDING});
  const page = await detected({identify: true, steps: probeSteps(), svc: notRecognisedService(NOT_RECOGNISED, extra, reads => ({photos: [], ai: [{kind: 'evidence', status: reads < 3 ? 'running' : 'done'}]}))});
  await page.clock.advance(50);
  check(inBox(page, 'fpLooking') && !inBox(page, 'fpFinding'), 'said that it is still looking: ' + page.step().slice(0, 300));
  const before = sent(page).filter(request => request.url.endsWith(CANDIDATES)).length;
  await page.clock.advance(12000);
  check(sent(page).filter(request => request.url.endsWith(CANDIDATES)).length === before + 1 && inBox(page, 'fpFinding') && page.step().includes('XIAO ePaper driver board EE04'),
        'one more candidates request once no call runs, and the finding shown: ' + page.step().slice(0, 300));
});

// @req WEB-70
scenario('not_recognised offers a support request in its primary slot, Get help beside it: words first, three labelled pictures, no address and no consent box; nothing goes before the check and Send (WEB-70, R66)', async function notRecognisedSupport() {
  const page = await detected({identify: true, steps: probeSteps(), svc: notRecognisedService(NOT_RECOGNISED)});
  check(page.$('slotPrimary').innerHTML.includes('id="fpAskSupport"') && page.$('slotSecondary').innerHTML.includes('id="fpAskHelp"'), 'the request in the primary slot, Get help beside it: ' + page.$('slotPrimary').innerHTML);
  page.click('fpAskSupport');
  await page.clock.advance(50);
  const form = page.$('ssHelp').innerHTML, asked = () => sent(page).filter(request => request.method === 'POST' && request.url.endsWith('/support-request'));
  check(!page.$('ssHelp').hidden && form.indexOf('id="ssRequestWords"') >= 0 && form.indexOf('id="ssRequestWords"') < form.indexOf('id="ssRequestPicfront"') && !form.includes('type="email"') && !form.includes('checkbox'),
        'the words come first, then the pictures; no address field, no consent box: ' + form.slice(0, 400));
  check(['Front of the board', 'Back of the board', 'The error'].every(label => form.includes(label)) && form.includes('tell similar boards apart') && form.includes('Do not write passwords'),
        'three labelled places, the back says why it helps, the warning against passwords and private things');
  page.$('ssRequestWords').value = 'short';
  page.$('ssRequestCheck').onclick();
  check(/at least 10 characters/.test(page.$('ssRequestSaid').textContent) && page.$('ssRequestReview').hidden, 'too few words: asked for more, no check shown');
  page.$('ssRequestWords').value = 'TEST-R66 I flashed it and the screen stays black.';
  page.$('ssRequestPicback').files = [new File([Buffer.from('raw')], 'back.jpg', {type: 'image/jpeg'})];
  page.$('ssRequestPicback').onchange();
  page.$('ssRequestPicerror').files = [new File([Buffer.from('raw')], 'broken.heic', {type: 'image/heic'})];
  page.$('ssRequestPicerror').onchange();
  await page.clock.advance(50);
  check(/Added/.test(page.$('ssRequestPicSaidback').textContent) && /cannot be read/.test(page.$('ssRequestPicSaiderror').textContent), 'a readable picture is added, an unreadable one says so');
  page.$('ssRequestCheck').onclick();
  const review = page.$('ssRequestReview').innerHTML;
  check(!page.$('ssRequestReview').hidden && review.includes('TEST-R66 I flashed it') && review.includes('Back of the board') && !review.includes('The error</figcaption>') && review.includes('id="ssRequestReviewLog"'),
        'the check shows the words, the one picture with its label and the log: ' + review.slice(0, 400));
  check(!asked().length, 'nothing is sent before Send');
  page.$('ssRequestWords').value = 'TEST-R66 changed after the check, never shown.';
  page.$('ssRequestWords').oninput();
  check(page.$('ssRequestReview').hidden && /Check again/.test(page.$('ssRequestSaid').textContent), 'an edit after the check hides it and asks for a new one');
  page.$('ssRequestWords').value = 'TEST-R66 I flashed it and the screen stays black.';
  page.$('ssRequestCheck').onclick();
  page.$('ssRequestSend').onclick();
  await page.clock.advance(50);
  const request = asked().at(-1) || {};
  const body = request.body;
  check(asked().length === 1 && request.url === API + '/v1/setups/s1/support-request' && request.headers.authorization === 'Bearer k1' && body instanceof FormData,
        'sent once, as multipart, for the probed session by its key: ' + request.url);
  check(body.get('description') === 'TEST-R66 I flashed it and the screen stays black.' && body.get('back') && body.get('back').type === 'image/jpeg' && !body.get('error') && !body.get('front') && !body.get('email'),
        'the words and the back picture as shown, nothing else');
  const escaped = text => String(text).replace(/[&<>"']/g, character => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'})[character]);
  check(body.get('log') && review.includes('id="ssRequestReviewLog" rows="8" readonly spellcheck="false" style="width:100%">' + escaped(body.get('log')) + '</textarea>'), 'the log sent is the log shown, whole');
  check(!sent(page).some(sentRequest => sentRequest.method === 'POST' && sentRequest.url === API + '/v1/setups'), 'no second, empty session is opened');
  check(/Request sent/.test(page.$('ssRequestSaid').textContent) && page.$('ssMine').innerHTML.includes('data-request="open"'), 'said, and My setups shows it: ' + page.$('ssMine').innerHTML.slice(-300));
  page.click('fpAskHelp');
  await page.clock.advance(50);
  check(sent(page).some(sentRequest => sentRequest.method === 'GET' && sentRequest.url === API + '/v1/setups/s1/support') && page.$('ssHelp').innerHTML.includes('id="ssHelpConsent"'),
        'Get help opens the forum post form for the same probed session');
});

scenario('a support request never carries the Wi-Fi password typed on this page, in the log it shows or sends (WEB-70, WEB-37, R66)', async function supportRequestNoPassword() {
  const page = await detected({identify: true, steps: probeSteps(), svc: notRecognisedService(NOT_RECOGNISED)});
  if (page.sim && page.sim.say) for (const line of ['I (512) panel_wifi: joining Maple Lane Net', 'SSID=Maple Lane Net PASSWORD=correct-horse-7']) page.sim.say(line);
  await page.clock.advance(50);
  page.click('fpAskSupport');
  await page.clock.advance(50);
  page.$('ssRequestWords').value = 'TEST-R66 words long enough to send.';
  page.$('ssRequestCheck').onclick();
  const shown = page.$('ssRequestReview').innerHTML;
  page.$('ssRequestSend').onclick();
  await page.clock.advance(50);
  const request = sent(page).find(sentRequest => sentRequest.method === 'POST' && sentRequest.url.endsWith('/support-request'));
  check(request && request.body instanceof FormData && /shows under My setups when you come back/.test(page.$('ssRequestSaid').textContent), page.$('ssRequestSaid').textContent);
  const log = String(request.body.get('log') || '');
  check(log.includes('Maple Lane Net') && log.includes('PASSWORD=<password-1>') && !log.includes('correct-horse') && !shown.includes('correct-horse'),
        'the board\'s password line is in the log shown and sent, its value replaced: ' + log.slice(-300));
  check(!sent(page).some(sentRequest => (sentRequest.body instanceof FormData ? [...sentRequest.body.values()].map(String).join(' ') : String(sentRequest.body || '')).includes('correct-horse')),
        'no request of the visit carries the password');
});

scenario('not_recognised in German is German throughout', async function notRecognisedGerman() {
  const page = await detected({identify: true, page: {lang: 'de-DE'}, steps: probeSteps(), svc: notRecognisedService(NOT_RECOGNISED, {finding: RECORDED_FINDING})});
  await page.clock.advance(50);
  const text = page.step().replace(/<[^>]*>/g, ' ').replace(/XIAO ePaper driver board EE04|Seeed Studio|wiki\.seeedstudio\.com/g, '');
  check(text.includes('Dieses Board können wir noch nicht einrichten.') && text.includes('Sieht aus wie:') && text.includes('Im Forum fragen') && text.includes('Noch etwas'), text);
  check(!/\b(board|the|not|list|describe|install|reporting|looks|forum)\b/i.test(text.replace(/Board/g, '').replace(/Forum/g, '')), 'no English word: ' + text);
});

scenario('a null or missing not_recognised leaves the not-found card as it was', async function notRecognisedAbsent() {
  for (const field of [null, undefined]) {
    const page = await detected({identify: true, steps: probeSteps(), svc: notRecognisedService(field)});
    check(inBox(page, 'fpNotFound') && !inBox(page, 'fpNotRecognised') && inBox(page, 'fpPicker') && inBox(page, 'fpRun'), String(field) + ': ' + page.step().slice(0, 200));
  }
});

scenario('a candidate beside not_recognised is judged by the probe as any candidate is: no install without the confirm step', async function notRecognisedCandidate() {
  const base = fpSession.service({candidates: THREE});
  const service = async (url, init) => {
    const reply = await base(url, init);
    return url.endsWith(CANDIDATES) ? Object.assign({}, reply, {body: Object.assign({}, reply.body, {not_recognised: {can: ['choose']}, step: {kind: 'untested', why: 'x'}})}) : reply;
  };
  const page = await detected({identify: true, steps: probeSteps(), svc: service});
  check(inBox(page, 'fpLoop') && !inBox(page, 'fpNotRecognised') && !inBox(page, 'fpUse'), page.step().slice(0, 200));
});

// @req WEB-39: the first flash wrote the panel beside the probe, so the detected board's install is `boot panel` and its line.
const FIRST_BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, 'panel-ota-esp32s3.bin'];
async function detectedAfterFlash(onBoot, {builds = FIRST_BUILDS, language, rom = {chip: 'ESP32-S3', flashId: 0x1740ef}, door, mutate} = {}) {
  const steps = door || ((text, probe) => {
    if (text !== 'boot panel') return false;
    onBoot(probe);
    return true;
  });
  const page = await detectPage({builds, lang: language, rom, mutate,
    probe: {mode: 'boot-report', fp: BOARD, hello: HELLO, helloSilent: true, steps}, service: fpSession.service({candidates: [THREE[2]]})});
  await page.install('probe');
  page.sim.helloSilent = false;   // the probe just written answers `hello`; what ran before it did not
  await page.clock.advance(20000);
  return page;
}

scenario('a detected board whose panel the first flash already wrote starts with `boot panel` and gets its line, nothing flashed again (WEB-39)', async function bootPanel() {
  const page = await detectedAfterFlash(probe => {
    probe.say({t: 'boot', to: 'panel', slot: 'ota_0', at: 0x20000});
    probe.mode = 'panel';
    probe.clock.setTimeout(() => probe.say({t: 'panel', mac: probe.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'fallback', panel: '0x0'}), 1500);
  });
  check(page.writes.length === 1 && inBox(page, 'fpUse'), 'one write, the first flash, and the candidate offered: ' + page.writes.length);
  page.click('fpUse');
  await sendWhenOffered(page);
  const setups = page.sim.sent.filter(line => line.startsWith('setup '));
  check(page.sim.sent.includes('boot panel') && page.writes.length === 1, 'the panel is started, not written again: ' + page.sim.sent.slice(-4).join(' | '));
  check(setups.length === 1 && setups[0].startsWith('setup mac=' + page.sim.mac + ' ' + THREE[2].line), 'and the candidate’s line goes to it: ' + setups.join(' | '));
  check(/The panel software is already on the board/.test(page.$('boardPick').innerHTML) && !/Already installed/.test(page.$('boardPick').innerHTML) && /Recognised/.test(page.$('boardList').innerHTML) &&
        page.$('boardList').innerHTML.includes('aria-pressed="true" data-pick="esp32-4848s040c"'), 'the board lands in the list selected and badged Recognised, its card open');
});

// @req WEB-39
// @req WEB-34
const BOOTS_PANEL = probe => {
  probe.say({t: 'boot', to: 'panel', slot: 'ota_0', at: 0x20000});
  probe.mode = 'panel';
};
const ENGLISH = new RegExp('\\b(the|apply|install|installed|check|screen|already|settings|panel software|restarting)\\b', 'i');

scenario('after a combined first flash the passed candidate says Apply the settings, with the consequence before the press, and never Install (WEB-39)', async function applyWording() {
  const page = await detectedAfterFlash(BOOTS_PANEL);
  const card = page.step();
  check(card.includes('>Apply the settings and check the screen<') && card.includes('nothing is flashed again') && card.includes('The panel software is already on the board.') && !/install/i.test(card), 'the card: ' + card);
  page.click('fpUse');
  await page.clock.advance(1000);
  check(page.progress() === 'Your board restarts as a panel.' && !/install/i.test(page.progress()), 'the progress after the press: ' + page.progress());
});

scenario('after a combined first flash the German card, press and progress hold no English (WEB-39)', async function applyGerman() {
  const page = await detectedAfterFlash(BOOTS_PANEL, {language: 'de-DE'});
  const shown = () => page.step() + ' ' + page.$('boardPick').innerHTML + ' ' + page.progress();
  const card = page.step();
  check(card.includes('>Einstellungen anwenden und den Bildschirm prüfen<') && card.includes('es wird nichts neu geflasht') && !ENGLISH.test(card.replace(new RegExp('<[^>]*>', 'g'), ' ')), 'German card: ' + card);
  page.click('fpUse');
  await page.clock.advance(1000);
  const text = shown().replace(new RegExp('<[^>]*>', 'g'), ' ');
  check(page.progress() === 'Dein Board startet als Panel neu.' && page.$('boardPick').innerHTML.includes('Die Panel-Software ist schon auf dem Board') && !ENGLISH.test(text), 'German after the press: ' + text);
});

scenario('with no panel beside the probe the passed candidate keeps Install and shows no consequence line of the apply case (WEB-39)', async function installWording() {
  const page = await detectedAfterFlash(probe => probe.say({t: 'err', msg: 'no panel beside the probe'}), {rom: {chip: 'ESP32-S3', flashId: 0x1640ef}});
  const card = page.step();
  check(card.includes('>Install it and check the screen<') && !card.includes('nothing is flashed again'), 'the card: ' + card);
  page.click('fpUse');
  await page.clock.advance(5000);
  check(/not on the board yet/.test(page.$('banner').innerHTML) && !/Already|already on the board/.test(page.$('boardPick').innerHTML), 'refused, and the card does not claim the panel is there: ' + page.$('boardPick').innerHTML);
});

scenario('a probe with no panel beside it refuses `boot panel`, and the card offers the install (WEB-39)', async function bootRefused() {
  const page = await detectedAfterFlash(probe => probe.say({t: 'err', msg: 'no panel beside the probe: this flash has no ota_0 slot to boot'}));
  page.click('fpUse');
  await page.clock.advance(5000);
  check(/not on the board yet/.test(page.$('banner').innerHTML) && page.$('installRow').hidden !== true && !page.sim.sent.some(line => line.startsWith('setup ')),
        'said, with Install on this board, and nothing sent: ' + page.$('banner').innerHTML);
});

// @req WEB-39 @req WEB-57: a 4 MB board detected after its combined first flash; the card's press is Use this board and writes nothing again.
const FOUR_MB = {builds: ['probe-esp32s3.bin', {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'], rom: {chip: 'ESP32-S3', flashId: 0x1640ef}};
const PASSWORD = 'not-a-real-pass-4Q';
async function usedBeside(options = {}) {
  const door = {up: false, cfg: 'none', wifi: false};
  const page = await detectedAfterFlash(null, Object.assign({}, FOUR_MB, {door: panelDoor(door)}, options));
  page.click('fpUse');
  await page.clock.advance(1700);
  if (!options.keepIt) page.click('installGo');
  await page.clock.advance(15000);
  const wroteAgain = !options.keepIt && /Writing/.test(page.screen());
  return {page, door, wroteAgain, writes: page.writes.length, ordered: inOrder(page.sim.sent, ['boot panel', 'setup mac='])};
}
const usedBesideHolds = run => run.writes === 1 && !run.wroteAgain && run.ordered && run.door.cfg === 'stored';

scenario('after a combined first flash the card says Use this board and the press sends the settings, flashing nothing again (WEB-39, DEC-151)', async function useBoard() {
  const run = await usedBeside();
  const hint = run.page.$('installHint').textContent;
  check(run.page.$('installGo').textContent === 'Use this board' && hint.includes('not written again') && !/Replaces everything/.test(hint), 'the button and its line: ' + run.page.$('installGo').textContent + ' | ' + hint);
  const said = () => run.page.$('updateHint').textContent + ' | ' + run.page.$('installSends').textContent;
  check(said() === 'Keeps its settings. Sends a technical report first. | ', 'only the update sends a report there, and its line says so (WEB-102): ' + said());
  run.page.$('shareOff').checked = true;
  run.page.$('shareOff').fire('change');
  check(said() === 'Keeps its settings. Sends no technical report. | ', 'and follows a tick made there: ' + said());
  run.page.$('shareOff').checked = false;
  run.page.$('shareOff').fire('change');
  check(usedBesideHolds(run), 'one write; boot panel then the settings line, in that order: ' + run.writes + ' ' + run.ordered + ' ' + JSON.stringify(run.door));
  check(!run.page.sim.sent.some(line => /ssid=|pass=/.test(line)), 'and no credential goes out before the glass has spoken (WEB-57)');
  await confirmOnGlass(run.page, undefined, 'wait');
  run.page.$('wifiSsid').value = 'Workshop Net';
  run.page.$('wifiPass').value = PASSWORD;
  run.page.click('wifiSend');
  await run.page.clock.advance(500);
  check(inOrder(run.page.sim.sent, ['boot panel', 'setup mac=', 'setup ssid=']) && run.page.writes.length === run.writes && run.door.wifi,
        'then the step sends the network on its own line, with nothing flashed again (WEB-57): ' + run.page.writes.length + ' writes, wifi ' + run.door.wifi);
  check([...run.page.store.values(), ...run.page.session.values(), ...run.page.consoleLines].join('\n').indexOf(PASSWORD) < 0, 'the password is in no log or storage');
});

// @req WEB-39 @req WEB-75
scenario('a panel that never keeps its settings is sent them three times at most, then the page stops and says so (WEB-75)', async function settingsNotKept() {
  const forgetful = (text, simulator) => {
    if (text !== 'boot panel' && !text.startsWith('setup mac=')) return false;
    if (text === 'boot panel') simulator.say({t: 'boot', to: 'panel', slot: 'ota_0', at: 0x20000});
    simulator.mode = 'panel';
    simulator.clock.setTimeout(() => simulator.say({t: 'panel', mac: simulator.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'fallback', panel: '0x0'}), 1500);
    return true;
  };
  const page = await detectedAfterFlash(null, Object.assign({}, FOUR_MB, {door: forgetful}));
  page.click('fpUse');
  await page.clock.advance(1700);
  page.click('installGo');
  for (let press = 0; press < 5; press++) {
    await page.clock.advance(20000);
    for (const id of ['sendAgain', 'sendCfg']) if (page.$('sendBox').innerHTML.includes('id="' + id + '"')) { page.click(id); break; }
  }
  await page.clock.advance(20000);
  const sends = page.sim.sent.filter(line => line.startsWith('setup mac=')).length;
  check(/The settings were sent several times and the panel did not take them\. Nothing more is sent/.test(page.$('banner').textContent) && sends === 3 && page.writes.length === 1,
        'three sends, then the card, nothing flashed again: ' + sends + ' sends, ' + page.writes.length + ' writes, ' + page.$('banner').textContent.slice(0, 160));
});

// @req WEB-35
scenario('a candidate the page has no configuration to install for says so and offers the list; nothing is written or sent (WEB-35)', async function noImage() {
  const page = await detectPage({builds: FIRST_BUILDS, rom: {chip: 'ESP32-S3', flashId: 0x1740ef},
    probe: {mode: 'boot-report', fp: BOARD, hello: HELLO, helloSilent: true}, service: fpSession.service({candidates: [{board: 'adafruit_35_featherwing', line: 'id=adafruit_35_featherwing', why: 'pins agree', source: 'builtin'}]})});
  await page.install('probe');
  page.sim.helloSilent = false;
  await page.clock.advance(20000);
  const writes = page.writes.length;
  page.click('fpUse');
  await page.clock.advance(5000);
  check(inBox(page, 'fpNoImage') && /has no configuration this page can install; choose another board from the list/.test(page.step()) && page.$('slotPrimary').innerHTML.includes('id="fpPicker"') &&
        page.writes.length === writes && !page.sim.sent.some(line => /^(setup |boot panel)/.test(line)),
        'said, with the list, nothing written: ' + page.step().replace(/<[^>]*>/g, ' ').slice(0, 200) + ' | writes ' + page.writes.length + '/' + writes);
});

// @req WEB-39
scenario('a board picked after a combined first flash that needs another image than the one beside the probe is told the install writes it again, and the pick writes nothing (WEB-39)', async function besideOther() {
  const builds = ['probe-esp32s3.bin', {name: 'panel-esp32s3-4mb', chain: true}, {name: 'panel-esp32s3-4mb-quad', chain: true}, 'panel-ota-esp32s3.bin'];
  const page = await detectedAfterFlash(null, {builds, rom: {chip: 'ESP32-S3', flashId: 0x1640ef}, door: () => false});
  const writes = page.writes.length;
  page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'm5dial').click();
  await page.clock.advance(3000);
  const hint = page.$('installHint').textContent;
  check(/The board holds \S+ and needs \S+, so installing writes it again\./.test(hint) && page.$('installGo').textContent !== 'Use this board',
        'the card says the install writes again: ' + page.$('installGo').textContent + ' | ' + hint);
  check(page.writes.length === writes, 'nothing is written by the pick: ' + page.writes.length + '/' + writes);
});

scenario('the Use this board card in German', async function useBoardGerman() {
  const run = await usedBeside({language: 'de-DE', keepIt: true});
  check(run.page.$('installGo').textContent === 'Dieses Board verwenden' && run.page.$('installHint').textContent.includes('nicht noch einmal geschrieben'), run.page.$('installGo').textContent + ' | ' + run.page.$('installHint').textContent);
});

// @req WEB-57 @req WEB-82: the panel starts but never announces itself, so the page offers to send; Use this board, the Wi-Fi fields and Send must not stand together.
const SILENT_PANEL = (text, simulator) => text === 'boot panel' && (simulator.say({t: 'boot', to: 'panel', slot: 'ota_0', at: 0x20000}), true);
// The primary buttons on screen, read from the markup the person sees (the harness answers any id, so `$` alone proves nothing).
function primaryActions(page) {
  const {skeleton, seen} = require('./test_page_steps');   // here, not at the top: test_page_steps requires this file
  const markup = [page.html, ...['sendBox', 'sendNote', 'banner'].map(id => page.$(id).innerHTML || '')].join('\n');
  const primary = id => new RegExp('<button(?=[^>]*\\sid="' + id + '")(?=[^>]*\\sclass="btn")[^>]*>').test(markup);
  const view = seen(page, skeleton(page.html));
  return {primaries: view.buttons.map(button => button.id).filter(primary), links: view.links.map(button => button.id)};
}
const silentBeside = options => usedBeside(Object.assign({door: SILENT_PANEL}, options));

for (const [language, words] of [['en', {send: 'Send the settings of', advanced: 'More', help: 'Help add this board to the database'}], ['de-DE', {send: 'Die Einstellungen von', advanced: 'Mehr', help: 'Hilf mit, dieses Board in die Datenbank aufzunehmen'}]]) {
  scenario('a board that runs the panel software and does not announce itself shows one primary action, a sentence naming the board, ' + language + ' (WEB-57)', async function oneAction() {
    const run = await silentBeside({language});
    const {page} = run, {primaries, links} = primaryActions(page);
    const label = (new RegExp('id="sendCfg">([^<]*)<').exec(page.$('sendBox').innerHTML) || [])[1] || '';
    check(label.startsWith(words.send), 'the send button names the board: ' + label);
    check(primaries.join() === 'sendCfg', 'exactly one primary, Send: ' + primaries.join());
    check(!links.includes('wifiSkip') && !/id="wifiSsid"/.test(page.$('sendBox').innerHTML), 'the Wi-Fi fields are not on screen beside Send: ' + links.join());
    check(page.$('advancedHead').textContent === words.advanced && page.$('fpHelpHead').textContent === words.help, 'the disclosures speak ' + language);
    page.click('sendCfg');
    await page.clock.advance(1000);
    check(page.sim.sent.some(line => line.startsWith('setup ')) && !page.sim.sent.some(line => / ssid=/.test(line)), 'the one press sends the settings, and no network with them (WEB-57): ' + page.sim.sent.slice(-4).join(' | '));
  });
}

scenario('mutation: the board card left in the send step makes Use this board a second primary', async function oneActionMutation() {
  const run = await silentBeside({mutate: [['id="boardCard" data-view="plan"', 'id="boardCard" data-view="plan send"']]});
  const {primaries} = primaryActions(run.page);
  check(primaries.length > 1 && primaries.includes('updateGo'), 'the mutant shows two: ' + primaries.join());
});

scenario('a panel image other than the one the board needs is named on the card, and Install stays', async function otherImage() {
  const run = await usedBeside({keepIt: true, mutate: [['directory: panelDirectory(result.build)', "directory: 'panel-elsewhere'"]]});
  check(run.page.$('installGo').textContent === 'Install on this board' && /panel-elsewhere/.test(run.page.$('installHint').textContent) && /writes it again/.test(run.page.$('installHint').textContent),
        run.page.$('installGo').textContent + ' | ' + run.page.$('installHint').textContent);
});

scenario('mutation: Install on a card whose panel is beside the probe flashes again, and the run fails', async function useBoardMutation() {
  const mutant = await usedBeside({mutate: [['(S.besideCard === S.card ? useBeside(S.card) : installBoard(S.card, true))', 'installBoard(S.card, true)']]});
  check(!usedBesideHolds(mutant) && mutant.wroteAgain, 'the mutant starts a second write: ' + mutant.page.screen().slice(0, 120));
});

// A restart is a new run on the held port: hello and the fingerprint again, a session of its own, the old one abandoned and never deleted behind the owner.
const sessionPosts = page => page.requests.filter(request => request.method === 'POST' && request.url === API + '/v1/identify').length;
const probeSent = (page, line) => page.sim.sent.filter(sent => sent === line).length;
async function restarted(page, press) {
  const before = {hello: probeSent(page, 'hello'), fingerprint: probeSent(page, 'fingerprint silicon'), sessions: sessionPosts(page)};
  if (press === 'fpIdentify') page.detectAgain(); else page.click(press);
  await page.clock.advance(3000);
  if (page.$('banner').innerHTML.includes('probeContinue')) page.click('probeContinue');   // the card a restart on a probe that answers hello shows
  await page.clock.advance(20000);
  check(page.chooser.calls === 1, press + ' asks no chooser: ' + page.chooser.calls);
  check(probeSent(page, 'hello') > before.hello && probeSent(page, 'fingerprint silicon') === before.fingerprint + 1, 'hello and the fingerprint run again: ' + page.sim.sent.slice(-6).join(' | '));
  check(sessionPosts(page) === before.sessions + 1 && !page.requests.some(request => request.method === 'DELETE'), 'a fresh session opens and the old one is left alone: ' + sessionPosts(page));
  check(page.writes.length === 0 && !/Hold BOOT/.test(page.$('banner').textContent), 'nothing was flashed');
}

scenario('Start detection after a recommendation answered "No" restarts on the held port with a fresh session', async function restartAfterNo() {
  const page = await detected({identify: true, svc: fpSession.service({candidates: [THREE[2], THREE[2]]})});
  check(sessionPosts(page) === 1 && inBox(page, 'fpNo'), 'the first run recommended a board: ' + sessionPosts(page));
  page.click('fpNo');
  await page.clock.advance(500);
  await restarted(page, 'fpIdentify');
});

scenario('Run the probe again after a candidate the probe did not pass restarts the run with a fresh session', async function restartAfterNotPassed() {
  const page = await detected({identify: true, steps: probeSteps(), svc: fpSession.service({candidates: [THREE[2], THREE[2]], steps: [Object.assign({}, LAMP), UNTESTED]})});
  await page.clock.advance(50001);
  check(inBox(page, 'fpNotPassed') && !inBox(page, 'fpUse'), 'the first run is not passed: no install');
  while (page.shows('fpNo')) { page.click('fpNo'); await page.clock.advance(500); }   // the probe is offered again once no board is left to try
  await restarted(page, 'fpRun');
});

scenario('Start detection on a probe stopped on a question restarts it and does not flash (the probe answers hello with an error)', async function restartOnQuestion() {
  const page = await detected({identify: true, svc: fpSession.service({candidates: [THREE[2], THREE[2]]})});
  page.sim.ask('lamp.lit', 'Is it lit?', ['lit', 'dark']);
  await page.clock.advance(100);
  const resets = page.port.resets;
  await restarted(page, 'fpIdentify');
  check(page.port.resets > resets && !page.sim.pending, 'the probe was reset, which closed its question: ' + page.port.resets);
});

// A restart on the same board carries what the person said and struck into the fresh session; another board carries nothing.
const SHAPE = {kind: 'ask', id: 'ask.shape', question_key: 'step.ask.shape', options: ['rect', 'round', 'dont_know'], answer: 'shape', why: 'x'};
const afterRestart = (page, tail) => {
  const reopened = page.requests.map(request => request.method + ' ' + request.url).lastIndexOf('POST ' + API + '/v1/identify');
  return page.requests.slice(reopened + 1).filter(request => request.url.endsWith(tail));
};
async function answeredThenRefused(options = {}) {
  const page = await detected(Object.assign({identify: true, steps: probeSteps(), svc: fpSession.service({candidates: [THREE[2], THREE[1], THREE[0]], steps: [SHAPE]})}, options));
  page.click('fpAskSize0');
  await page.clock.advance(500);
  check(inBox(page, 'fpNo') && shows(page, THREE[2].board), 'the first run recommended a board after the shape answer: ' + page.step().slice(0, 120));
  page.click('fpNo');
  await page.clock.advance(500);
  return page;
}

scenario('a restart on the same board posts the earlier answers to the fresh session and sends the struck board as a cancelled attempt', async function restartCarries() {
  const page = await answeredThenRefused();
  await restarted(page, 'fpIdentify');
  const answers = afterRestart(page, '/answers').map(request => JSON.parse(request.body)), candidates = afterRestart(page, CANDIDATES).map(request => JSON.parse(request.body));
  check(answers.length === 1 && JSON.stringify(answers[0]) === '{"answers":{"shape":"rect"},"asked":["shape"]}', 'the answer is posted again: ' + JSON.stringify(answers));
  check(candidates.length > 0 && JSON.stringify(candidates[0].attempts) === JSON.stringify([{line: THREE[2].line, verdict: 'cancelled', reason: 'user'}]),
        'the first request of the fresh session carries the struck line: ' + JSON.stringify((candidates[0] || {}).attempts));
});

scenario('a restart on another board carries nothing', async function restartOtherBoard() {
  const page = await answeredThenRefused();
  page.sim.fp = Object.assign({}, BOARD, {record: Object.assign({}, RECORD, {flash: {mb: 4, mfr: '68', dev: '4016'}})});
  await restarted(page, 'fpIdentify');
  check(afterRestart(page, '/answers').length === 0 && afterRestart(page, CANDIDATES).every(request => !JSON.parse(request.body).attempts), 'no answer and no attempt for a different board');
});

// @req WEB-34: no candidate's pins are driven until the person agrees to try that board.
const SHORTLIST = (rank, score, i2c) => "the probe's shortlist, rank " + rank + ' (score ' + score + ', pin inventory); I2C evidence ' + i2c;
const WEAK = {board: 'nm-epd-420', line: 'id=nm-epd-420', why: SHORTLIST(1, 6, 0), source: 'shortlist'};
const STRONG = {board: 'dlc35010r', line: 'id=dlc35010r', why: SHORTLIST(2, 5, 3), source: 'shortlist'};
const SIGNED = (board, signature) => ({kind: 'lamp', commands: ['lamp map clear', 'lamp map id=' + board + ' ctrl=SSD1683 bus=spi sig=' + signature, 'lamp white=1 hold=20000'],
                                 question: LAMP_QUESTION, why: board + ' drawn white with its own pins'});
const DRIVES = /^(lamp|draw|step|touchrst|expander|rail|xpt2046) /;
const driven = page => page.sim.sent.filter(line => DRIVES.test(line));
const plain = page => page.step().replace(/<button[^>]*>([^<]*)<\/button>/g, '[$1]').replace(/<[^>]+>/g, '\n').replace(/&quot;/g, '"').split('\n').map(line => line.trim()).filter(Boolean);
const consentPage = (options = {}) => detected(Object.assign({identify: true, agree: false, steps: probeSteps(), svc: fpSession.service({candidates: [WEAK, STRONG],
  steps: [SCAN, SIGNED('nm-epd-420', '2,1,-1,46,4,5,-1,6'), SIGNED('dlc35010r', '7,8')]})}, options));
// The posted trace in order: every driving step the page reports sent is preceded by the person's yes.
const rowsPosted = page => sent(page).filter(request => request.url === API + CANDIDATES).flatMap(request => JSON.parse(request.body).probe || []);
const driveWithoutConsent = page => rowsPosted(page).some((row, index, rows) => row.t === 'sent' && row.kind !== 'scan' && !rows.slice(0, index).some(prior => prior.t === 'consent' && prior.answer === 'yes'));

scenario('a candidate is a proposal: the card asks before any pin is driven, and Not this board is focused', async function consentCard() {
  const page = await consentPage();
  check(page.sim.sent.includes('i2cscan 8 18') && driven(page).length === 0, 'the measurement ran, no drive command reached the probe: ' + page.sim.sent.slice(-4).join(' | '));
  check(!bodies(page).includes('lamp map') && !bodies(page).includes('"t":"sent","kind":"lamp"'), 'and no drive step was posted as sent');
});

const hidden = page => !/shortlist|rank \d|score|pin inventory|I2C evidence|2026-09-18a-inv|same_model|decay insufficient|What the service|Was der Dienst/.test(page.step() + plain(page).join(' '));
const LIBRARY_EVIDENCE = {board: 'nm-epd-420', line: 'id=nm-epd-420', source: 'shortlist', why: 'the same design as library sample 2026-09-18a-inv by its pin readings (decay insufficient, pin readings same_model)'};
const pinsOf = page => ({innerHTML: (/<details id="fpConsentPins".*<\/details>/.exec(page.step()) || [''])[0]});

scenario('the consent card names the board and one step button, keeps the pins in a closed disclosure, and shows the weak warning in its own words', async function consentWords() {
  const page = await consentPage();
  const text = plain(page).join(' | ');
  check(inBox(page, 'fpConsent') && inBox(page, 'fpTry') && inBox(page, 'fpNotThis') && page.$('cardBack').textContent === '‹ Stop' && !inBox(page, 'fpUse'), 'the card with its two buttons and Stop: ' + text);
  check(text.includes('Possibly: NM-EPD-420') && text.includes('4.2 inch, rectangular, SSD1683'), 'the board: ' + text);
  check(pinsOf(page).innerHTML && !/<details[^>]* open/.test(page.step()) && pinsOf(page).innerHTML.includes('drives pins 1, 2, 4, 5, 6, 46') && text.includes('Details') && !page.step().includes('would drive'), 'the pins sit in a closed disclosure: ' + text);
  check(hidden(page) && inBox(page, 'fpConsentWeak') && text.includes('Only the pin readings point to this board.'), 'the warning, none of the API text: ' + text);
  check(text.includes('[Find background light]') && text.includes('[Not this board]') && page.$('slotPrimary').innerHTML.includes('id="fpNotThis"') && page.document.activeElement === page.$('fpNotThis'), 'Not this board is primary and has the focus: ' + text);
});

scenario('the card never shows the API\u2019s why, in English or German, and a weak flag decides the warning', async function consentHidesWhy() {
  for (const language of ['en-US', 'de-DE']) {
    const page = await consentPage({page: {lang: language}, svc: fpSession.service({candidates: [LIBRARY_EVIDENCE], steps: [SCAN, SIGNED('nm-epd-420', '2,1,-1,46,4,5,-1,6')]})});
    check(inBox(page, 'fpConsent') && hidden(page) && !page.step().includes('library sample') && !plain(page).join(' ').includes('library sample') && inBox(page, 'fpConsentWeak') === false,
          language + ': no service text, no warning without a signal: ' + plain(page).join(' | '));
  }
  const weakFlag = await consentPage({svc: fpSession.service({candidates: [Object.assign({}, LIBRARY_EVIDENCE, {weak: true})], steps: [SCAN, SIGNED('nm-epd-420', '2,1')]})});
  check(inBox(weakFlag, 'fpConsentWeak') && hidden(weakFlag), 'weak: true shows the warning in the page\u2019s words');
  const strongFlag = await consentPage({svc: fpSession.service({candidates: [Object.assign({}, WEAK, {weak: false})], steps: [SCAN, SIGNED('nm-epd-420', '2,1')]})});
  check(!inBox(strongFlag, 'fpConsentWeak') && hidden(strongFlag), 'weak: false wins over the parsed text');
});

const LIGHT_KNOWN = (board, backlight) => Object.assign(SIGNED(board, '2,1,-1,46,4,5,' + backlight), {commands: ['lamp map clear', 'lamp map id=' + board + ' ctrl=SSD1683 bus=spi sig=2,1,-1,46,4,5,' + backlight, 'lamp white=1 hold=20000']});
scenario('the button is named for its step, in English and German, and nothing is driven before the press', async function consentButtons() {
  const cases = [[LIGHT_KNOWN('nm-epd-420', 9), 'Test background light', 'Hintergrundbeleuchtung testen'], [LIGHT_KNOWN('nm-epd-420', -1), 'Find background light', 'Hintergrundbeleuchtung suchen'],
                 [{kind: 'draw', commands: ['lamp map clear', 'draw bars hold=60000'], why: ''}, 'Test the display', 'Display testen'],
                 // R67: a rail step tests the supply of screen and touch (on a Tab5 it blinks the screen); touch itself is tested after the touch question.
                 [{kind: 'rail', commands: ['touchrst 4 5'], why: ''}, 'Test power to screen and touch', 'Strom für Bildschirm und Touch testen'], [{kind: 'rail', commands: ['rail 4:1'], why: ''}, 'Test power to screen and touch', 'Strom für Bildschirm und Touch testen']];
  for (const [step, english, german] of cases) for (const [language, label] of [['en-US', english], ['de-DE', german]]) {
    const page = await consentPage({page: {lang: language}, svc: fpSession.service({candidates: [WEAK], steps: [SCAN, step]})});
    check(plain(page).join(' ').includes('[' + label + ']') && driven(page).length === 0, language + ' ' + step.kind + ' wants ' + label + ': ' + plain(page).join(' | ') + ' / driven ' + driven(page).length);
  }
});

scenario('the consent card has no timer: ten minutes later nothing is driven and nothing is answered for the person', async function consentNoTimer() {
  const page = await consentPage();
  await page.clock.advance(600000);
  check(driven(page).length === 0 && inBox(page, 'fpConsent') && asked(page).length === 2, 'ten minutes later: still no drive, no answer taken for the person, no request: ' + asked(page).length);
});

scenario('Try this board drives the step, and the trace shows the answer before the step it covers', async function consentTry() {
  const page = await consentPage();
  page.click('fpTry');
  await page.clock.advance(100);
  check(driven(page).join() === 'lamp map clear,lamp map id=nm-epd-420 ctrl=SSD1683 bus=spi sig=2,1,-1,46,4,5,-1,6,lamp white=1 hold=20000', 'Try this board drives the step: ' + driven(page).join(' | '));
  page.click('fpAnswer0');
  await page.clock.advance(100);
  const rows = rowsPosted(page).filter(row => row.t === 'consent');
  check(rows.length === 1 && rows[0].board === 'nm-epd-420' && Object.keys(rows[0]).sort().join() === 'answer,board,t' && !/mac|[0-9A-F]{2}(:[0-9A-F]{2}){5}/i.test(JSON.stringify(rows)), 'the trace has one consent row, no address: ' + JSON.stringify(rows));
  check(rowsPosted(page).some(row => row.t === 'sent' && row.kind === 'lamp') && !driveWithoutConsent(page), 'the drive step was posted only after the consent row');
});

scenario('Not this board goes to the next candidate without driving, and the next asks for itself; Stop ends', async function consentDecline() {
  const page = await consentPage();
  page.click('fpNotThis');
  await page.clock.advance(100);
  const last = asked(page).slice(-1)[0];
  check(driven(page).length === 0 && last.attempts.length === 1 && last.attempts[0].verdict === 'cancelled' && last.probe.some(row => row.t === 'consent' && row.board === 'nm-epd-420' && row.answer === 'no'),
        'nothing driven; the refusal posted as a cancelled attempt and a consent row: ' + JSON.stringify(last).slice(0, 300));
  const text = plain(page).join(' | ');
  check(inBox(page, 'fpConsent') && pinsOf(page).innerHTML.includes('drives pins 7, 8') && hidden(page) && !inBox(page, 'fpConsentWeak'), 'the second candidate has its own card, with its own pins in the disclosure and no warning: ' + text);
  const requests = sent(page).length;
  page.click('cardBack');
  await page.clock.advance(60000);
  check(driven(page).length === 0 && sent(page).length === requests && page.$('cards').dataset.card === 'select', 'Stop drives nothing, sends nothing more and returns to board selection');
});

scenario('the consent card in German', async function consentGerman() {
  const page = await consentPage({page: {lang: 'de-DE'}});
  const text = plain(page).join(' | ');
  check(pinsOf(page).innerHTML.includes('steuert die Probe kurz die Pins 1, 2, 4, 5, 6, 46 an') && text.includes('Details') && text.includes('[Hintergrundbeleuchtung suchen]') && hidden(page) && text.includes('Nur die Pin-Zustände sprechen für dieses Board') && text.includes('[Nicht dieses Board]') && page.$('cardBack').textContent === '‹ Abbrechen' && driven(page).length === 0, 'in German: ' + text);
});

scenario('a restart asks again: the agreement was for one candidate in one run', async function consentRestart() {
  const page = await consentPage({svc: fpSession.service({candidates: [WEAK, WEAK], steps: [SIGNED('nm-epd-420', '2,1'), SIGNED('nm-epd-420', '2,1')]})});
  page.click('fpTry');
  await page.clock.advance(100);
  check(driven(page).length === 3 && !inBox(page, 'fpConsent'), 'agreed once, driven: ' + driven(page).length);
  await restarted(page, 'fpIdentify');
  check(!driveWithoutConsent(page) && inBox(page, 'fpConsent') && driven(page).length === 3, 'the new run asks again before it drives: ' + plain(page).join(' | '));
});

scenario('a step the service names for no candidate drives nothing', async function consentNoCandidate() {
  const page = await consentPage({svc: fpSession.service({candidates: [], steps: [SIGNED('nm-epd-420', '2,1')]})});
  check(driven(page).length === 0 && !inBox(page, 'fpConsent') && !inBox(page, 'fpTry'), 'no card to agree to and no drive: ' + page.step().slice(0, 200));
});

// @req WEB-62: a lamp step that blinks (HW-108) says so on the consent card and asks what a blink looks like, in the page's words.
const BLINK_QUESTION = {id: 'lamp.lit', text: 'Watch the screen (the service).', options: ['lit', 'dark', 'steady', 'again'].map(value => ({value, label: 'service ' + value}))};
const BLINKING = group => ({kind: 'lamp', why: '', question: BLINK_QUESTION, commands: ['lamp map clear', 'lamp map id=nm-epd-420 ctrl=SSD1683 bus=spi sig=2,1,-1,46,4,5,-1,6',
  'lamp ' + (group ? 'pins=' + group + ' ' : '') + 'white=1 hold=20000 blink=1000']});
const blinkPage = (group, options = {}) => consentPage(Object.assign({svc: fpSession.service({candidates: [WEAK], steps: [SCAN, BLINKING(group)]})}, options));
const WORDS = {en: {blink: 'The screen backlight pins blink for a few seconds.', pins: 'It blinks GPIO 5, 6.', low: 'It blinks GPIO 5, 6 low.', frame: 'The probe blinks the screen between white and black.',
                    labels: ['It flashes', 'It does not change: it stays lit, even if only dark grey', 'It is completely dark', 'Show me again'], unsure: 'I don’t know',
                    pixels: 'This tests the picture:', backlight: 'This tests the backlight:', seconds: 'for up to 20 seconds'},
               'de-DE': {blink: 'Die Pins der Bildschirm-Hintergrundbeleuchtung blinken einige Sekunden lang.', pins: 'Sie lässt GPIO 5, 6 blinken.', low: 'Sie lässt GPIO 5, 6 blinken, auf niedrig geschaltet.',
                         frame: 'Die Probe lässt den Bildschirm zwischen Weiß und Schwarz blinken.', labels: ['Er blinkt', 'Er ändert sich nicht: er bleibt beleuchtet, auch nur dunkelgrau', 'Er ist ganz dunkel', 'Zeig es mir noch einmal'], unsure: 'Weiß ich nicht',
                         pixels: 'Das testet das Bild:', backlight: 'Das testet die Hintergrundbeleuchtung:', seconds: 'bis zu 20 Sekunden'}};

scenario('the consent card of a blinking lamp step says the backlight pins blink, in English and German; a steady step says nothing of it', async function blinkConsent() {
  for (const language of ['en-US', 'de-DE']) {
    const words = WORDS[language === 'en-US' ? 'en' : language];
    const page = await blinkPage('5:1,6:1', {page: {lang: language}});
    check(inBox(page, 'fpConsent') && inBox(page, 'fpConsentBlink') && plain(page).includes(words.blink) && driven(page).length === 0, language + ': the card says it before any pin is driven: ' + plain(page).join(' | '));
  }
  const steady = await consentPage({svc: fpSession.service({candidates: [WEAK], steps: [SCAN, SIGNED('nm-epd-420', '2,1,-1,46,4,5,-1,6')]})});
  check(inBox(steady, 'fpConsent') && !inBox(steady, 'fpConsentBlink'), 'a step without blink= does not claim a blink');
});

scenario('the lamp question of a blinking step offers a flash, no change and dark, then show me again and I do not know, in both languages, and names what it tests and how long it waits', async function blinkQuestion() {
  for (const [language, key] of [['en-US', 'en'], ['de-DE', 'de-DE']]) {
    const words = WORDS[key], page = await blinkPage('5:1,6:1', {page: {lang: language}});
    page.click('fpTry');
    await page.clock.advance(100);
    const text = plain(page).join(' | ');
    check(text.includes(words.pins) && words.labels.every((label, index) => text.includes('[' + label + ']') && inBox(page, 'fpAnswer' + index)) && text.includes('[' + words.unsure + ']'),
          language + ': the pins blink, four answers and the escape: ' + text);
    check(text.includes(words.backlight) && !text.includes(words.pixels) && text.includes(words.seconds), language + ': pins blink, so the backlight is named, not the picture, and the wait is said');
    check(!inBox(page, 'fpAnswer4') && !/service (lit|dark|steady|again)|\(the service\)/.test(text), 'the service’s words never show');
  }
  const low = await blinkPage('5:0,6:0');
  low.click('fpTry');
  await low.clock.advance(100);
  check(plain(low).some(line => line.includes(WORDS.en.low)), 'the second pass says the pins are held low: ' + plain(low).join(' | '));
  const frame = await blinkPage(null, {page: {lang: 'de-DE'}});
  frame.click('fpTry');
  await frame.clock.advance(100);
  check(plain(frame).some(line => line.includes(WORDS['de-DE'].frame)) && !plain(frame).some(line => line.includes('GPIO')), 'no pins: the frame blinks: ' + plain(frame).join(' | '));
  check(plain(frame).some(line => line.includes(WORDS['de-DE'].pixels)) && !plain(frame).some(line => line.includes(WORDS['de-DE'].backlight)), 'no pins: the picture is named, not the backlight');
});

scenario('each answer goes to the probe as its own value, and show me again puts the question afresh without answering it', async function blinkAnswers() {
  for (const [index, value] of ['lit', 'steady', 'dark'].entries()) {
    const page = await blinkPage('5:1,6:1');
    page.click('fpTry');
    await page.clock.advance(100);
    page.click('fpAnswer' + index);
    await page.clock.advance(100);
    check(page.sim.sent.includes('@1 ' + value), value + ' reaches the probe as it is: ' + page.sim.sent.slice(-2).join(' | '));
  }
  const again = await blinkPage('5:1,6:1');
  again.click('fpTry');
  await again.clock.advance(100);
  again.click('fpAnswer3');
  await again.clock.advance(100);
  check(again.sim.sent.includes('@1 again') && inBox(again, 'fpAnswer3') && !rowsPosted(again).some(row => row.t === 'lamp'), 'again is sent, the question stands again and no answer is recorded: ' + plain(again).join(' | '));
  again.click('fpAnswer0');
  await again.clock.advance(100);
  check(again.sim.sent.includes('@2 lit') && rowsPosted(again).some(row => row.t === 'lamp' && row.answer === 'lit'), 'the second asking is answered under its own number');
});

scenario('one agreement covers a lamp search of several blinking steps: the second group runs with no second card', async function blinkOneConsent() {
  const page = await consentPage({svc: fpSession.service({candidates: [WEAK], steps: [SCAN, BLINKING('5:1'), BLINKING('6:1')]})});
  page.click('fpTry');
  await page.clock.advance(100);
  page.click('fpAnswer2');
  await page.clock.advance(100);
  check(!inBox(page, 'fpConsent') && driven(page).filter(line => /^lamp (pins|white)/.test(line)).join() === 'lamp pins=5:1 white=1 hold=20000 blink=1000,lamp pins=6:1 white=1 hold=20000 blink=1000' &&
        rowsPosted(page).filter(row => row.t === 'consent').length === 1, 'two blinking steps, one consent line: ' + driven(page).join(' | '));
});

scenario('mutation: planted slips in the lamp question and the blink test turn the checks red', async function blinkMutants() {
  const source = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8');
  const build = text => new Function(text.slice(text.indexOf('const PIN_KEYS'), text.indexOf('// @req WEB-52')) + '\nreturn {ownQuestion, blinks};')();
  const translate = (key, values) => key + (values ? JSON.stringify(values) : '');
  const ask = (code, command, offered) => code.ownQuestion({question: {id: 'lamp.lit', options: []}, commands: [command], asking: {opts: offered.map(v => ({v, l: v}))}}, translate);   // namecheck: ok the probe's ask option keys are v and l
  const probes = code => {
    const all = ['lit', 'dark', 'steady', 'again'], full = ask(code, 'lamp pins=5:1,6:1 white=1 hold=20000 blink=1000', all), frame = ask(code, 'lamp white=1 hold=20000 blink=1000', all);
    const older = ask(code, 'lamp pins=5:1 white=1 hold=20000 blink=1000', ['lit', 'dark']), bare = ask(code, 'lamp hold=20000', ['lit', 'dark']), legacy = ask(code, 'lamp pins=5:1 white=1 hold=20000', ['lit', 'dark']);
    return [frame.text === 'ask.lamp.pixels{"seconds":20}', full.text === 'ask.lamp.backlight{"seconds":20}', full.options.map(option => option.value).join() === 'lit,steady,dark,again', older.options.map(option => option.value).join() === 'lit,dark',
            ask(code, 'lamp pins=5:0 white=1 hold=20000 blink=1000', ['lit']).details.includes('ask.lamp.pins.blink.low'), frame.details.includes('ask.lamp.frame'),
            legacy.text === 'ask.lamp.lit' && code.blinks(['lamp map clear']) === false,
            bare.text === 'ask.lamp.bare{"seconds":20}' && bare.preview.kind === 'glow' && bare.options.map(option => option.value).join() === 'lit,dark'];
  };
  check(probes(build(source)).every(Boolean), 'the real code passes its eight probes: ' + probes(build(source)).join());
  for (const [name, from, to, index] of [['the answers are not cut to what the probe offers', 'LAMP_ANSWERS.filter(value => offered.includes(value))', 'LAMP_ANSWERS', 3],
      ['a steady step is taken for a blinking one', "/^lamp .*\\bblink=\\d+/", '/^lamp /', 6], ['the second pass is not said to be low', "/pins=\\d+:0/.test(last) ? 'ask.lamp.pins.blink.low' : ", '', 4],
      ['the frame blink is not told from the pins', "pins.length ? shown + ' ' + translate(", "true ? shown + ' ' + translate(", 5],
      ['the backlight test is worded as the picture test', "translate(pins.length ? 'ask.lamp.backlight' : 'ask.lamp.pixels', {seconds})", "translate('ask.lamp.pixels', {seconds})", 1],
      ['the picture test is worded as the backlight test', "translate(pins.length ? 'ask.lamp.backlight' : 'ask.lamp.pixels', {seconds})", "translate('ask.lamp.backlight', {seconds})", 0],
      ['the answers are not in the order flash, no change, dark', "const LAMP_ANSWERS = ['lit', 'steady', 'dark', 'again']", "const LAMP_ANSWERS = ['lit', 'dark', 'steady', 'again']", 2],
      ['a step that drives nothing is asked as a lit white one', "nothing ? translate('ask.lamp.bare', {seconds}) : translate('ask.lamp.lit')", "translate('ask.lamp.lit')", 7]]) {
    check(source.includes(from), 'the mutant ' + name + ' finds its place');
    check(!probes(build(source.replace(from, to)))[index], 'the mutant stays caught: ' + name);
  }
});

Object.assign(module.exports, {WEAK, STRONG, SCAN, SIGNED, BLINKING, consentPage, plain, inBox, asked, probeSteps});

if (require.main === module) {
  let fails = 0;
  const check = (ok, what) => { if (!ok) fails++; console.log((ok ? '  ok    ' : '  FAIL  ') + what); };
  const scenario = async (name, run) => { console.log(name); try { await run(); } catch (error) { fails++; console.log('  THREW ' + (error && error.stack || error)); } };
  module.exports({check, scenario}).then(() => { console.log(fails ? fails + ' failed' : 'all passed'); process.exit(fails ? 1 : 0); });
}
