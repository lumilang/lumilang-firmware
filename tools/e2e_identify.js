// @req WEB-25
// @req WEB-26
// @req SRV-28
// @req SRV-29
// @req SRV-30
// @req SRV-33
// @req WEB-30
// tools/e2e_identify.py's Node side: lumilang-fleet-api built by its own test factory on PGlite with a test clock, both
// listeners on localhost, and the flashing page (tools/pageharness.js) driven against it. One JSON command per stdin
// line, one `@@E2E {...}` reply per command on stdout.
//
//     node tools/e2e_identify.js <board-fingerprint package dir>

'use strict';
const fs = require('fs');
const path = require('path');
const readline = require('readline');
const {randomBytes} = require('crypto');
const {pathToFileURL} = require('url');
const {loadPage, loadSettled, fpSession, fpFinish} = require('./pageharness');

const PKG_DIR = process.argv[2];
const pkg = () => import(pathToFileURL(path.join(PKG_DIR, 'index.js')).href);
const pending = new Set(), answered = [];
let S = null, page = null;

// Every request the page makes goes to the real listener; settle() waits for the ones in flight.
function forward(base) {
  const go = fpSession.forward(base);
  return (url, init) => {
    const p = go(url, init).then(r => { answered.push({path: new URL(url).pathname, status: r.status, body: r.body}); return r; });
    pending.add(p);
    return p.finally(() => pending.delete(p));
  };
}
async function settle(P) {
  for (let i = 0; i < 100; i++) {
    await Promise.allSettled([...pending]);
    await P.clock.advance(20);
    if (!pending.size) return;
  }
  throw new Error('the page\'s requests never settled');
}

async function start({api}) {
  const load = rel => import(pathToFileURL(path.resolve(api, rel)).href);
  const {asHarness} = await load('test/ashelpers.ts');
  const {PROFILES} = await load('test/oidcmock.ts');
  const {createMaintainerApp} = await load('src/setups/maintain.ts');
  const {FsObjects} = await load('src/setups/objects.ts');
  const clock = {t: Date.UTC(2026, 9, 8, 9)};
  const h = await asHarness(PROFILES[0], {clock});
  const token = randomBytes(24).toString('hex');
  const m = createMaintainerApp({db: h.db, objects: new FsObjects(h.objectsDir), token, now: () => clock.t,
                                 self: new URL('https://maintain.example.test')});
  const counted = {n: 0};
  h.app.addHook('onRequest', async () => { counted.n++; });
  const url = async app => { await app.listen({host: '127.0.0.1', port: 0}); return 'http://127.0.0.1:' + app.server.address().port; };
  S = {h, m, clock, counted, public: await url(h.app), maintain: await url(m)};
  return {public: S.public, maintain: S.maintain, token};
}

// A library sample's fp as the page harness's probe answers it: silicon, then each section when asked.
function simFp(fp) {
  const {pins, decay, temp_dc, i2c, ...record} = fp;
  return Object.assign({record}, pins === undefined ? {} : {pins}, decay === undefined ? {} : {decay}, temp_dc === undefined ? {} : {temp_dc}, i2c === undefined ? {} : {i2c});
}
const said = P => P.requests.map(r => r.method + ' ' + new URL(r.url).pathname);
const proofLine = P => (P.sim.sent.find(l => l.startsWith('proof ')) || '').split(' ');

function pickFromList(P, board) {
  const item = P.$('boardList').querySelectorAll('[data-pick]').find(x => x.dataset.pick === board);
  if (!item) throw new Error('the picker does not offer ' + board);
  item.click();
  if (!P.click('usePick')) throw new Error('no usePick for ' + board);
}

const unesc = s => String(s || '').replace(new RegExp('&#(\\d+);', 'g'), (m, n) => String.fromCharCode(+n))
  .replace(new RegExp('&(amp|lt|gt|quot);', 'g'), (m, k) => ({amp: '&', lt: '<', gt: '>', quot: '"'})[k]);

// The question on screen answered as the board's catalogue entry would (Don't know where it says nothing).
async function answerQuestion(P, attrs) {
  const bf = await pkg(), html = P.$('fpBox').innerHTML;
  const text = unesc((new RegExp('id="fpQ" class="notice"><strong>([^<]*)<').exec(html) || [])[1]);
  const q = bf.QUESTIONS.find(x => x.text === text);
  if (!q) throw new Error('a question the package does not ask: ' + text);
  const aid = bf.outcome(q.id, attrs) || 'dont_know', want = bf.ANSWER_TEXT[aid];
  const button = [...html.matchAll(new RegExp('id="fpA-(\\d+)">([^<]*)<', 'g'))].find(b => unesc(b[2]) === want);
  if (!button) throw new Error('no button "' + want + '" for ' + q.id);
  P.click('fpA-' + button[1]);
  await settle(P);
  return [q.id, aid];
}

// Identify my board, against the real service: answer the first question, skip any further, then use the board
// (Use X when the page matched it, else It's not this board -> the picker), flash, and stop on the proof stage.
async function identify({fp, board, library}) {
  const bf = await pkg();
  const attrs = bf.loadLibrary(JSON.parse(fs.readFileSync(library, 'utf8'))).library.catalogue[board].attrs;
  const P = await fpSession({fp: simFp(fp), identify: true, svc: forward(S.public), wait: 60000,
                             env: {BFP_LIBRARY: library, DF_SETUP_API: S.public}});
  await settle(P);
  const asked = P.$('fpBox').innerHTML.includes('id="fpQ"') ? await answerQuestion(P, attrs) : null;
  if (P.$('fpBox').innerHTML.includes('id="fpSkip"')) { P.click('fpSkip'); await settle(P); }
  const box = P.$('fpBox').innerHTML, best = (new RegExp('<code>([^<]+)</code>').exec(box) || [])[1];
  const accept = box.includes('id="fpAccept"') && best === board;   // the first candidate is the match
  if (accept) P.click('fpAccept');
  else { P.click('fpPicker'); pickFromList(P, board); }
  await P.clock.advance(10);
  await fpFinish(P);
  await settle(P);
  page = P;
  return {requests: said(P), asked, accepted: accept, proof: proofLine(P),
          session: JSON.parse(P.store.get('df.identify') || '[]')[0] || null, scanAsked: P.$('fpProof').innerHTML.includes('Scan this code')};
}

// The phone has scanned: the page's "I scanned it", then the contribution with the photo and the tick box.
async function contribute({photo, maker, model, shop}) {
  const P = page;
  P.click('fpScanned');
  await settle(P);
  if (!P.$('fpContribute').innerHTML.includes('id="fpContribGo"')) throw new Error('no contribution step after the scan');
  P.$('fpMaker').value = maker;
  P.$('fpModel').value = model;
  P.$('fpShop').value = shop;
  P.$('fpPhoto').files = [new File([fs.readFileSync(photo)], path.basename(photo), {type: 'image/png'})];
  const before = P.requests.length, seen = answered.length;
  P.click('fpContribGo');
  await settle(P);
  const unticked = P.requests.length - before;
  P.$('fpLicence').checked = true;
  P.$('fpLicence').onchange();
  P.click('fpContribGo');
  await settle(P);
  return {unticked, requests: said(P).slice(before), answers: answered.slice(seen)};
}

// Pick my board, the whole setup, pointed at the real service: what reaches it is counted there.
async function pick({board, library}) {
  const n = S.counted.n;
  const P = await loadSettled({probe: {mode: 'silent'}, env: {BFP_LIBRARY: library, DF_SETUP_API: S.public}, service: forward(S.public)});
  await P.ready;
  await P.clock.advance(60);
  pickFromList(P, board);
  await P.clock.advance(10);
  const proof = await fpFinish(P);
  await settle(P);
  P.$('fpDigits').value = proof[2];
  P.click('fpDigitsGo');
  await settle(P);
  const health = P.requests.filter(request => new URL(request.url).pathname === '/v1/health').length;   // fpflow.js health(): carries nothing
  return {page: P.requests.length - health, server: S.counted.n - n - health, proof, works: P.$('fpProof').innerHTML.includes('screen works')};
}

// HW-72, WEB-30: a picked board kept on its glass prints its report (as QEMU printed one); the page posts it to the
// real service and acknowledges it to the panel, or, with the opt-out box ticked, sends nothing.
async function screen({board, report, shareOff}) {
  const before = S.counted.n;
  const picked = loadPage({probe: {mode: 'silent'}, env: {DF_SETUP_API: S.public}, service: forward(S.public)});
  await picked.ready;
  await picked.clock.advance(60);
  picked.$('shareOff').checked = !!shareOff;
  pickFromList(picked, board);
  await picked.clock.advance(10);
  await fpFinish(picked);
  picked.sim.say(report);
  await settle(picked);
  const health = picked.requests.filter(request => new URL(request.url).pathname === '/v1/health').length;
  return {posted: said(picked).filter(path => path.endsWith('/v1/screen-reports')).length, server: S.counted.n - before - health,
          panel: picked.sim.sent.filter(line => line.startsWith('screen ') || line.startsWith('setup '))};
}

// The page's local path (no service) and the package's matcher, on one library.
async function local({fp, board, library}) {
  const bf = await pkg();
  const lib = bf.loadLibrary(JSON.parse(fs.readFileSync(library, 'utf8'))).library;
  const m = bf.match(bf.parseRecord(fp).record, lib, {can: []});
  const P = await fpSession({fp: simFp(fp), svc: null, wait: 60000, env: {BFP_LIBRARY: library, DF_SETUP_API: ''}});
  let used = false;
  if (P.click('fpAccept')) { await P.clock.advance(10); used = P.$('nextBox').innerHTML.includes('install-' + board + '.json'); }
  return {pkg: {decision: m.decision, best: m.best}, page: {used, requests: P.requests.length}};
}

async function parse({lines}) {
  const bf = await pkg();
  return lines.map(l => { const p = bf.parseRecord(l); return {ok: p.ok, errors: p.errors}; });
}

const COMMANDS = {
  start, identify, contribute, pick, screen, local, parse,
  clock: async ({advance}) => ({t: (S.clock.t += advance)}),
  sql: async ({q, args}) => (await S.h.db.query(q, args || [])).rows,
  quit: async () => {
    if (S) { await S.m.close(); await S.h.app.close(); await S.h.mock.close(); }
    setImmediate(() => process.exit(0));
    return {};
  },
};

const rl = readline.createInterface({input: process.stdin});
let chain = Promise.resolve();
rl.on('line', line => {
  chain = chain.then(async () => {
    let out;
    try {
      const cmd = JSON.parse(line);
      out = {ok: true, value: await COMMANDS[cmd.do](cmd)};
    } catch (e) { out = {ok: false, error: String((e && e.stack) || e)}; }
    process.stdout.write('@@E2E ' + JSON.stringify(out) + '\n');
  });
});
