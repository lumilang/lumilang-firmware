// @req WEB-25
// @req WEB-26
// @req SRV-28
// @req SRV-29
// @req SRV-30
// @req SRV-33
// @req WEB-30
// @req WEB-32
// @req WEB-34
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
const {PanelSim} = require('./panelsim');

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

// settle() until the page has nothing more to say: a request's answer can start the next one.
async function quiet(P) {
  for (let seen = -1; seen !== P.requests.length;) { seen = P.requests.length; await settle(P); }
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

// Identify my board, against the real service: the page asks for candidates one at a time. Try the one that is the
// board and keep it (Use X); decline any other (all of them with `decline`); with none left, or the board never offered, the picker. Then flash,
// and stop on the proof stage.
async function identify({fp, board, library, decline}) {
  const P = await fpSession({fp: simFp(fp), identify: true, svc: forward(S.public), wait: 60000,
                             env: {BFP_LIBRARY: library, DF_SETUP_API: S.public}});
  await settle(P);
  const offered = [];
  let accepted = false;
  for (let step = 0; step < 10 && !accepted; step++) {
    const shown = (new RegExp('id="fpLoop"[^>]*>.*?<code>([^<]+)</code>').exec(P.$('fpBox').innerHTML) || [])[1];
    if (!shown) break;
    offered.push(shown);
    if (decline || shown !== board) { P.click('fpNo'); await settle(P); continue; }
    P.click('fpTry');
    await P.clock.advance(10);
    P.sim.say({t: 'verdict', panel: 'ok'});
    await settle(P);
    accepted = P.click('fpUse');
  }
  if (!accepted) { P.click('fpPicker'); pickFromList(P, board); }
  await P.clock.advance(10);
  await fpFinish(P);
  await settle(P);
  page = P;
  return {requests: said(P), offered, accepted, proof: proofLine(P),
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

const unescapeHtml = text => String(text || '').replace(new RegExp('&#(\\d+);', 'g'), (whole, code) => String.fromCharCode(+code))
  .replace(new RegExp('&(amp|lt|gt|quot);', 'g'), (whole, name) => ({amp: '&', lt: '<', gt: '>', quot: '"'})[name]);

// WEB-32: the install page's evidence form, against the real service, with no detection: a guess and a listing open a
// session, the page asks for the words-only suggestions, and the phone link is renewed by itself before it expires.
async function evidence({guess, listing}) {
  const real = S.clock.t, start = Date.UTC(2026, 0, 1, 0, 1);   // the page's own clock starts on 2026-01-01
  S.clock.t = start;
  const P = loadPage({page: 'install.html', makeSim: clock => new PanelSim(clock, {}), env: {DF_SETUP_API: S.public}, service: forward(S.public)});
  await P.ready;
  await quiet(P);
  P.$('ssDetails').open = true;
  P.$('ssDetails').ontoggle();
  await quiet(P);
  P.$('ssGuess').value = guess;
  P.$('ssListing').value = listing;
  P.$('ssSend').onclick();
  await quiet(P);
  const session = JSON.parse(P.store.get('df.identify') || '[]')[0] || null;
  const live = P.$('ssLive').innerHTML, text = id => unescapeHtml((new RegExp('id="' + id + '"[^>]*>([^<]*)<').exec(live) || [])[1]);
  const before = {suggest: text('ssSuggest'), ai: text('ssAi'), said: text('ssSaid'), link: /<code>([^<]*\/u\/[^<]*)<\/code>/.exec(P.$('ssLive').innerHTML)};
  S.clock.t = start + 15.5 * 60000;   // the token lasts 15 minutes from the first request; the page renews 30 s before
  await P.clock.advance(15.5 * 60000);
  await quiet(P);
  const after = /<code>([^<]*\/u\/[^<]*)<\/code>/.exec(P.$('ssLive').innerHTML);
  S.clock.t = real;
  return {session, requests: said(P).filter(request => request.includes('/v1/setups')), suggest: before.suggest, ai: before.ai, said: before.said, asked: answered.filter(reply => reply.path.endsWith('/candidates')).slice(-1).map(reply => ({status: reply.status, suggestions: reply.body && reply.body.suggestions, ai: reply.body && reply.body.ai, reason: reply.body && reply.body.ai_reason, error: reply.body && reply.body.code})),
          first: before.link && before.link[1], renewed: after && after[1]};
}

// The package's matcher on one library, for a fingerprint.
async function match({fp, library}) {
  const bf = await pkg();
  const lib = bf.loadLibrary(JSON.parse(fs.readFileSync(library, 'utf8'))).library;
  const result = bf.match(bf.parseRecord(fp).record, lib, {can: []});
  return {decision: result.decision, best: result.best};
}

async function parse({lines}) {
  const bf = await pkg();
  return lines.map(l => { const p = bf.parseRecord(l); return {ok: p.ok, errors: p.errors}; });
}

const COMMANDS = {
  start, identify, contribute, pick, screen, evidence, match, parse,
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
