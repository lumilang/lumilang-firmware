// @req WEB-101
// @req WEB-111
// One journey's world at the host tier: the built page in headless Chromium, the fake setup service, and a board whose
// console is the firmware built as a Linux process (tools/journeys/panelserve, probe/test/host's backtest).
//
// What the page writes here is a stand-in image; what runs is the firmware. That seam is the point of the tier: the
// console contract is the firmware's own, the bytes of the image are judged where the image is booted for real (QEMU)
// and written for real (a board).
'use strict';
const fs = require('fs');
const path = require('path');
const {AsyncLocalStorage} = require('async_hooks');
const {Rig, Fail, buildSite, makeApi, ROOT} = require('../owner_flows/rig');
const {DeskBoard} = require('./desk_board');
const {Walk} = require('./property');
const {Timing} = require('./timing');
const {WATCHING} = require('./seen');
const {applyPageEdit, sourceGeneration} = require('./patchwork');

const PROBE_BINARY = path.join(ROOT, 'probe', 'test', 'host', 'build', 'backtest');
const PANEL_BINARY = path.join(ROOT, 'tools', 'journeys', 'build', 'panelserve');
const {until, sleep} = require('../owner_flows/scenario');
// The chip families the journeys' stand-in site carries. esp32p4 is here because a board card with no image of its
// chip offers no Install, and then the one thing p4-board-installs exists to judge - the chip the panel announces -
// is never reached.
const SITE_CHIPS = ['esp32s3', 'esp32p4'];

const PSRAM_FUSE = {8: 1, 2: 2};   // MB in the chip's package to its eFuse value, as esptool reads it

class PlantNotRun extends Error {}
const FIRST_ADDRESS = '7c:df:a1:00:00:01';   // the first board on the desk; a second one brings its own

// The stand-in images the page installs, each carrying the project name the desk board boots by.
function standInFirmware(work) {
  const {standInParts, standInImage, csvTable} = require('../pageharness');
  const directory = path.join(work, 'standin');
  fs.mkdirSync(directory, {recursive: true});
  standInParts(directory, {name: 'panel-esp32s3', csv: 'panel/partitions.csv'});
  // The probe is published merged, so written alone it brings its own partition table; the app sits in its first slot.
  const layout = csvTable('panel/partitions.csv'), app = standInImage('0.1.0', 'probe'), merged = Buffer.alloc(layout.app + app.length, 0xff);
  standInImage().copy(merged, 0, 0, 0x20);   // the header alone: with an app description at its head the file reads as a bare app
  layout.bin.copy(merged, 0x8000); app.copy(merged, layout.app);
  fs.writeFileSync(path.join(directory, 'probe.bin'), merged);
  const panel = path.join(directory, 'firmware', 'panel-esp32s3');
  return {panelDirectory: panel, devDirectory: panel, probeImage: path.join(directory, 'probe.bin')};
}

// Each stand-in image says which one it is, in the descriptor's date and time: the wrong chip's or the wrong channel's image is other bytes.
const DESCRIPTOR = Buffer.from([0x32, 0x54, 0xcd, 0xab]), DATE_AND_TIME = 80;
function signImage(file, name) {
  const image = fs.readFileSync(file), at = image.lastIndexOf(DESCRIPTOR);
  if (at < 0) return;   // a table or otadata: every chip's is the same by right
  image.fill(0, at + DATE_AND_TIME, at + DATE_AND_TIME + 32);
  image.write(require('crypto').createHash('sha256').update(name).digest('hex').slice(0, 31), at + DATE_AND_TIME, 'latin1');
  fs.writeFileSync(file, image);
}

// The flash of a board a previous install left a panel on.
function flashWithPanel(directory, flashMb) {
  const flash = Buffer.alloc(flashMb << 20, 0xff);
  const parts = JSON.parse(fs.readFileSync(path.join(directory, 'flasher_args.json'), 'utf8')).flash_files;
  for (const [offset, relative] of Object.entries(parts)) fs.readFileSync(path.join(directory, relative)).copy(flash, Number(offset));
  return flash;
}

// One site per page the journeys share, plus one per planted fault (tools/journeys/mutants.js).
const sites = new Map();
// What one run of a journey is given beside its own options, so several can run at once in one process: `language` and
// `width` of the browser, `mutant` (a fault planted in its page), and `open`, the worlds it has not closed.
const setting = new AsyncLocalStorage();
const settingNow = () => setting.getStore() || {};
const inSetting = (given, body) => setting.run({...given, open: new Set()}, body);
function siteOf(work) {
  const mutant = settingNow().mutant || null;
  const key = (mutant ? 'mutant:' + mutant.from + mutant.to : 'page') + sourceGeneration();
  if (sites.has(key)) return sites.get(key);
  const where = path.join(work, (mutant ? 'site-mutant' : 'site') + sourceGeneration() + '-' + sites.size);
  const plain = 'page' + sourceGeneration();
  let site;
  if (mutant && sites.has(plain)) {   // a copy of the page as it is: a build would stop every other journey's board meanwhile
    fs.cpSync(sites.get(plain).directory, where, {recursive: true});
    site = {...sites.get(plain), directory: where};
  } else site = buildSite(where, {...standInFirmware(work), chips: SITE_CHIPS, tag: signImage});
  if (mutant && !sites.has(plain)) {
    sites.set(plain, {...site, directory: where + '-plain'});
    fs.cpSync(where, where + '-plain', {recursive: true});
  }
  if (mutant) applyPageEdit(path.join(where, site.slug, 'index.html'), mutant);   // 'target gone' when the page moved under the check
  sites.set(key, site);
  return site;
}

// Runs in the page: its dice, thrown the same way in every run, so two runs of a journey ask the same questions in the same order.
function steadyChance() {
  let seed = 20261226;
  Math.random = () => { seed = (seed + 0x6d2b79f5) | 0; let mixed = Math.imul(seed ^ (seed >>> 15), 1 | seed); mixed = (mixed + Math.imul(mixed ^ (mixed >>> 7), 61 | mixed)) ^ mixed; return ((mixed ^ (mixed >>> 14)) >>> 0) / 4294967296; };
}

function needBinaries() {
  const missing = [PANEL_BINARY, PROBE_BINARY].filter(file => !fs.existsSync(file));
  if (missing.length) {
    throw new Fail('NOT RUN: build first — bash tools/journeys/build_panelserve.sh; make -C probe/test/host backtest (' + missing.join(', ') + ')');
  }
}

// `touch`: the simulated finger the probe's host build is given. `alreadySetUp`: a previous install stored this board's own line; `panelInstalled`: it left the panel and no settings.
// `listedWith`: words the list adds to this board's line, wrongly.
// `panelPerson`: panelserve's settings for who stands at the panel's own check. `finger`: how the simulated finger lands, as probe/test/host's SIM_TOUCH_* settings. `chip`: what the ROM loader reports. `boardId`: which board of the fixture is on the desk, for a chip the panel's
// announce has to name.
// Every world still open. A journey that overran its budget is abandoned where it stood, and its browser would
// otherwise stay alive for the rest of the run: the runner closes them all between journeys.
const openHere = () => settingNow().open || new Set();
async function closeEveryWorld() {
  const open = openHere();
  for (const one of [...open]) {
    // A wedged browser must not take the whole run with it: the close is given 15 s and then abandoned.
    const giveUp = new Promise(resolve => setTimeout(resolve, 15000).unref());
    try { await Promise.race([one.stop(), giveUp]); } catch { /* it is going away either way */ }
    open.delete(one);
  }
}

async function world({listedWith = '', work, touch = true, chip = 'ESP32-S3', boardId = null, alreadySetUp = false, panelInstalled = alreadySetUp, service = {}, boards, faults = {}, finger = {}, panelPerson = [], board: given = null, serviceAway = false, psram = 8, usb, browser = null, echoes = false}) {
  const {language, width} = settingNow(), open = openHere();
  if (!given) needBinaries();   // a replayed run brings its own board and needs no firmware built
  const {deskBoard, deskSteps} = require('../owner_flows/desk');
  const desk = deskBoard({touch, ...(boardId ? {id: boardId} : {})});
  work = work || require('fs').mkdtempSync(require('path').join(require('os').tmpdir(), 'journeys-'));
  const flash = panelInstalled && !given ? flashWithPanel(standInFirmware(work).panelDirectory, 16) : null;
  const plugged = {chip, flashMb: 16, probeBinary: PROBE_BINARY, probeProfile: 'desk_st7789_s3', panelBinary: PANEL_BINARY, touchMark: touch, touchPart: touch ? 'GT911' : undefined, finger, panelPerson, echoes, psramCap: chip === 'ESP32-S3' ? PSRAM_FUSE[psram] : undefined};
  const board = given || new DeskBoard({...plugged, mac: FIRST_ADDRESS, flash, storedLine: alreadySetUp ? 'setup ' + desk.line : null});
  Object.assign(board.faults, faults);
  board.touch = touch;   // whether a finger can do anything on this board: a claim about its touch is judged by it
  const {BOARDS_FIXTURE} = require('../pageharness');
  const card = {...BOARDS_FIXTURE.boards.find(entry => entry.id === desk.id), id: desk.id};
  const api = makeApi({boards: boards || {cards: [card], lines: {[desk.id]: {setup: desk.line + listedWith, source: 'verified'}}},
                       service: {candidates: [{board: desk.id, line: desk.line, why: 'pins match the bench sample', source: 'verified'}],
                                 steps: deskSteps(desk), ...(typeof service === 'function' ? service(desk) : service)}});
  if (serviceAway) api.mode = 'drop';
  await board.signals(false, true); await board.signals(false, false);   // the cable goes in
  const rig = await Rig.start({site: siteOf(work), board, api, usb});
  rig.api = api;
  await rig.page.evaluateOnNewDocument(steadyChance);
  await rig.page.evaluateOnNewDocument(WATCHING);
  if (language) await rig.page.evaluateOnNewDocument(said => Object.defineProperty(navigator, 'language', {get: () => said}), language);
  if (browser === 'firefox') await rig.page.setUserAgent('Mozilla/5.0 (X11; Linux x86_64; rv:140.0) Gecko/20100101 Firefox/140.0');
  // Android's Chrome: it may name Web Serial, and the page still turns it away as a phone.
  if (browser === 'phone') await rig.page.setUserAgent('Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/143.0.0.0 Mobile Safari/537.36');
  if (browser === 'no serial') await rig.page.evaluateOnNewDocument(() => { delete navigator.serial; delete Navigator.prototype.serial; });
  if (width) await rig.page.setViewport({width, height: 800});
  const {Owner} = require('../owner_flows/owner');
  const owner = new Owner(rig, desk, {trusting: true});
  const timing = new Timing(board, rig);
  const walk = new Walk(rig, board);
  await walk.start();
  const handle = {desk, line: desk.line, boards: [board], board, api, rig, owner, walk, timing, sleep, planted: !!settingNow().mutant,
          stop: async () => { open.delete(handle); handle.walk.stop(); await rig.stop(); },
          // Another board on the same cable, with an address of its own: it runs the panel software and holds no settings, so it speaks at once. What the page says from here on is judged against it.
          swapBoard: async (mac, line) => {
            handle.line = line;
            await rig.unplug();
            handle.walk.stop();
            await handle.board.stop();
            handle.board = rig.board = new DeskBoard({...plugged, mac, flash: flashWithPanel(standInFirmware(work).panelDirectory, 16)});
            handle.board.touch = touch;
            handle.boards.push(handle.board);
            await handle.board.signals(false, true); await handle.board.signals(false, false);
            handle.walk = new Walk(rig, handle.board);
            await handle.walk.start();
            await rig.replug(true);
          }};
  open.add(handle);
  return handle;
}

// ---- what the person does -----------------------------------------------------------------------

async function openPage(world) {
  await world.rig.open();
  if (world.planted && !(await world.rig.page.evaluate(() => globalThis.plantedPageRan === true))) throw new PlantNotRun('the edited page did not run in the browser: ' + world.rig.errors.join(' | '));
  if (!(await world.rig.waitFor('#detectOpen', 15000))) throw new Fail('the page never offered Detect my board');
}

// Press Detect my board, then Start detection, then agree to write the probe.
async function startDetection(world, {beforeStart = null} = {}) {
  const {rig} = world;
  await openPage(world);
  await rig.click('#detectOpen');
  if (!(await rig.waitFor('#fpIdentify', 15000))) throw new Fail('the safety card offered no Start detection');
  if (beforeStart) await beforeStart();
  await rig.click('#fpIdentify');
  if (!(await rig.waitFor('#flashUse', 30000))) throw new Fail('the page never asked to write the probe');
  await rig.click('#flashUse');
  if (!(await until(() => world.board.appRun, 60000))) throw new Fail('nothing booted from what the page wrote');
  if (!/probe/i.test(world.board.appRun)) throw new Fail(`the page wrote the probe and the board booted ${world.board.appRun}`);
}

// Pick a board from the list and press Install or Update, with no probe run first: the owner's path of 2026-12-25.
async function pickFromList(world, boardId, {press = 'installGo', before = null, use = true, opened = false} = {}) {
  const {rig} = world;
  if (!opened) await openPage(world);
  if (!(await rig.waitFor(`[data-pick="${boardId}"]`, 20000))) throw new Fail(`the list offered no board ${boardId}`);
  await rig.click(`[data-pick="${boardId}"]`);
  if (!(await rig.waitFor('#' + press, 15000))) throw new Fail(`the board card offered no ${press === 'updateGo' ? 'Update' : 'Install'}`);
  if (before) await before();
  await world.walk.look();
  await rig.click('#' + press);
  if (use && await rig.waitFor('#flashUse', 20000)) await rig.click('#flashUse');
}

// The person agreeing to each try and answering the probe's pictures until the page offers what `done()` names.
async function answerPicturesUntil(world, done, ms = 120000) {
  const {rig, owner} = world;
  return until(async () => {
    if (await done()) return true;
    const view = await owner.view();
    if (['consent', 'question', 'ask'].includes(view.card)) { const action = owner.policy(view); if (action) await owner.perform(action, view); }
    return false;
  }, ms, 400);
}

// The person taking the page's own test of a picked board: agrees to it, answers each picture from the glass and taps the
// marks. `answer`: said to every picture instead of what the glass shows. `touch`: 'tap', or 'skip' at the first card.
// Returns the card the test ended on: passed (its verdict, whatever the page then calls it), cannot, failed, or null.
async function takeTheTest(world, {answer = null, touch = 'tap', ms = 60000} = {}) {
  const {rig, owner} = world;
  let ended = null;
  await until(async () => {
    for (const [card, name] of [['#fpTestPassed', 'passed'], ['#fpTestCannot', 'cannot'], ['#fpTestFailed', 'failed']]) {
      if (await rig.has(card)) { ended = name; return true; }
    }
    if (await rig.visible(touch === 'skip' ? '#touchSkip' : '#fpTouchTrialFailed')) await rig.clickIfShown('#touchSkip');
    else if (!(await rig.clickIfShown('#repairYes')) && !(await rig.clickIfShown('#testKeep')) && !(await rig.clickIfShown('#touchTry')) && !(await rig.clickIfShown('#fpTouchGo')) && !(await rig.clickIfShown('#testTry'))) {
      const view = await owner.view();
      if (view.card === 'question' && view.question) await owner.perform({do: 'answer', value: typeof answer === 'function' ? answer(view) : answer || view.question.seen}, view);
    }
    return false;
  }, ms, 300);
  return ended;
}

// The person reading the number off the glass of a board nobody can tap, and typing it where the page asks for it.
async function typeTheDigits(world, {ms = 90000, wrongFirst = null} = {}) {
  const {rig, board} = world;
  if (!(await until(() => rig.visible('#fpConfirmDigits'), ms))) throw new Fail('the page never asked for the number on the glass');
  if (!(await until(() => board.glass && board.glass.id === 'digits', 10000))) throw new Fail('the page asked for a number and the glass shows none');
  if (wrongFirst) {
    const right = board.glass.seen;
    await rig.click('#fpConfirmDigits');
    await rig.typeOn(right === '11' ? '22' : '11');
    await rig.click('#fpConfirmGo');
    if (!(await until(() => board.console.some(line => /"t":"confirm","state":"digits","right":false/.test(line)), 10000))) throw new Fail('the panel took a number that is not the one on its glass');
    await wrongFirst();
  }
  await rig.click('#fpConfirmDigits');
  await rig.typeOn(board.glass.seen);
  await rig.click('#fpConfirmGo');
}

// The person taking the offer the detection ends on, and letting the settings go.
async function useTheOffer(world, ms = 120000) {
  const {rig} = world;
  await answerPicturesUntil(world, async () => rig.visible('#fpUse'), ms);
  if (!(await rig.waitFor('#fpUse', 5000))) throw new Fail('the detection ended with no offer to install the board that passed');
  await rig.click('#fpUse');
}

// Waits for `test()`; false on timeout.
module.exports = {inSetting, typeTheDigits, useTheOffer, closeEveryWorld, world, openPage, startDetection, pickFromList, takeTheTest, answerPicturesUntil, until, sleep, Fail, siteOf, PANEL_BINARY, PROBE_BINARY};
