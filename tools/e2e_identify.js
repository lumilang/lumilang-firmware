// @req WEB-25
// @req WEB-26
// @req SRV-28
// @req SRV-29
// @req SRV-30
// @req SRV-33
// @req WEB-30
// @req WEB-32
// @req WEB-34
// @req WEB-43
// tools/e2e_identify.py's Node side: lumilang-fleet-api built by its own test factory on PGlite with a test clock, both
// listeners on localhost, or a fleet API at `api`, and the flashing page (tools/pageharness.js) driven against it, its
// serial port the harness's probe, a QEMU probe or the probe's host build. One JSON command per stdin line, one `@@E2E {...}` reply per command on stdout.
//
//     node tools/e2e_identify.js <board-fingerprint package dir>

'use strict';
const fs = require('fs');
const path = require('path');
const readline = require('readline');
const {randomBytes} = require('crypto');
const {spawn} = require('child_process');
const {pathToFileURL} = require('url');
const {loadPage, loadSettled, fpSession, fpFinish, confirmOnGlass, probeSteps, ProbeSim, standInImage, BUILD} = require('./pageharness');   // namecheck: ok the harness's own exports
const {PanelSim} = require('./panelsim');
const {SimulatedOwner, staticPolicy, deskSteps, askActions, askIdOf} = require('./simulated_owner');
const {answerValue} = require('./pageanswer');

const PKG_DIR = process.argv[2];
const pkg = () => import(pathToFileURL(path.join(PKG_DIR, 'index.js')).href);
const pending = new Set(), answered = [], unreachable = [];
let running = null, page = null, country = 'DE';
let refused = null;   // the first 429 forward() answered, thrown by the next pumpUntil()

// Every request the page makes goes to the real listener; settle() waits for the ones in flight.
function forward(base) {
  const go = fpSession.forward(base);
  return (url, init) => {
    const request = go(url, init).catch(error => {
      unreachable.push(`${new URL(url).pathname} unreachable: ${error.message}${error.cause ? ' (' + (error.cause.code || error.cause.message) + ')' : ''}`);
      throw error;
    }).then(reply => {
      const where = new URL(url).pathname, params = (reply.body && reply.body.params) || {};
      answered.push({path: where, status: reply.status, body: reply.body});
      if (reply.status === 429 && !refused) refused = new Error(`${where} is rate limited: ${params.max} per client, spent until ${params.resetsAt}`);
      return reply;
    });
    pending.add(request);
    return request.finally(() => pending.delete(request));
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
  const harness = await asHarness(PROFILES[0], {clock, setups: {countryOf: () => country, fullReply: !!process.env.E2E_FULL_REPLY}});   // E2E_FULL_REPLY=1: the replies before SRV-113 cut them; `country` command: outside the US the decay runs, inside it the race (WEB-40)
  const token = randomBytes(24).toString('hex');
  const maintainer = createMaintainerApp({db: harness.db, objects: new FsObjects(harness.objectsDir), token, now: () => clock.t,
                                 self: new URL('https://maintain.example.test')});
  const counted = {n: 0};
  harness.app.addHook('onRequest', async () => { counted.n++; });
  const url = async app => { await app.listen({host: '127.0.0.1', port: 0}); return 'http://127.0.0.1:' + app.server.address().port; };
  running = {h: harness, m: maintainer, clock, counted, public: await url(harness.app), maintain: await url(maintainer)};
  return {public: running.public, maintain: running.maintain, token};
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
  item.click();   // its card opens, with Install on this board
}

// A probe process as the page's serial port: its console in real time, the page's lines written to it. Once the page installs
// the panel, a ProbeSim in panel mode answers in its place.
// With `desk`, lamp and draw are the board on the desk's (tools/simulated_owner.js): the page's person answers them, the host build never sees them.
class ProbeProcess {
  constructor(clock, file, args, desk = false) {
    this.process = spawn(file, args, {stdio: ['pipe', 'pipe', 'ignore']});
    Object.assign(this, {panel: new ProbeSim(clock, {mode: 'panel'}), sink: null, sent: [], emitted: [], kind: 'probe', mac: '00:00:00:00:00:00', glass: null});
    if (desk) {
      this.glass = new ProbeSim(clock, {mode: 'silent', steps: deskSteps(null)});
      this.glass.mode = 'desk';   // booted silent; a desk answers lines
      this.glass.attach(line => { this.emitted.push(line); if (this.sink) this.sink(line); });
    }
    let buffer = '';
    this.process.stdout.on('data', data => {
      buffer += data.toString('latin1');
      const lines = buffer.split('\n');
      buffer = lines.pop();
      for (const line of lines.map(text => text.replace(new RegExp('\\r$'), ''))) {
        if (this.kind !== 'probe') continue;
        const said = line.includes('"t":"hello"') ? line.replace(new RegExp('"build":"[0-9a-f]+"'), '"build":"' + BUILD + '"') : line;   // the page's own stand-in probe is the build it keeps
        this.emitted.push(said);
        if (this.sink) this.sink(said);
      }
    });
  }
  get mode() { return this.kind; }
  set mode(kind) {
    this.kind = kind;
    if (kind === 'panel') { this.kill(); this.panel.attach(this.sink); }
  }
  attach(sink) { this.sink = sink; if (this.kind === 'panel') this.panel.attach(sink); }
  detach() { this.sink = null; this.panel.detach(); }
  line(text) {
    this.sent.push(text);
    if (this.kind === 'panel') this.panel.line(text);
    else if (this.glass && (this.glass.pending || new RegExp('^(lamp|draw)\\b').test(text))) this.glass.line(text);
    else this.process.stdin.write(text + '\n');
  }
  say(object) { this.panel.say(object); }
  raw(line) { this.panel.raw(line); }
  reset() {}   // neither QEMU's chip nor the host build sees the port's RTS
  kill() { if (this.process.exitCode === null) this.process.kill('SIGKILL'); }
}

// The probe on QEMU: a PROBE_QEMU image (probe/test/qemu_fp.py), booted until it prints its state.
function qemuProbe(clock, {chip, image}) {
  const architecture = chip === 'esp32c3' ? 'riscv32' : 'xtensa', root = '/opt/esp/tools/qemu-' + architecture;
  const version = fs.readdirSync(root).sort().pop();
  return new ProbeProcess(clock, path.join(root, version, 'qemu', 'bin', 'qemu-system-' + architecture),
    ['-nographic', '-M', chip, '-m', '4M', '-drive', 'file=' + image + ',if=mtd,format=raw', '-serial', 'mon:stdio']);
}
const qemuBooted = probe => probe.emitted.some(line => line.includes('"t":"state"'));
// The probe's host build on a simulated board (probe/test/host `backtest serve PROFILE`): ready at once.
const hostProbe = (clock, {binary, profile}, desk) => new ProbeProcess(clock, binary, ['serve', profile], desk);

// A recorded real-board console as the probe: hello and each fingerprint section answer with the recording's lines, an
// `i2cscan` with the recorded scan of that pair, anything else with an err, as a probe refusing it would.
// lumilang-fleet-api's REPLAY_BUILD (src/setups/sources.ts): its maintainers count a replayed session apart from the board it recorded.
const REPLAY_BUILD = '7265706c61790000';
class ReplayProbe {
  constructor(clock, {console: file}) {
    const lines = fs.readFileSync(file, 'utf8').split('\n').filter(line => line.startsWith('{'));
    const parsed = lines.map(line => JSON.parse(line)), fps = parsed.map((line, index) => [line, lines[index]]).filter(([line]) => line.t === 'fp');
    const lastRecord = test => (fps.filter(([line]) => test(line)).pop() || [])[1];
    const scannedBefore = lines.findIndex(line => line === lastRecord(line => 'i2c' in line));
    this.answers = {
      hello: lines.filter((line, index) => parsed[index].t === 'hello').map(line => line.replace(new RegExp('"build":"[0-9a-f]+"'), '"build":"' + REPLAY_BUILD + '"')),
      '!sync': lines.filter((line, index) => ['board', 'state'].includes(parsed[index].t)).map(line => line.replace('{"t":"board"', '{"t":"board","mac":"02:00:00:00:00:01"')),   // a real board prints its MAC; the recording has it redacted
      'fingerprint silicon': [lastRecord(line => !('pins' in line))], 'fingerprint pins': [lastRecord(line => 'pins' in line && !('decay' in line))],
      'fingerprint decay': [lastRecord(line => 'decay' in line && !('i2c' in line))],
      'fingerprint race': [lastRecord(line => 'pins' in line && !('decay' in line))],   // the recording ran no race alone
      'fingerprint i2c': [...lines.slice(0, Math.max(scannedBefore, 0)).filter((line, index) => parsed[index].t === 'i2cscan'), lastRecord(line => 'i2c' in line)],
    };
    for (const [index, line] of parsed.entries()) if (line.t === 'i2cscan') this.answers['i2cscan ' + line.sda + ' ' + line.scl] = [lines[index]];
    Object.assign(this, {panel: new ProbeSim(clock, {mode: 'panel'}), sink: null, sent: [], emitted: [], kind: 'probe', mac: '00:00:00:00:00:00'});
  }
  get mode() { return this.kind; }
  set mode(kind) { this.kind = kind; if (kind === 'panel') this.panel.attach(this.sink); }
  attach(sink) { this.sink = sink; if (this.kind === 'panel') this.panel.attach(sink); }
  detach() { this.sink = null; this.panel.detach(); }
  line(text) {
    this.sent.push(text);
    if (this.kind === 'panel') { this.panel.line(text); return; }
    const answer = (this.answers[text] || []).filter(Boolean);
    const said = answer.length ? answer : [JSON.stringify({t: 'err', msg: 'not in the recording', cmd: text.slice(0, 40)})];
    setImmediate(() => { for (const line of said) { this.emitted.push(line); if (this.sink) this.sink(line); } });
  }
  say(object) { this.panel.say(object); }
  raw(line) { this.panel.raw(line); }
  reset() {}
}

const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
// The page's virtual clock kept with the wall clock while QEMU and the service answer in real time.
async function pumpUntil(P, test, ms) {
  for (const end = Date.now() + ms; Date.now() < end;) {
    if (refused) { const error = refused; refused = null; throw error; }
    if (test()) return true;
    await sleep(50);
    await P.clock.advance(50);
  }
  return test();
}

const box = page => page.step();
const inBox = (P, id) => box(P).includes('id="' + id + '"');
// The loop waits on the person: a question, an install, or nothing left to offer.
const waiting = page => !pending.size && ['fpAnswer0', 'fpAskSkip', 'fpTry', 'fpUse', 'fpNotPassed', 'fpAgain', 'fpNotFound', 'fpNotRecognised'].some(id => inBox(page, id));
// The card the loop waits on.
const cardOf = page => (inBox(page, 'fpAnswer0') ? 'question' : inBox(page, 'fpAsk') ? 'ask' : inBox(page, 'fpNotFound') ? 'notfound' : inBox(page, 'fpNotRecognised') ? 'notrecognised' : inBox(page, 'fpNotPassed') ? 'untested'
  : inBox(page, 'fpUse') ? 'install' : 'other');

// Install the offered candidate and let the glass judge it, as the panel would (HW-73).
async function installJudged(P, kept) {
  P.click('fpUse');
  await P.clock.advance(10);
  P.sim.mode = 'panel';
  await P.install('panel');
  const mac = P.sim.mac;
  P.sim.say({t: 'panel', mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '480x480'});
  await P.clock.advance(6000);
  P.sim.say({t: 'setup', stored: true, mac, note: 'stored'});
  await P.clock.advance(50);
  P.sim.say({t: 'panel', mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'x', panel: '480x480'});
  await confirmOnGlass(P, kept ? {state: 'kept', input: 'touch'} : {state: 'reverted', input: 'touch', reason: 'timeout', unreached: ['top-left'], back_on: ''});
  await settle(P);
}

// A published page writes its own probe over any build it does not serve (WEB-42): the stand-in on the port is named among its probes, as the one it just wrote would be.
function servingStandIn(html, build) {
  return html.replace(new RegExp('"(probeBuilds|probeCurrent)": \\[(\\s*\\])?', 'g'), (list, key, empty) => `"${key}": [${JSON.stringify(build)}${empty ? ']' : ', '}`);
}

// A page whose serial port is a probe process, booted, with Start detection pressed: a probe answering `hello` is used as it is.
async function serialPage(makeProbe, booted, environment, api, html, probeBuild = BUILD) {
  let probe = null;
  const standIn = name => ({file: name, text: standInImage('0.1.0+testpage', 'probe', probeBuild)});
  const served = [standIn('probe-esp32.bin'), standIn('probe-esp32s3.bin'), {name: 'panel-esp32s3'}, 'panel-ota-esp32s3.bin'];
  const harnessPage = loadPage({html: html && servingStandIn(html, probeBuild), builds: served, makeSim: clock => (probe = makeProbe(clock)), env: environment, service: forward(api)});
  await harnessPage.ready;
  if (harnessPage.$('detectOpen').onclick) harnessPage.click('detectOpen');   // a page from before the cards shows Start detection at once
  if (!(await pumpUntil(harnessPage, () => harnessPage.choice().includes('id="fpIdentify"'), 60000))) throw new Error('Identify never offered');
  if (!(await pumpUntil(harnessPage, () => booted(probe), 300000))) throw new Error('the probe never booted');
  harnessPage.click('fpIdentify');
  await pumpUntil(harnessPage, () => false, 3000);
  // A page published before Start detection connected (2026-10-14) is connected through its own button.
  if (!harnessPage.port.open_ && harnessPage.declared.has('justConnect')) await harnessPage.attach();
  return harnessPage;
}

// One turn of the loop: the question answered, or the shown candidate declined or installed and judged; false when
// the page offers nothing more.
async function turnOnce(P, run) {
  if (!(await pumpUntil(P, () => waiting(P), run.wait))) throw new Error('the loop stalled: ' + box(P).slice(0, 400));
  run.cards.push({card: cardOf(P), step: (answeredSteps().slice(-1)[0] || {}).step || null});
  if (inBox(P, 'fpAnswer0')) {
    run.log.push({answered: box(P).includes('IPS') ? (run.lit ? 'lit' : 'dark') : 'first'});
    P.click(run.lit || !box(P).includes('IPS') ? 'fpAnswer0' : 'fpAnswer1');   // the lamp question: dark unless `lit`; a picture: as drawn
    while (/coloured vertical stripes|third bar|bar on the right/.test(box(P))) P.click('fpAnswer0');   // the bars are three cards, the first answer on each is as drawn
    await pumpUntil(P, () => !inBox(P, 'fpAnswer0'), 30000);
    return true;
  }
  if (inBox(P, 'fpAsk')) { run.log.push({skipped: 'ask'}); P.click('fpAskSkip'); await settle(P); return true; }
  if (inBox(P, 'fpTry')) {
    const named = (new RegExp('id="fpConsent"[^>]*data-board="([^"]+)"').exec(box(P)) || [])[1];
    if (!run.offered.includes(named)) run.offered.push(named);
    if (run.decline || (run.board && named !== run.board)) { run.log.push({declined: named}); P.click('fpNotThis'); } else P.click('fpTry');
    await settle(P);
    return true;
  }
  if (inBox(P, 'fpNotPassed')) { run.log.push({declined: 'not passed'}); P.click('fpNo'); await settle(P); return true; }   // no install before the probe passed
  if (!inBox(P, 'fpUse')) return false;
  const shown = (new RegExp('id="fpLoop"[^>]*data-board="([^"]+)"').exec(box(P)) || [])[1];
  if (!run.offered.includes(shown)) run.offered.push(shown);
  if (run.decline || (run.board && shown !== run.board)) { run.log.push({declined: shown}); P.click('fpNo'); await settle(P); return true; }
  const kept = !run.left.length || run.left.shift() === 'kept';
  await installJudged(P, kept);
  run.log.push({installed: shown, kept});
  run.accepted = kept;
  return true;
}

// The page as the simulated owner's world (tools/simulated_owner.js): what the person sees, and what the person can do.
const cardKinds = [['fpAnswer0', 'question'], ['fpAsk', 'ask'], ['fpTry', 'consent'], ['fpUse', 'install'], ['fpNotPassed', 'untested'], ['fpNotFound', 'notfound'], ['fpNotRecognised', 'notrecognised']];
const lastReply = () => (answered.filter(reply => reply.path.endsWith('/candidates') && reply.body).slice(-1)[0] || {}).body || {};
const candidatesAnswered = () => answered.filter(reply => reply.path.endsWith('/candidates')).length;
const shownBoard = page => (new RegExp('id="fp(?:Consent|Loop)"[^>]*data-board="([^"]+)"').exec(box(page)) || [])[1] || ((lastReply().candidates || [])[0] || {}).board || null;

function ownerWorld(page, journal) {
  const pendingAsk = () => page.sim.pending || (page.sim.glass && page.sim.glass.pending);
  return {
    now: () => page.clock.now,
    journal: () => journal,
    snapshot() {
      const reply = lastReply(), candidate = (reply.candidates || [])[0] || {}, ask = pendingAsk(), kind = cardKinds.find(([id]) => inBox(page, id));
      const card = ask && inBox(page, 'fpAnswer0') ? 'question' : (kind ? kind[1] : 'other');
      const inches = (new RegExp('([0-9.]+) inch').exec(box(page)) || [])[1];
      return {card, candidate: shownBoard(page), inches: inches === undefined ? null : Number(inches), line: String((reply.step || {}).line || candidate.line || ''), stepId: candidatesAnswered(),
        step: reply.step && reply.step.commands ? {kind: reply.step.kind, commands: reply.step.commands.map(String)} : null,
        question: card === 'question' ? {id: ask.id, options: ask.opts.slice()} : null, ask: card === 'ask' ? {id: askIdOf(box(page))} : null, why: (reply.step || {}).why || '',
        pickable: page.$('boardList').querySelectorAll('[data-pick]').map(item => item.dataset.pick), records: (page.sim.emitted || []).length, sent: journal.length};
    },
    async consent(yes) {
      page.click(inBox(page, 'fpTry') ? (yes ? 'fpTry' : 'fpNotThis') : 'fpNo');
      await settle(page);
    },
    async answer(value) {
      const ask = pendingAsk();
      answerValue(page, ask.id, value);
      await pumpUntil(page, () => !pendingAsk(), 30000);
      await settle(page);
    },
    async install(kept) { await installJudged(page, kept); },
    ...askActions(page, () => settle(page)),
    async pick(board) { page.click('fpPicker'); pickFromList(page, board); await page.clock.advance(10); await fpFinish(page); await settle(page); },
    async probe(line) { page.sim.line(line); await page.clock.advance(50); },
    async wait(ms) { await page.clock.advance(ms); await settle(page); },
  };
}

// The loop with the simulated owner in the person's place: the policy reads the view, the environment audits and acts. Returns the score and the questions asked.
async function ownerLoop(page, run, options, turns) {
  const journal = [], original = page.sim.line.bind(page.sim);
  page.sim.line = text => { journal.push({line: text, stepId: candidatesAnswered(), candidate: shownBoard(page)}); return original(text); };
  const owner = new SimulatedOwner(ownerWorld(page, journal)).reset(options.truth, {seed: options.seed}), policy = staticPolicy(options.truth, options), asked = [];
  for (let turn = 0; turn < turns && !owner.finished; turn++) {
    if (!(await pumpUntil(page, () => waiting(page), run.wait))) throw new Error('the loop stalled: ' + box(page).slice(0, 400));
    const view = owner.observe(), action = policy(view);
    run.cards.push({card: cardOf(page), step: (answeredSteps().slice(-1)[0] || {}).step || null});
    if (!action) break;
    if (action.do === 'answer') asked.push({id: view.question.id, value: action.value, commands: view.step ? view.step.commands : []});
    if (action.do === 'consent' && view.candidate && !run.offered.includes(view.candidate)) run.offered.push(view.candidate);
    const result = await owner.act(action);
    if (result.refused) throw new Error('the environment refused ' + JSON.stringify(action) + ': ' + result.refused);
    run.log.push(Object.assign({}, action));
    if (action.do === 'install' && action.kept) run.accepted = true;
  }
  return Object.assign(owner.score(), {asked, drives: journal.filter(entry => /^(lamp|draw|rail|step|touchrst|expander|xpt2046)\b/.test(entry.line) && !entry.line.startsWith('lamp map')).map(entry => entry.line)});
}

// Identify my board against a service: the page asks it for one step at a time and does it. Probe steps run on the
// probe (QEMU, the host build, a recorded console, or the harness's for `fp`); a lamp question is answered dark (`lit` lit), or every question by `owner`, a simulated person (tools/simulated_owner.js); a confirm step for
// `board`, or every one without `board`, is installed and judged by `verdicts` in turn (then kept); any other is declined.
// Kept nowhere: the picker, when `board` is given. Stops on the proof stage. `cards`: each card the loop waited on, with the
// step of the answer behind it.
async function identify({fp: fingerprint, board, library, decline, api, qemu, host, replay, page: published, verdicts = [], lit = false, turns = 80, owner}) {
  if (host || replay || owner) { answered.length = 0; unreachable.length = 0; }   // one process runs several loops: each judges its own answers
  const harnessPage = await identifyPage({fingerprint, library, api, qemu, host, replay, published, desk: !!owner});
  const run = {offered: [], log: [], cards: [], left: verdicts.slice(), accepted: false, board, decline, lit, wait: qemu ? 900000 : 120000};
  let ownerScore = null;
  try {
    if (owner) ownerScore = await ownerLoop(harnessPage, run, owner, turns);
    else for (let turn = 0; turn < turns && !run.accepted && (await turnOnce(harnessPage, run)); turn++);
    if (!run.accepted && board) { harnessPage.click('fpPicker'); pickFromList(harnessPage, board); await harnessPage.clock.advance(10); await fpFinish(harnessPage); await settle(harnessPage); }
  } finally { if (harnessPage.sim.kill) harnessPage.sim.kill(); }
  const {offered, log, accepted, cards} = run;
  page = harnessPage;
  const printed = (harnessPage.sim.emitted || []).filter(line => new RegExp('^\\{"t":"(fp|i2cscan)"').test(line));
  const identified = (answered.find(reply => reply.path === '/v1/identify') || {}).status || null;
  const attempts = harnessPage.requests.filter(request => request.url.endsWith('/candidates')).flatMap(request => JSON.parse(request.body || '{}').attempts || []);
  return {requests: said(harnessPage), offered, accepted, log, cards, printed, identified, attempts, sent: harnessPage.sim.sent || [], steps: answeredSteps(), records: recordKinds(harnessPage.sim.emitted), proof: proofLine(harnessPage),
          answersPosted: harnessPage.requests.filter(request => request.url.endsWith('/answers')).map(request => JSON.parse(request.body)), photosUploaded: harnessPage.requests.filter(request => request.url.endsWith('/evidence') && typeof request.body !== 'string').length,
          refused: [...answered.filter(reply => reply.status >= 400 && !(reply.status === 403 && reply.path.endsWith('/probe'))).map(reply => `${reply.path} ${reply.status}`), ...unreachable],
          macSent: harnessPage.requests.filter(request => /"mac"|([0-9a-f]{2}:){5}[0-9a-f]{2}/i.test(request.body || '')).map(request => request.url),
          session: JSON.parse(harnessPage.store.get('df.identify') || '[]')[0] || null, scanAsked: harnessPage.$('fpProof').innerHTML.includes('Scan this code'), owner: ownerScore};
}

// The page against the local service or `api`, its probe QEMU's, the host build's or the harness's answering `fp`.
async function identifyPage({fingerprint, library, api, qemu, host, replay, published, desk}) {
  const base = api || running.public, environment = Object.assign({DF_SETUP_API: api ? 'https://fleet-api.stand-in.local' : base}, library ? {BFP_LIBRARY: library} : {});
  const html = published ? fs.readFileSync(published, 'utf8') : undefined;   // a published page's own bytes, else one built here
  if (qemu) return serialPage(clock => qemuProbe(clock, qemu), qemuBooted, environment, base, html);
  if (host) return serialPage(clock => hostProbe(clock, host, desk), () => true, environment, base, html);
  if (replay) return serialPage(clock => new ReplayProbe(clock, replay), () => true, environment, base, html, REPLAY_BUILD);
  return fpSession({fp: simFp(fingerprint), identify: true, svc: forward(base), wait: 60000, env: environment, steps: desk ? deskSteps(probeSteps()) : probeSteps(), agree: !desk, page: {html: html && servingStandIn(html, BUILD)}});
}

// Each candidates answer the service gave: its status, candidate, lines served and the step it named.
const answeredSteps = () => answered.filter(reply => reply.path.endsWith('/candidates') && reply.body).map(reply =>
  ({status: reply.status, candidate: ((reply.body.candidates || [])[0] || {}).board || null, served: reply.body.served, step: reply.body.step || null}));

// How many records of each kind the probe printed.
function recordKinds(lines) {
  const count = {};
  for (const line of lines) {
    const kind = (new RegExp('^\\{"t":"(\\w+)"').exec(line) || [])[1];
    if (kind) count[kind] = (count[kind] || 0) + 1;
  }
  return Object.entries(count);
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
  const n = running.counted.n;
  const P = await loadSettled({probe: {mode: 'silent'}, env: {BFP_LIBRARY: library, DF_SETUP_API: running.public}, service: forward(running.public)});
  await P.ready;
  await P.clock.advance(60);
  pickFromList(P, board);
  await P.clock.advance(10);
  const proof = await fpFinish(P, {state: 'kept', input: 'keys'});
  await settle(P);
  const health = P.requests.filter(request => new URL(request.url).pathname === '/v1/health').length;   // fpflow.js health(): carries nothing
  return {page: P.requests.length - health, server: running.counted.n - n - health, proof, works: P.$('ssHelp').hidden === false};   // Get help follows the check (WEB-37)
}

// HW-72, WEB-30: a picked board kept on its glass prints its report (as QEMU printed one); the page posts it to the
// real service and acknowledges it to the panel, or, with the opt-out box ticked, sends nothing.
async function screen({board, report, shareOff}) {
  const before = running.counted.n;
  const picked = loadPage({probe: {mode: 'silent'}, env: {DF_SETUP_API: running.public}, service: forward(running.public)});
  await picked.ready;
  await picked.clock.advance(60);
  picked.$('shareOff').checked = !!shareOff;
  pickFromList(picked, board);
  await picked.clock.advance(10);
  await fpFinish(picked);
  picked.sim.say(report);
  await settle(picked);
  const health = picked.requests.filter(request => new URL(request.url).pathname === '/v1/health').length;
  return {posted: said(picked).filter(path => path.endsWith('/v1/screen-reports')).length, server: running.counted.n - before - health,
          panel: picked.sim.sent.filter(line => line.startsWith('screen ') || line.startsWith('setup '))};
}

const unescapeHtml = text => String(text || '').replace(new RegExp('&#(\\d+);', 'g'), (whole, code) => String.fromCharCode(+code))
  .replace(new RegExp('&(amp|lt|gt|quot);', 'g'), (whole, name) => ({amp: '&', lt: '<', gt: '>', quot: '"'})[name]);

// WEB-32: the install page's evidence form, against the real service, with no detection: a guess and a listing open a
// session, the page asks for the words-only suggestions, and the phone link is renewed by itself before it expires.
async function evidence({guess, listing}) {
  const real = running.clock.t, start = Date.UTC(2026, 0, 1, 0, 1);   // the page's own clock starts on 2026-01-01
  running.clock.t = start;
  const P = loadPage({page: 'install.html', makeSim: clock => new PanelSim(clock, {}), env: {DF_SETUP_API: running.public}, service: forward(running.public)});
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
  const before = {suggest: text('ssSuggest'), said: text('ssSaid'), link: /<code>([^<]*\/u\/[^<]*)<\/code>/.exec(P.$('ssLive').innerHTML)};
  running.clock.t = start + 15.5 * 60000;   // the token lasts 15 minutes from the first request; the page renews 30 s before
  await P.clock.advance(15.5 * 60000);
  await quiet(P);
  const after = /<code>([^<]*\/u\/[^<]*)<\/code>/.exec(P.$('ssLive').innerHTML);
  running.clock.t = real;
  return {session, requests: said(P).filter(request => request.includes('/v1/setups')), suggest: before.suggest, said: before.said, asked: answered.filter(reply => reply.path.endsWith('/candidates')).slice(-1).map(reply => ({status: reply.status, suggestions: reply.body && reply.body.suggestions, ai: reply.body && reply.body.ai, reason: reply.body && reply.body.ai_reason, error: reply.body && reply.body.code})),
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
  clock: async ({advance}) => ({t: (running.clock.t += advance)}),
  sql: async ({q, args}) => (await running.h.db.query(q, args || [])).rows,
  country: async ({code}) => { country = code; return {}; },
  quit: async () => {
    if (running) { await running.m.close(); await running.h.app.close(); await running.h.mock.close(); }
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
      refused = null;
      out = {ok: true, value: await COMMANDS[cmd.do](cmd)};
    } catch (e) { out = {ok: false, error: String((e && e.stack) || e)}; }
    process.stdout.write('@@E2E ' + JSON.stringify(out) + '\n');
  });
});
