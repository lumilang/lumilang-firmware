// @req WEB-24
// @req WEB-25
// @req WEB-26
// @req WEB-28
// @req WEB-30
// @req WEB-34
// @req WEB-81
// @req WEB-37
// @req WEB-39
// @req WEB-40
// The flashing page's identification, questions, identify session, soft confirmation, screen proof and contribution
// (probe/FINGERPRINT.md §0, §5, §7.2). Inlined into FLOW_JS at __FP_JS__; makeFingerprint(env) reaches everything
// outside itself through env, so the page wires it and the harness drives it. The package and the importer arrive as
// window.BoardFingerprint / window.BoardImport from module scripts, read lazily: a module loads after this script.
// Pick my board sends nothing to the identify service; Identify my board records the session, and the service alone
// ranks and orders. Either way the glass's verdict on the configuration is reported unless the opt-out box is ticked (WEB-30).

const HEX16 = new RegExp('^[0-9a-f]{16}$');
// Real boards print a 9-digit hello build, not the documented 16; a record's `build` stays HEX16 (the service's parser).
const PROBE_HASH = new RegExp('^[0-9a-f]{9,16}$');
// Deletes what the service holds of the sessions this browser started; one it did not take is kept, marked, for the next load.
async function eraseRecords(records, only) {
  const elsewhere = await records.elsewhere(), wanted = held => !only || (held.del ? only !== 'unshared' : temporary(held) && !elsewhere.has(held.id));
  const list = records.sessions().filter(wanted), gone = new Set();
  for (const held of list) if (await records.call('DELETE', '/v1/identify/' + encodeURIComponent(held.id), null, held.key)) gone.add(held.id);
  const failed = new Set(list.map(held => held.id).filter(id => !gone.has(id)));   // the list is read again: a new session may have come meanwhile
  records.keep(records.sessions().filter(held => !gone.has(held.id)).map(held => (failed.has(held.id) ? Object.assign({}, held, {del: true}) : held)));
  return (gone.size ? (gone.size === 1 ? records.say('deleted') : records.say('deleted.many', {n: gone.size})) : '') +
    (failed.size ? ' ' + records.say('delete.failed', {n: failed.size}) : '');
}
// @req WEB-119 - an unshared record goes, unless the person sent a request, a help thread or a contribution with it.
const temporary = held => !!held.unshared && !held.request && !held.support && !held.given;
// Each tab holds a browser lock per search it runs, so another tab does not delete a search under way; the lock ends with the tab.
function openSearches(locks) {
  const own = new Set(), name = 'df.identify ';
  return {
    open(id) { own.add(id); if (locks) locks.request(name + id, () => new Promise(() => {})); },
    async elsewhere() {
      const {held} = locks ? await locks.query().catch(() => ({held: []})) : {held: []};   // a browser that refuses to say: the promise to delete goes first
      return new Set(held.map(lock => lock.name).filter(lock => lock.startsWith(name)).map(lock => lock.slice(name.length)).filter(id => !own.has(id)));
    },
  };
}

// The browser's list of sessions, as the flow changes it; `flow.session` is the one under way.
function sessionRows({env, flow, queue, sessions, call, say, keep}) {
  const searches = openSearches(env.locks), marked = began => env.shareOff() || !!began || undefined;
  const heldSession = change => keep(sessions().map(held => (flow.session && held.id === flow.session.id ? compact(Object.assign({}, held, change)) : held)));
  // "Delete this setup's record", by the stored key, at once; the setup session retries on load what the service did not take.
  async function deleteRecords(only) {
    const said = await eraseRecords({sessions, call, say, elsewhere: searches.elsewhere, keep}, only);
    if (env.recordsChanged) env.recordsChanged();
    return said;
  }
  return {
    heldSession, deleteRecords,
    // @req WEB-119 - an unshared search is over: the service keeps nothing of it, and the person is told.
    async endUnshared() {
      if (!env.shareOff() || !flow.session || !flow.identify || flow.identify.deleted || flow.identify.ended) return;
      const {id, joined} = flow.session; heldSession({unshared: true});
      if (!sessions().some(held => held.id === id && temporary(held))) return;
      Object.assign(flow, {session: null, starting: null}).identify.deleted = true; const said = await deleteRecords(true);
      env.notice(said + (joined && !sessions().some(held => held.id === id) ? ' ' + say('deleted.joined') : '')); env.$('fpDelete').hidden = true;
    },
    addSession(session, key, began) {
      keep(sessions().concat([compact({id: session.id, key, token: session.delete_token, at: new Date().toISOString(), unshared: marked(began)})]));
      searches.open(session.id);
    },
    // @req WEB-119 - the choice counts from the tick on, however the search ends, and no longer once it has ended; one that began unshared stays so.
    shareChanged(joined) {
      if (flow.identify && flow.identify.ended) return;
      const entry = flow.entry;
      if (!flow.session && entry && !entry.unshared && env.shareOff()) { entry.unshared = true; queue.del(entry.client_id); }   // not taken yet: it may not wait for another visit
      if (!flow.session) return;
      if (joined === true) searches.open(flow.session.id);
      if (joined !== true || env.shareOff()) heldSession({unshared: marked(flow.entry && flow.entry.unshared)});
    },
  };
}

// --- @req WEB-119 - the opt-out box ticked: the record says so in its first request ----------------------------------
// The service takes `share` with a fingerprint only on /v1/setups; a record queued before the tick leaves the queue first.
async function openingOf(entry, optedOut, queue, legacy) {
  if (optedOut && !entry.unshared) { entry.unshared = true; await queue.del(entry.client_id); }
  const {body} = entry;
  if (!entry.unshared) return ['/v1/identify', Object.assign({}, body, legacy ? {} : {client_id: entry.client_id, session_key: entry.session_key})];
  return ['/v1/setups', {client: body.client, fingerprint: body.record, record_origin: body.record_origin, answers: body.answers, share: false}];
}
// With the box ticked an earlier visit's queued records wait, and this run's own is tried again from memory.
function toDeliver(queued, flow, optedOut) {
  const own = flow.entry, waiting = own && own.unshared && !flow.session ? [own] : [];
  return optedOut ? waiting.concat(queued.filter(entry => own && entry.client_id === own.client_id)) : waiting.concat(queued);
}
// The service keeps no line and no attempt of an unshared search, so each request repeats them; earlier attempts only when no candidate stands, or it would be passed over.
const REQUEST_LINES = 600;
function repeated(loop, sent, env) {
  if (!env.shareOff()) return sent;
  const told = loop.told, probe = told.probe.concat(sent.probe), standing = ((loop.reply && loop.reply.candidates) || []).length > 0;
  if (probe.length > REQUEST_LINES) env.log('[' + (probe.length - REQUEST_LINES) + ' older probe lines are no longer sent]');
  return {probe: probe.slice(-REQUEST_LINES), attempts: sent.attempts.length || !standing ? told.attempts.concat(sent.attempts) : []};
}
// A panel from before HW-73 never asks for its check: the proof follows after 25 s, and the page counts the last 15 of them down.
const CHECK_COMES_MS = 10000, CHECK_LEFT_MS = 15000;
function awaitCheck(env, run, never) {
  const waits = next => () => { if (run.confirm && run.confirm.state === 'waiting') next(); };
  run.confirmTimer = env.setTimeout(waits(() => {
    if (env.timeLeft) env.timeLeft(CHECK_LEFT_MS / 1000);
    run.confirmTimer = env.setTimeout(waits(never), CHECK_LEFT_MS);
  }), CHECK_COMES_MS);
}
function checkCame(env, run) { env.clearTimeout(run.confirmTimer); if (env.timeLeft) env.timeLeft(0); }
// @req WEB-115 - the verdict of one install's glass: left standing, the next board was never asked and stood as confirmed.
function forgetVerdict(env, run) {
  env.clearTimeout(run.confirmTimer);
  run.confirm = run.proof = null;
  run.t.screen0 = run.t.screen1 = undefined;
  env.$('fpConfirm').innerHTML = env.$('fpProof').innerHTML = '';
}
// @req WEB-100 - an answered question stays, its answers off, until the next one or ANSWERED_HOLD_MS: quick steps never flip the card to and fro.
const ANSWERED_HOLD_MS = 2500;
function answersOff($, loop, off) { for (let index = 0; index < loop.asked; index++) $('fpAnswer' + index).disabled = off; }
// A card left up while the service is asked takes no second press.
function controlsOff($, loop) {
  answersOff($, loop, true);
  for (const id of ['fpNo', 'fpUnsure']) if ($(id)) $(id).disabled = true;
}
// @req WEB-75 - a question nobody answered in time is asked again on the person's word; the silence decides nothing about the board.
function missedCard(env, {draw, tx, button, running}, again, goOn) {
  running(false); env.waiting(true);
  draw('ask', '<p id="fpMissed">' + tx('loop.missed') + '</p>', {head: tx('loop.missed.head'), primary: button('fpAskAgain', 'loop.missed.again'), secondary: button('fpAskOn', 'loop.missed.on', 'btn ghost')});
  env.$('fpAskAgain').focus();
  env.$('fpAskAgain').onclick = () => { env.waiting(false); again(); };
  env.$('fpAskOn').onclick = () => { env.waiting(false); goOn(); };
}
// @req WEB-34 - a part of the record that came after its wait is no longer missing. True when the record brought only that: the part asked for now is still awaited.
function onlyLate(flow) {
  const still = flow.sectionsMissing.filter(section => !(section in flow.raw)), late = still.length < flow.sectionsMissing.length;
  flow.sectionsMissing = still;
  return late && !(flow.tried[flow.tried.length - 1] in flow.raw);
}
// A check that ran out of time has a short sentence of its own; any other verdict, or none, has not.
const timedOutSaid = (verdict, say) => (verdict && (verdict.reason || 'timeout') === 'timeout' ? say('confirm.timedout') : '');
// What a glass verdict says of the settings that were installed: the attempt to record, and whether the check is over or the person rejected the screen.
function installVerdict(message, touchPassed) {
  const state = message ? message.state : null;
  if (state === 'reverted') {
    const rejected = !['timeout', 'restarted'].includes(message.reason || 'timeout');
    return {result: 'reverted', cause: ['timeout', 'misses', 'digits', 'restarted', 'user'].includes(message.reason) ? message.reason : null, facts: [], rejected, over: rejected};
  }
  if (state !== 'kept') return {result: 'unknown', cause: null, facts: [], rejected: false, over: false};
  if (message.input === 'skipped') return {result: 'unknown', cause: 'user', facts: [], rejected: false, over: true};
  return {result: 'kept', cause: null, facts: message.input === 'touch' || touchPassed ? [{kind: 'touch.answering', value: true, origin: 'measured'}] : [], rejected: false, over: true};
}
function makeFingerprint(env) {
  const {$, esc} = env;
  const B = () => env.win.BoardFingerprint || null;
  const BI = () => env.win.BoardImport || null;
  const SESSIONS_KEY = 'df.identify';
  const WAIT = {silicon: 12000, pins: 15000, decay: 30000, race: 15000, i2c: 15000};
  const F = {active: false, raw: null, want: null, tried: [],
             choice: null, imp: null, session: null, identify: null, t: {}, svcSaid: false, digits: null, proof: null,
             outcome: null, lib: null, rom: {}, gate: null, hello: null, entry: null, legacy: false, noProbe: false,
             sectionsMissing: [], confirm: null, skipNext: false, posted: new Set(), attempt: null, passedLine: null, running: false};
  const Q = makeFpQueue({idb: env.idb, rand: env.rand});
  // A MAC is identity (the fingerprint never tracks): the probe's `board` and the panel's lines print one, so the log loses it.
  const MAC_SHAPED = new RegExp('\\b[0-9a-f]{2}([:-])(?:[0-9a-f]{2}\\1){4}[0-9a-f]{2}\\b', 'gi');
  const now = () => Date.now();
  const identifying = () => !!F.identify && !F.identify.deleted;

  // --- strings: tools/i18n/fingerprint.<lang>.json, English for a missing key ------------------------------------
  // The package's own words win in English for what it owns: the link to what is recorded, and the licence.
  // A package text with a placeholder (licence v1's {operator}) is older than the spec: the catalogue's wording wins.
  const own = key => {
    const v = env.lang === 'en' && B() ? {'choice.link': B().IDENTIFY_LINK_TEXT && B().IDENTIFY_LINK_TEXT + ' →',
                                           'contrib.licence': B().CONTRIBUTION_LICENCE_TEXT}[key] : null;
    return v && !v.includes('{') ? v : null;
  };
  const t = (key, p = {}) => String(own(key) || (env.strings[env.lang] || {})[key] || env.strings.en[key] || key)
    .replace(new RegExp('\\{(\\w+)\\}', 'g'), (m, k) => (k in p ? p[k] : m));
  const tx = (key, p) => esc(t(key, p));
  const button = (id, key, kind, params) => '<button class="' + (kind || 'btn') + '" id="' + id + '">' + tx(key, params) + '</button>';
  // @req WEB-58 @req WEB-59 - every step is drawn by the page's one card call: body, slot buttons and the run so far; a stopped run draws nothing more.
  function stepCard(name, body, parts = {}) {
    env.clearTimeout(loop.hold); loop.hold = null; loop.onStep = false; loop.asked = 0;
    const current = name === 'offer' ? null : trial.job || loop.current, tested = !!current && !!F.passedLine && !F.passedLine.unproven && F.passedLine.board === current.board;
    if (!F.halted) env.step(name, body, Object.assign({summary: summaryHtml(current && (trial.job ? trial.job.name : nameOf(current.board)), tested, loop.said, esc, tx)}, parts));
  }

  // --- the sessions this browser started, kept so "Delete this setup's record" works ------------------------------
  const read = k => { try { return JSON.parse(env.store.getItem(k) || 'null'); } catch (e) { return null; } };
  const write = (k, v) => { try { env.store.setItem(k, JSON.stringify(v)); return true; } catch (e) { return false; } };
  const sessions = () => (Array.isArray(read(SESSIONS_KEY)) ? read(SESSIONS_KEY) : []);

  // --- the service: one warning, never a stop --------------------------------------------------------------------
  function svcNote(why, key) {
    if (F.svcSaid) return;
    F.svcSaid = true;
    $('fpSvc').hidden = false;
    $('fpSvc').textContent = t(key || (env.api ? 'svc.down' : 'svc.none'), {why, seconds: why});
  }
  // soft: a 4xx the caller handles itself comes back as {rejected: status}, without the one-time warning.
  async function fetchJson(url, method, body, key, soft) {
    F.late = null;
    let exchange;
    try { exchange = await serviceExchange(env, url, method, body, key); }
    catch (error) { F.late = silenceSaid(t, error); svcNote(F.late || (error && error.message) || 'offline'); return null; }   // @req WEB-75 - the card names the silence
    const response = exchange.response;
    if (response.status === 429) return busy(response);
    if (soft && response.status >= 400 && response.status < 500) return {rejected: response.status};
    if (!response.ok) { svcNote('HTTP ' + response.status); return null; }
    return response.status === 204 ? {} : exchange.body;
  }
  // 429: wait out Retry-After (seconds), identifying here meanwhile; nothing is sent until it has passed.
  function busy(r) {
    const sec = parseInt((r.headers && r.headers.get ? r.headers.get('retry-after') : '') || '60', 10) || 60;
    F.busyUntil = now() + sec * 1000;
    svcNote(String(sec), 'svc.busy');
    return null;
  }
  const call = (method, path, body, key, soft) => (!env.api ? (svcNote('none'), null)
    : F.busyUntil > now() ? null : fetchJson(env.api + path, method, body, key, soft));
  // Every identify body is cut from one buildSetupPayload() output: what it does not allow never leaves.
  function payload() {
    return B().buildSetupPayload({
      client: {kind: 'page', version: env.page}, record: F.raw,
      asked: [], answers: {}, outcome: F.outcome, import: F.imp, timing: timingOf(F.t),
      versions: {page: env.page, probe: F.raw && F.raw.fw, panel: env.panelVersion, library: F.lib && F.lib.version}}).payload;
  }
  // Bring the identify session up to date; on the pick path, or once deleted, nothing is sent.
  async function report(what) {
    if (!B() || !F.raw || !identifying()) return null;
    const p = payload();
    // One session per setup: a report that arrives while the first is starting waits for it.
    if (!(await ensureSession(p)) || env.shareOff()) return null;   // @req WEB-119
    const at = '/v1/identify/' + encodeURIComponent(F.session.id);
    let out = null;
    if (what === 'answers') out = await call('POST', at + '/answers', {answers: p.answers, asked: p.asked}, F.session.key);
    else if (what !== 'detect') {
      out = await call('POST', at + '/outcome', compact(Object.assign({}, p.outcome, proofFields(p.outcome, F.outcome),
        {import: p.import, timing: p.timing, versions: p.versions})), F.session.key);
      if (out && out.test && env.testResult) env.testResult(out.test);  // @dbg
    }
    await probeUpload();
    return out;
  }
  // The session the person opened with what they know (WEB-32) is the one the fingerprint joins, as evidence.
  async function ensureSession(p) {
    const open = !F.session && !F.starting && (F.hardware = env.hardware()) && env.setup && !env.shareOff() && env.setup.joinable(F.hardware);   // @req WEB-119 - an unshared search ends deleted, so it joins none
    if (open) { F.session = {id: open.id, key: open.key, joined: true}; shareChanged(true); }
    if (!F.session) return !!(await (F.starting = F.starting || startSession(p)));
    if (!F.session.joined || F.session.sent) return true;
    if (env.api && !(await gateOpen())) return false;
    F.session.sent = true; $('fpDelete').hidden = false;
    await call('POST', '/v1/setups/' + encodeURIComponent(F.session.id) + '/evidence', evidenceOf(declaredBody(identifyBody(p), F.hello), env.shareOff()), F.session.key, true);
    return true;
  }

  // --- the gate and the queue (WEB-28): nothing is queued for a board that did not say it runs our firmware ------
  // `hello` is asked HELLO_TRIES times, HELLO_EVERY apart: a board just flashed or handed over may still be booting.
  const HELLO_TRIES = 5, HELLO_EVERY = 2500;
  function askHello() {
    F.hello = null;
    F.helloTries = 0;
    F.gate = new Promise(res => { F.gateDone = res; });
    sayHello();
  }
  function sayHello() {
    env.clearTimeout(F.gateTimer);
    if (F.hello) return;
    if (F.helloTries >= HELLO_TRIES) { if (F.gateDone) F.gateDone(null); return; }
    F.helloTries++;
    env.log('[hello ' + F.helloTries + ' of ' + HELLO_TRIES + ']');
    F.gateTimer = env.setTimeout(sayHello, HELLO_EVERY);
    env.send('hello');
  }
  // msg null or another firmware's: nothing yet; a later try or the board's own record may still open the gate. A gate
  // its record opened takes the build a later hello gives.
  function onHello(msg) {
    if (msg && msg.fwk === 'probe') Listen.resume();
    if (!msg || (msg.fwk !== 'probe' && msg.fwk !== 'panel') || (F.hello && (F.hello.build || !msg.build))) return;
    F.hello = {fwk: msg.fwk, build: HEX16.test(String(msg.build)) ? String(msg.build) : null, hashed: PROBE_HASH.test(String(msg.build)), letter: msg.letter === true, draws: Array.isArray(msg.draws) ? msg.draws.filter(bus => typeof bus === 'string') : null};
    env.clearTimeout(F.gateTimer);
    if (F.gateDone) F.gateDone(F.hello);
  }
  async function gateOpen() {
    if (F.gate) await F.gate;
    if (!F.hello) svcNote('', 'gate.none');
    return !!F.hello;
  }

  const identifyBody = built => ({record: Object.assign({}, built.record, deviceExtras(F.raw, F.hello)), answers: built.answers, asked: built.asked, client: compact(built.client)});

  async function startSession(p) {
    if (env.api && !(await gateOpen())) return false;
    const entry = {client_id: Q.uuid(), session_key: Q.sessionKey(), body: declaredBody(identifyBody(p), F.hello), created: new Date().toISOString()};
    if (F.testFor) entry.body.test_for = F.testFor;  // @dbg
    F.entry = entry;
    if (!env.shareOff()) await Q.put(entry);
    return deliver(entry);
  }

  // Deliver a queued record (201, or 200 for a repeat); a service from before client_id refuses unknown keys, so repeat once without them, and no probe body follows.
  async function deliver(e) {
    if (F.inflight && F.inflight.has(e.client_id)) return false;
    (F.inflight = F.inflight || new Set()).add(e.client_id);
    try {
      let r = await call('POST', ...await openingOf(e, env.shareOff(), Q, F.legacy), null, true);
      if (r && r.rejected && !F.legacy && !e.unshared) { F.legacy = true; r = await call('POST', '/v1/identify', e.body, null, true); }
      if (r && r.rejected) { await Q.del(e.client_id); svcNote('HTTP ' + r.rejected); return false; }
      if (!r || !r.session || !r.session.id) { retryLater(); return false; }
      return await landed(e, r);
    } finally { F.inflight.delete(e.client_id); }
  }
  async function landed(e, r) {
    const key = r.session.key || (F.legacy ? null : e.session_key);
    await Q.del(e.client_id);
    if (!key) return false;
    addSession(r.session, key, e.unshared);
    const mine = F.entry && F.entry.client_id === e.client_id;
    if (mine && !identifying()) { await deleteRecords(); return false; }   // deleted while it was starting
    if (!mine) return true;
    F.session = {id: r.session.id, key};
    $('fpDelete').hidden = false; await carryOver(F, loop, call);
    const lib = r.library && typeof r.library === 'object' ? r.library.version : r.library;   // {version, sha256} or a string
    if (lib && F.lib && lib !== F.lib.version && $('fpLibNote')) {
      $('fpLibNote').textContent = t('library.newer', {version: lib, decision: r.decision});
    }
    return true;
  }

  // A record the service has not taken waits in the queue: tried again while the page is open, and on the next load.
  function retryLater() {
    if (F.retryTimer) return;
    F.retries = (F.retries || 0) + 1;
    F.retryTimer = env.setTimeout(flush, Math.min(300000, 15000 * Math.pow(2, F.retries - 1)));
  }
  async function flush() {
    F.retryTimer = null;
    if (!env.api || !F.healthy) return;
    for (const e of toDeliver(await Q.all(), F, env.shareOff())) {
      if (F.busyUntil > now()) { retryLater(); return; }
      const mine = F.entry && F.entry.client_id === e.client_id;
      if (await deliver(e) && mine && F.outcome) report('outcome');   // the session came up late: bring it to where the person already is
    }
  }

  // --- what the probe-level body carries: its console log and the typed events, never a line the page sent ---------
  const G = makeFpLog(now, env.tap);   // namecheck: ok an existing name; this line only adds the tap
  const ms = () => Math.max(0, now() - (F.t.detect0 === undefined ? now() : F.t.detect0));

  // Only a released probe build's body is sent: the service says so too (403), and then the page stops trying.
  async function probeUpload() {
    const h = F.hello, e = F.entry;
    if (env.shareOff() || F.noProbe || F.legacy || !F.session || !h || h.fwk !== 'probe' || !h.build || !e || !(env.probeBuilds || []).includes(h.build)) return;
    if (!F.raw || F.raw.src !== 'probe') return;
    const hash = await env.sha256(JSON.stringify(fpCanonical(e.body.record))), rec = hash.slice(0, 16);
    const events = G.events().map(x => Object.assign({}, x, {rec}));
    const r = await call('POST', '/v1/identify/' + encodeURIComponent(F.session.id) + '/probe',
      {src: 'probe', fwk: 'probe', build: h.build, events, log: G.text().replace(MAC_SHAPED, 'redacted')}, F.session.key, true);
    if (r && r.rejected) F.noProbe = true;
  }

  const {deleteRecords, heldSession, addSession, shareChanged, endUnshared} = sessionRows({env, flow: F, queue: Q, sessions, call, say: t, keep: list => write(SESSIONS_KEY, list)});
  async function deleteNow() {
    if (F.identify) F.identify.deleted = true;
    running(false);
    F.session = null;
    F.starting = null;
    for (const e of await Q.all()) await Q.del(e.client_id);   // what was never delivered is not sent
    const said = await deleteRecords();
    $('fpDelete').hidden = true;
    $('fpContribute').innerHTML = '';
    env.notice(said || t('delete.nothing'));
  }

  // --- the probe way: Identify my board with one line to what it records, or the probe with nothing sent ----------
  // The board list itself is the first stage (WEB-24); this is the detect panel "Can't find your board? Detect it" opens (WEB-35).
  function renderChoice() {
    const svc = env.api && F.healthy;
    $('fpChoice').innerHTML = (svc ? choiceLine(env, tx, F.running) : serviceDownHtml(env.api, F, tx)) + '<p id="fpChoiceMsg" class="after" style="display:block"></p>';
    if (!svc && $('fpHealthAgain')) $('fpHealthAgain').onclick = () => { F.healthChecked = false; F.healthRefused = false; renderChoice(); health().then(flush); };
    if (env.card() !== 'detect') return;   // the slots belong to whichever card is shown
    drawStartSlot($, env, tx, F.running, svc);
    $('slotLink').innerHTML = button('detectTell', 'detect.tell', 'btn ghost');
    if ($('fpIdentify')) $('fpIdentify').onclick = () => busyNow(env) || identify();   // no button while the probe runs or a card asks
    $('detectTell').onclick = () => openDescribe($);
  }
  // @req WEB-35 - the card shows the probe running in place of Start detection, so a second press cannot collide with it.
  function running(on) { if (F.running !== !!on) { F.running = !!on; env.runChanged(); if (B()) renderChoice(); } }
  function identify() {
    F.identify = {at: new Date().toISOString()};
    env.startIdentify();   // marks the page busy before its first await and redraws this card
    $('fpChoiceMsg').textContent = t('choice.started');
  }

  // --- collecting the record, section by section ---------------------------------------------------------------
  function usb() {
    const i = env.portInfo();
    return i && Number.isInteger(i.usbVendorId) ? {vid: i.usbVendorId, pid: i.usbProductId} : null;
  }
  // The ROM's own banner, printed at every reset whatever runs after it (§1): strap and reset reason.
  function onRaw(line) {
    const banner = new RegExp('rst:0x([0-9a-f]+).*boot:0x([0-9a-f]+)', 'i').exec(line);
    if (banner) { F.rom = {rst: parseInt(banner[1], 16), strap: parseInt(banner[2], 16)}; Listen.restarted(); }
  }
  function begin() {
    if (!B() || !identifying()) return false;
    if (sessions().some(temporary)) deleteRecords(true);
    const lr = B().loadLibrary(env.lib);
    F.lib = lr.library || {version: null, boards: {}, catalogue: {}};
    if (!lr.ok) env.log('[board library refused: ' + lr.errors.slice(0, 3).join(', ') + ']');
    // A restart is a new run: the old session is abandoned (still in the browser's list, so its record can be deleted), its steps dropped.
    env.clearTimeout(loop.timer); Object.assign(loop, {told: {probe: [], attempts: []}, pending: [], lines: [], step: null, current: null, reply: null, failures: 0, seen: [], consent: {}, installed: null, probeGone: false, said: [], trace: [], given: [], answered: {}, struck: [], findingWaits: 0, cause: PHOTO_CAUSES[0], carry: F.raw ? {raw: F.raw, answered: loop.answered, struck: loop.struck} : loop.carry});
    Object.assign(F, {halted: false, active: true, raw: null, tried: [], sectionsMissing: [], session: null, starting: null, entry: null, outcome: null, attempt: null, passedLine: null});
    Listen.reset();
    F.testFor = env.testFor ? env.testFor() : null; if (F.testFor) F.choice = null;  // @dbg
    F.t.detect0 = now();
    askHello();
    collect('silicon');
    return true;
  }
  function collect(section) {
    F.want = section;
    F.tried.push(section);
    env.clearTimeout(F.timer);
    F.timer = env.setTimeout(() => stalled(section), WAIT[section]);
    env.status(t('status.reading')); env.left(WAIT[section] / 1000);
    stepCard('probing', '<p class="fpwait">' + tx(section === 'decay' ? 'read.decay' : 'read.now') + '</p>');
    env.send('fingerprint ' + section);
  }
  // No line in time: an older probe (nothing collected) runs as before; otherwise go on with what came.
  function stalled(section) {
    if (!F.active) return;
    env.log('[no fingerprint ' + section + ' from the board]');
    if (!F.raw) { if (F.tried.length < SILICON_TRIES) collect(section); else readDown(); return; }   // only silicon is asked before a record: a restart or a USB re-enumeration is asked again, then said
    F.sectionsMissing.push(section);
    F.want = null;
    collected();
  }
  function endRun(body, parts) { env.clearTimeout(F.timer); env.left(0); F.active = false; running(false); stepCard('probing', body, parts); }
  function readDown() {
    env.status(t('read.down.status')); endRun(...readDownCard({tx, button})); wireWays(); $('fpReadAgain').onclick = () => { if (begin()) running(true); };
  }
  function unsupported() { endRun('<p class="hint" id="fpOld">' + tx('read.old') + '</p>'); }
  function onRecord(line) {
    if (!B()) return;
    const p = B().parseRecord(line);
    if (!p.ok) { env.log('[fingerprint refused: ' + p.errors.join(', ') + ']'); return; }
    if (p.record.src === 'panel') F.panelRecord = JSON.parse(line.slice(line.indexOf('{')));   // for a report sent without one
    onHello({fwk: p.record.src});   // a probe or panel from before `hello` names itself in its record (no build)
    if (!F.active && F.raw) return;
    F.raw = merged(JSON.parse(line.slice(line.indexOf('{'))));
    if (onlyLate(F) || !F.active) return;
    env.clearTimeout(F.timer);
    F.want = null;
    collected();
  }
  // The device's record, plus what the browser knows: usb from getInfo(), the ROM banner where firmware had null.
  function merged(raw) {
    const u = usb();
    if (u && !raw.usb) raw.usb = u;
    for (const k of ['rst', 'strap']) if (raw[k] === null || raw[k] === undefined) if (F.rom[k] !== undefined) raw[k] = F.rom[k];
    if (F.raw) for (const k of ['pins', 'decay', 'i2c', 'temp_dc', 'cpu_mhz']) if (!(k in raw) && k in F.raw) raw[k] = F.raw[k];
    return B().parseRecord(raw).ok ? raw : JSON.parse(JSON.stringify(Object.assign({}, raw, {rst: null, strap: null})));
  }
  // --- after the fingerprint: the service's steps, one at a time (WEB-34) ------------------------------------------
  // The page ranks and orders nothing: each answer names one `step`, which it carries out and answers with the probe's lines, until a candidate is kept or the person stops.
  const Listen = makeListen({env, $, t, button, draw: stepCard, hold: running, lines: () => loop.lines}), Touch = makeTouchWatch(env, () => loop.step, () => renderStep());
  const loop = {places: new WeakMap(), told: {probe: [], attempts: []}, pending: [], lines: [], step: null, current: null, failures: 0, seen: [], consent: {}, installed: null, probeGone: false, touch: null, answered: {}, struck: [], said: [], trace: [], given: [], cause: PHOTO_CAUSES[0]};
  // The record that ends each console verb's work; an `err` ends any of them.
  const STEP_DONE = {i2cscan: 'i2cscan', step: 'step', touchrst: 'touch_reset', expander: 'expander_step', rail: 'rail', lamp: 'lamp', 'lamp map': 'lamp_map',
                     draw: 'draw', display_id: 'tid', xpt2046: 'xpt2046', touch: 'touch'};
  const TOUCH_MS = 90000;   // four marks, each waits 20 s at the probe
  const nameOf = id => boardName(id, env.boards, F.lib);

  // Every section the probe can give, in order, then the session opens; matching is the service's alone. The decay runs
  // only where the service's health said so, else the race alone (WEB-40).
  function collected() {
    const sections = F.raw && F.raw.src === 'probe' ? ['silicon', 'pins', F.decayAllowed ? 'decay' : 'race', 'i2c'] : ['silicon', 'pins'];
    const next = sections.find(section => !F.tried.includes(section));
    if (!F.active) return;
    if (next) { collect(next); return; }
    F.active = false;
    F.t.detect1 = now();
    env.status(t('status.read'));
    env.working(() => report('detect')).then(sessionOrSaid);
  }

  function loopLine(raw, place) {
    const line = probeLineOf(raw);
    if (!line) return;
    loop.places.set(line, place); loop.lines.push(line);
    if (loop.lines.length > 1200) loop.lines.splice(0, loop.lines.length - 1200);
    Listen.line(line); orient.noted(line);
    if (line.t === 'panel' && !('up' in line)) loop.probeGone = true;   // the probe's own map record carries `up`
    if (loop.step) stepLine(loop.step, line);
  }
  // A probe line during a step: its question opens, its record or an `err` ends the console line in flight.
  function stepLine(step, line) {
    if (step.after) step.seen.push(line);
    Touch.note(step, line);
    if (line.t === 'answer') step.missed = step.missed || (line.value === null && /timed out/.test(String(line.note)));
    if (askedAQuestion(line)) { step.asking = line; renderStep(); return; }
    const command = step.commands[step.at] || '';
    const verb = command.startsWith('lamp map') ? 'lamp map' : command.split(' ')[0];
    if (line.t === 'err' || line.t === STEP_DONE[verb]) { step.at++; step.asking = null; sendNext(); }
  }

  async function nextCandidate(extra) {
    if (!identifying() || !F.session) return;
    const sent = takeSent(loop), told = repeated(loop, sent, env);
    if (!extra) { env.waiting(false); if (loop.onStep) controlsOff($, loop); else stepCard('probing', '<p class="fpwait">' + tx('loop.asking') + '</p>'); }
    const reply = await env.working(() => call('POST', '/v1/setups/' + encodeURIComponent(F.session.id) + '/candidates',
      compact({client: Object.assign(compact(payload().client), {lines: 'probe'}), panel: {caps: ['step_ask', 'step_touch', 'step_touch_issue', 'step_display_id']}, share: !env.shareOff(), probe: told.probe.length ? told.probe : null,
               attempts: told.attempts.length ? told.attempts : null, stay: true}), F.session.key, true));
    if (!reply || reply.rejected) {
      loop.lines.unshift(...sent.probe);
      loop.pending.unshift(...sent.attempts);
      if (!extra) loopDown(reply ? 'HTTP ' + reply.rejected : null);
      return;
    }
    loop.told.probe.push(...sent.probe); loop.told.attempts.push(...sent.attempts);
    if (!answerWordsOnly(reply)) { if (!extra) loopDown(t('page.service.noline')); return; }   // @req SEC-33 - none of such an answer is offered or sent
    if (reply.ai_reason === 'failed') svcNote(null, 'svc.ai.failed');   // @req WEB-75 - beside the card, never on it (DEC-141); the search goes on
    if (!extra) renderCandidate(reply);
  }

  // Whatever of a run's ways on a card has: each one wired only where it is drawn.
  function wireWays() {
    if ($('fpPicker')) $('fpPicker').onclick = () => env.showPicker();
    if ($('fpRun')) $('fpRun').onclick = () => runProbe();
    if ($('fpImpGo')) $('fpImpGo').onclick = () => importNow();
  }
  // Back on a run's card is Stop: nothing more is driven, drawn or sent for this run.
  function stop() {
    env.clearTimeout(loop.timer); Touch.clear(); env.clearTimeout(F.timer); env.clearTimeout(loop.hold); loop.asked = 0; env.left(0); loop.step = null; Object.assign(F, {active: false, halted: true});
    if (trial.job) stopTest(); running(false); env.waiting(false);
    Listen.stop();
  }

  const heading = candidate => tx(weakOf(candidate) ? 'loop.possibly' : 'loop.candidate', {name: nameOf(candidate.board)});

  // The one definition of a passed probe (DEC-130): whole record taken, hello answered, and the API's `confirm` step; anything else gets no install.
  // @req WEB-34 - an imported configuration has no `confirm` step, so it needs the probe's half alone.
  const probeRecordWhole = () => !!(F.session && F.hello && F.raw && !F.sectionsMissing.length);
  const probePassed = (candidate, step) => probeRecordWhole() && !!candidate && step.kind === 'confirm' && !!(step.line || candidate.line);

  // @req WEB-73 - the card comes first on an e-paper shortlist, then the reply is drawn as it always was.
  const renderCandidate = reply => (Listen.wanted(reply, F.hello, loop) ? Listen.start(() => renderReply(reply)) : renderReply(reply));
  function renderReply(reply) {
    const candidate = (reply.candidates || [])[0], step = stepOf(reply), probeStep = isProbeStep(step), passed = probePassed(candidate, step);
    loop.reply = reply; loop.trace = rankedTrace(loop.trace, reply, step.kind);
    loop.current = candidate ? opened(loop, candidate) : null;   // a probe step can come before any candidate: its lines are what the service ranks by
    const answered = (key, value, label, question) => { if (key) loop.answered[key] = value; if (label) loop.said.push(label); if (question) loop.given.push(question + ' = ' + value); };
    if (OWNER_CARDS[step.kind]) return void OWNER_CARDS[step.kind](step, {$, environment: env, tx, escapeHtml: esc, call, session: F.session, lines: loop.lines, hold: running, next: nextCandidate, draw: stepCard, cause: loop.cause, answered, probe: probeBeside(F, loop), measure: pair => runStep({kind: 'scan', commands: ['i2cscan ' + pair[0] + ' ' + pair[1]]})});
    const probeHere = probeStep && !loop.probeGone && F.hello && F.hello.fwk === 'probe';
    if (probeHere && !needsConsent(loop, candidate, step)) { runStep(step); return; }
    running(false);   // from here the card waits on the person, and the probe on the card
    if (probeHere && candidate) { askConsent(candidate, reply, step); return; }   // no candidate: nothing to name, so nothing is driven
    if (!candidate && reply.not_recognised) { env.waiting(false); showNotRecognised(reply, {$, environment: env, translate: t, tx, escapeHtml: esc, call, session: F.session, loop, askAgain: nextCandidate, identifying, show: (body, slots) => stepCard('none', body, slots)}); return; }
    if (!candidate || NOT_FOUND.includes(step.kind)) { notFound(step); return; }
    env.waiting(true);   // the silent stop: the person decides now, and the page says so
    const offer = offerParts(passed, probeStep, step, tx, env.panelBeside, candidate);
    stepCard('offer', '<div id="fpLoop" data-board="' + esc(candidate.board) + '">' + offer.body + '</div>', Object.assign({head: heading(candidate)}, offer.slots));
    wireWays();
    if (passed) $('fpUse').onclick = () => { const line = touchLine(String(step.line || candidate.line), touchPassedOf(candidate.board)); loop.installed = {line, board: candidate.board}; F.passedLine = env.installsAs(candidate.board, line); use(candidate.board, 'accepted', F.passedLine.line); };   // @req WEB-118 - a twin passed as the board it installs
    $('fpNo').onclick = () => { attempt('cancelled', 'user', [], candidate.line); nextCandidate(); };
  }

  // No board the service can offer or test: said as that, with the list, the probe again, and the import behind Details; @req WEB-78 a failed colour test says why.
  function notFound(step) {
    env.waiting(false); const failed = step.failed === 'colour';
    stepCard('none', failed ? '<div id="fpColourFailed" role="alert"><p>' + tx('test.colours') + '</p></div>' : notFoundHtml(importForm(), tx, env.shareOff()), failed ? {head: tx('colours.failed.head'), primary: button('fpRun', 'not.run'), secondary: button('fpPicker', 'notrec.choose', 'btn ghost')} : {primary: button('fpPicker', 'notrec.choose'), secondary: button('fpRun', 'not.run', 'btn ghost')});
    wireWays();
  }

  // WEB-34: no candidate's pins are driven until the person agrees to try that board.
  function askConsent(candidate, reply, step) {
    const board = candidate.board, record = (value, then) => () => { loop.consent[board] = value; loop.lines.push({t: 'consent', board, answer: value}); then(); };
    showConsent({$, environment: env, tx, draw: stepCard}, {candidate, step, card: env.boards.find(x => x.id === board) || {}, commands: step.commands.map(String), board: esc(board), name: nameOf(board)},
      {yes: record('yes', () => runStep(step)), no: record('no', () => { attempt('cancelled', 'user', [], candidate.line); nextCandidate(); })});
  }

  function attempt(verdict, reason, observations, line) {
    const row = compact({line: line || loop.current.line, verdict, reason, observations: observations.length ? observations : null}); loop.pending.push(row); if (verdict === 'cancelled' && reason === 'user') loop.struck.push(row);
  }

  // A probe step: its console lines one at a time, each until its record, an `err`, or its hold and half a minute more.
  function runStep(step) {
    if (step.kind === 'touch' && !step.after) step = Object.assign({}, step, {after: seen => touchRead(step, seen)});
    running(true);
    loop.step = {kind: step.kind, commands: step.commands.map(String), at: 0, question: step.question || null, asking: null, after: step.after || null, seen: [], marks: [], miss: null, stalled: false};
    sendNext();
  }
  const COMMAND_WAIT_MS = 30000, PROBE_BAR_FROM = 10, PROBE_BAR_TO = 90;   // @req WEB-81
  function sendNext() {
    const step = loop.step;
    env.clearTimeout(loop.timer); Touch.clear(); env.left(0);
    if (step.at >= step.commands.length) {
      loop.step = null;
      if (step.after) { step.after(step.seen); return; }
      const goOn = () => { loop.lines.push({t: 'sent', kind: step.kind, commands: step.commands}); nextCandidate(); };
      if (step.missed) missedCard(env, {draw: stepCard, tx, button, running}, () => runStep(step), goOn); else goOn();
      return;
    }
    const command = step.commands[step.at], hold = command.startsWith('touch ') ? TOUCH_MS : Number((new RegExp('hold=(\\d+)').exec(command) || [])[1]) || 0;
    loop.timer = env.setTimeout(() => {
      if (loop.step !== step) return;
      env.warn('[no answer to "' + command + '" after ' + (hold + COMMAND_WAIT_MS) / 1000 + ' s]'); step.slow = true; step.at++; sendNext();
    }, hold + COMMAND_WAIT_MS);
    env.bar(PROBE_BAR_FROM + (PROBE_BAR_TO - PROBE_BAR_FROM) * step.at / step.commands.length); env.left((hold + COMMAND_WAIT_MS) / 1000); Touch.arm(step, command);
    renderStep();
    env.send(command);
  }
  // A probe step: the probing card while it works, the question's own card while the probe asks; the touch test is its own card.
  function renderStep() {
    const step = loop.step, asked = step.asking, question = stepQuestion(step, t), asking = !!asked && !!question, beside = !step.after && !!loop.current;
    if (!asking && loop.asked && step.kind !== 'touch') {
      answersOff($, loop, true); env.waiting(false);
      if (!loop.hold) loop.hold = env.setTimeout(() => { loop.asked = 0; loop.hold = null; if (loop.step) renderStep(); }, ANSWERED_HOLD_MS);
      return;
    }
    stepCard(...stepView(step, asking && questionParts(question, step.unsure, tx, esc, answerTag(asked).length), beside && esc(loop.current.board), tx, button));
    loop.onStep = true; loop.asked = asking ? question.options.length : 0; answersOff($, loop, false);
    // Not this stops the step where it is: no `sent` line, and a record still in flight goes with the next request.
    if ($('fpNo')) $('fpNo').onclick = () => { env.clearTimeout(loop.timer); env.left(0); loop.step = null; attempt('cancelled', 'user', [], loop.current.line); nextCandidate(); };
    env.waiting(asking && !step.unsure);
    if (!asking) return;
    question.options.forEach((option, index) => { $('fpAnswer' + index).onclick = () => (question.id === 'draw.bars' ? barsStep(step, option.value, answer => env.send(answerTag(asked) + answer), renderStep) : env.send(answerTag(asked) + option.value)); });
    if (!question.options.length) wireTextAnswer($('fpAnswerText'), $('fpAnswerSend'), line => env.send(answerTag(asked) + line));
    if ($('fpUnsure')) $('fpUnsure').onclick = () => { step.unsure = true; renderStep(); };
  }

  // @req WEB-61 @req WEB-75 - the touch step's result: only a passed record goes on to the service; anything else is an error card the person answers.
  function touchRead(step, seen) {
    const board = loop.current && loop.current.board, record = seen.filter(line => line.t === 'touch').pop() || null;
    const settle = verdict => {
      loop.touch = {board, verdict, record: verdict === 'passed' ? record : null};
      loop.lines.push({t: 'sent', kind: 'touch', commands: step.commands}); nextCandidate();
    };
    if (record && record.outcome === 'passed' && record.corrected) { running(false); env.waiting(true); stepCard('touch', touchFixedHtml(tx), {head: tx('touch.corrected')}); $('fpTouchGo').onclick = () => settle('passed'); return; }   // @req HW-107: the taps fit another orientation; the line carries it
    if (record && record.outcome === 'passed') { settle('passed'); return; }
    running(false); env.waiting(true);
    stepCard('touch', touchFailedHtml(record, tx), touchSlots(record, tx, button, !!(env.setup && env.setup.askSupport)));
    for (const [id, action] of [['fpTouchRetry', () => runStep(step)], ['fpTouchSupport', () => env.setup.askSupport(F.session)]]) if ($(id)) $(id).onclick = action;
    $('fpTouchOther').onclick = () => { attempt('cancelled', 'user', [], loop.current.line); nextCandidate(); };
    $('fpTouchNone').onclick = async () => {
      if (F.session) await call('POST', '/v1/identify/' + encodeURIComponent(F.session.id) + '/answers', {answers: {touch: 'no'}, asked: ['touch']}, F.session.key, true);
      loop.answered.touch = 'no'; loop.lines.push({t: 'asked', id: 'ask.touch'}); settle('none');
    };
  }
  const touchPassedOf = board => (loop.touch && loop.touch.board === board && loop.touch.verdict === 'passed' ? loop.touch.record : null);
  const touchDone = board => !!(loop.answered.touch === 'no' || (loop.touch && loop.touch.board === board && ['passed', 'none'].includes(loop.touch.verdict)));
  // SRV-61: confirmed only on a kept screen verdict and a touch verdict (a passed test or the owner's no); an untestable or skipped one never counts.
  const verified = () => !!F.confirm && F.confirm.state === 'kept' && F.confirm.method !== 'skipped' && (F.confirm.touched || touchDone(confirmed().board));
  // The board-settings test's verdict on an installed candidate (HW-73): kept ends the loop, a rejected screen goes on to the next one.
  // @req WEB-75 - a check nobody finished (none asked, timed out, restarted) is recorded but decides nothing: the installed board stays on the card.
  function installed(message) {
    if (!loop.installed || !identifying() || !F.session) return Promise.resolve();
    const {line, board} = loop.installed, said = installVerdict(message, touchPassedOf(board));
    if (said.over) loop.installed = null;   // undecided: the retry's verdict is this line's too
    attempt(said.result, said.cause, said.facts, line);
    return nextCandidate(!said.rejected);
  }

  // The service did not answer: said, counted, and the other ways stay open; nothing is invented.
  function loopDown(why) {
    loop.failures++; running(false);
    stepCard('probing', '<div id="fpLoopDown" class="notice warn"><p>' + tx('loop.down', {why: why || F.late || t(F.busyUntil > now() ? 'page.busy' : 'page.noanswer'), n: loop.failures}) + '</p></div>',
      {primary: button('fpAgain', 'loop.again'), secondary: button('fpPicker', 'notrec.choose', 'btn ghost')});
    wireWays();
    $('fpAgain').onclick = () => (F.session ? nextCandidate() : flush().then(sessionOrSaid));
  }
  // The session is open: the loop; the gate stayed shut: said as that, with no request counted as the service's failure.
  function sessionOrSaid() {
    if (F.session) nextCandidate();
    else if (env.api && !F.hello) gateDown();
    else loopDown();
  }
  function gateDown() {
    running(false);
    stepCard('probing', '<div id="fpGateDown" class="notice warn"><p>' + tx('gate.closed') + '</p></div>',
      {primary: button('fpHelloAgain', 'gate.again'), secondary: button('fpPicker', 'notrec.choose', 'btn ghost')});
    wireWays();
    $('fpHelloAgain').onclick = () => {
      F.starting = null;
      askHello();
      F.gate.then(open => (open ? report('detect').then(sessionOrSaid) : gateDown()));
    };
  }
  function runProbe() {
    F.choice = {board: null, how: 'none', variant: null};
    mark('flash0');
    env.runProbe();
  }

  const importForm = () => importFormHtml(BI(), tx, esc);

  // The importer's options: what the device already said about itself wins over the pasted source.
  function importNow() {
    const out = $('fpImpOut'), bi = BI(), text = $('fpImpText').value;
    if (!bi) { out.innerHTML = '<p class="hint">' + tx('imp.missing') + '</p>'; return; }
    let res;
    try {
      res = bi.importBoard(text, Object.assign({format: $('fpFmt').value || undefined},
        F.raw ? {chip: F.raw.chip, pkgVer: F.raw.pkg === null ? undefined : F.raw.pkg, uartConsole: !!(F.raw.con && F.raw.con.u0)} : {}));
    } catch (e) { out.innerHTML = '<div class="notice warn">' + tx('imp.failed', {message: e.message}) + '</div>'; return; }
    const rec = res.ok === false ? null : recordOf(res.board);
    const n = x => (Array.isArray(x) ? x.length : 0);
    out.innerHTML = '<div class="notice' + (rec ? ' good' : ' warn') + '"><strong>' +
      (rec ? tx('imp.ok', {controller: rec.config.controller, width: rec.config.width, height: rec.config.height}) : tx('imp.bad')) +
      '</strong> — ' + tx('imp.counts', {format: res.format || '?', unmapped: n(res.unmapped), warnings: n(res.warnings)}) +
      (n(res.warnings) ? '<p>' + res.warnings.map(w => esc(typeof w === 'string' ? w : w.message)).join('<br>') + '</p>' : '') +
      importUseHtml(rec, probeRecordWhole(), tx) + '</div>';
    if (!rec || !probeRecordWhole()) return;
    $('fpImpUse').onclick = () => {
      const prov = res.provenance || {};
      F.imp = {format: res.format, importer: res.importer || prov.importer || ((res.board || {}).import || {}).importer, board: res.board, unmapped: res.unmapped, warnings: res.warnings};
      F.choice = {board: null, how: 'imported', variant: null};
      mark('flash0');
      $('fpImpText').value = '';
      env.useImported(rec);
    };
  }

  // An importer's boards/*.yml board -> the page's probed-record shape setupLine() writes; null if unusable.
  // Pins sit under panel.pins (flat on panel in older shapes); "unknown"/"none" are -1; rgb carries its timing.
  function recordOf(board) {
    const p = board && board.panel;
    if (!p || !(p.width > 0) || !(p.height > 0) || !['spi', 'i80', 'rgb'].includes(p.interface)) return null;
    const pins = pinsOf(Object.assign({}, p, p.pins || {})), rgb = p.interface === 'rgb' ? rgbTimingOf(p.timing || {}) : null;
    if (!Object.keys(pins).length || (p.interface === 'rgb' && !rgb)) return null;
    return {mac: null, chip: F.raw ? F.raw.chip : null, probed_at: new Date().toISOString(), board_id: 'imported',
            imported: true, controller: p.controller || 'unknown', bus: p.interface, width: p.width, height: p.height,
            config: {id: 'imported', controller: p.controller || 'unknown', bus: p.interface, width: p.width,
                     height: p.height, pins, panel: flagsOf(p, pins), rgb, touch: touchOf(board.touch)}};
  }
  function use(id, how, line) {
    F.choice = {board: id, how, variant: null};
    confEvent();
    env.waiting(false);   // the offer was answered; the next question says so itself
    mark('flash0');
    const b = env.boards.find(x => x.id === id && (x.status === 'ready' || x.status === 'builtin'));
    if (b && line && env.useLine) { env.useLine(b, line); return; }
    if (b) { env.use(b); return; }
    stepCard('none', '<p class="hint" id="fpNoImage">' + tx('preselect.none', {name: nameOf(id)}) + '</p>', {primary: button('fpPicker', 'notrec.choose')});
    wireWays();
  }
  function confEvent() {
    const variant = ['same', 'other'].includes(F.choice.variant) ? F.choice.variant : 'unknown';
    G.event({t: 'conf', board: F.choice.board, how: F.choice.how, variant});
  }
  const mark = k => { if (F.t[k] === undefined) F.t[k] = now(); };

  // The picker used directly: picked, or accepted when it names the board just identified.
  function picked(id) {
    if (!identifying() || (F.choice && F.choice.board === id)) return;
    F.choice = {board: id, how: loop.current && loop.current.board === id ? 'accepted' : 'picked', variant: null};
    confEvent();
    mark('flash0');
  }

  // --- apparent success: the soft confirmation, the proof line, the screen check -------------------------------
  const digits = () => String(10 + Math.floor(Math.random() * 90));

  // The board the person ends up with: their choice, or what the probe established when they ran it (§5.5 picked).
  function confirmed() {
    const c = F.choice || {board: null, how: 'none', variant: null}, probed = env.probedBoard();
    return c.how === 'none' && probed ? {board: probed, how: 'picked', variant: null} : c;
  }

  // --- the glass confirms the configuration (HW-73, @req HW-106): four corners, a key, or the code typed here ----
  // The method the panel's `input` names: corners (touch), key, digits, or skipped by the person.
  const METHOD = {touch: 'corners', keys: 'key', digits: 'digits', skipped: 'skipped'};
  function setupDone(options) {
    if (F.proof || (F.confirm && F.confirm.state !== 'reverted')) return;   // a reverted install may be tried again
    if (!(options && options.trial)) { proofStep(); return; }
    F.confirm = {state: 'waiting', reached: []};
    awaitCheck(env, F, () => glassSaid(null));
    renderConfirm();
  }
  function onConfirm(message) {
    const confirm = checkOf(F, message);
    if (message.state === 'asking') {
      Object.assign(confirm, {state: 'asking', input: message.input, paper: message.paper === true, until: confirmDeadline(message.seconds, now()), reached: [], msg: null});
      checkCame(env, F);
      if (F.skipNext) { F.skipNext = false; env.send('screen skip'); }   // "Install anyway": the owner chose to keep it unchecked
      countdown();
    } else if (message.state === 'reached' && !confirm.reached.includes(message.corner)) confirm.reached.push(String(message.corner));
    else if (['missed', 'digits', 'derived'].includes(message.state)) confirmNote(confirm, message, t);
    else if (message.state === 'kept' || message.state === 'reverted') { glassSaid(message); return; }
    renderConfirm();
  }
  function countdown() {
    if (!F.confirm || F.confirm.state !== 'asking') return;
    if (confirmOverdue(F.confirm, now())) F.confirm.state = 'overdue';
    renderConfirm();
    if (F.confirm.state === 'overdue') { env.stoppable(true); return; }   // @req WEB-75 - Ask again and Stop
    env.setTimeout(countdown, 1000);
  }
  function renderConfirm() {
    const confirm = F.confirm, box = $('fpConfirm');
    $('fpCheck').dataset.state = 'active'; if (env.enter) env.enter('check');
    if (confirm.state === 'waiting') { box.innerHTML = '<p>' + tx('confirm.wait') + '</p>'; delete box.dataset.shape; return; }
    drawConfirm(confirm, {box, $, tx, escapeHtml: esc, send: env.send, seconds: confirmSecondsLeft(confirm.until, now()), orient, again: countdown});
  }
  const orient = makeOrient({flow: F, environment: env, $, tx, translate: t, loop, redraw: () => renderConfirm(), failed: text => screenFailed(text)});   // @req WEB-91
  // null: no verdict came (a panel from before HW-73, or no display), and the proof goes on as it did.
  async function glassSaid(message) {
    checkCame(env, F); env.stoppable(false);
    F.confirm.state = message ? message.state : 'none';
    F.confirm.method = message ? METHOD[message.input] || null : 'unverifiable';
    F.confirm.touched = !!message && message.state === 'kept' && message.input === 'touch';
    if (!message) G.line(JSON.stringify({t: 'confirm', state: 'unverifiable', by: 'page'}));
    const attempted = installed(message);
    // The report is asked for too: a reverted first install comes back not set up, and lists nothing by itself.
    if (message) env.setTimeout(() => env.send('screen'), 6000);
    if (message && message.state !== 'kept') { screenReverted(message); orient.late(() => screenReverted(message)); return; }
    $('fpConfirm').innerHTML = confirmNoticeHtml(message, F.confirm.method, !verified(), tx);
    await attempted;   // the attempt reaches the service before the outcome that rests on it
    const next = F.confirm.method === 'skipped' ? skipProof : proofStep;
    if (env.wifiStep) env.wifiStep(next, !!message); else next();   // Wi-Fi is its own optional step; the proof follows it
  }
  function screenReverted(message) {
    const unreached = (Array.isArray(message.unreached) ? message.unreached : []).map(corner => t('corner.' + corner)).join(', ');
    $('fpConfirm').innerHTML = '';
    screenFailed(t('confirm.reverted', {why: t('confirm.why.' + (message.reason || 'timeout'))}) + (unreached ? ' ' + t('confirm.corners', {corners: unreached}) : '') + paperCheck(F.confirm, t), true, message);
  }
  // --- the panel's report of a verdict (HW-72): posted unless the box is ticked, then acknowledged ----------------
  // A report to post: well formed, not posted yet, and sharing on.
  const postable = report => !!report && !env.shareOff() && /^[0-9a-f]{32}$/.test(String(report.id)) && !F.posted.has(report.id);
  // The panel's report with what only the page knows: the attempt's random id, where the line came from, the record.
  function withPage(report) {
    F.attempt = F.attempt || [...env.rand(16)].map(byte => byte.toString(16).padStart(2, '0')).join('');
    const origin = env.probedBoard() ? 'probe' : {accepted: 'heuristic', imported: 'user'}[confirmed().how] || 'catalogue';
    return Object.assign({}, report, {record: report.record || F.panelRecord || null, session: F.attempt, origin,
                                      client: compact({kind: 'page', version: env.page ? String(env.page).slice(0, 40) : null})});
  }
  const postScreen = screenPost({flow: F, env, call, probed: () => identifying() && !!F.raw && !!F.session});
  async function onScreen(message) {
    const report = message && message.report;
    if (!postable(report)) return;
    const id = report.id;
    F.posted.add(id);
    const out = await postScreen(withPage(report));
    if (!out || out.rejected === 404) { F.posted.delete(id); return; }   // unreachable, busy or not there yet: the panel keeps it
    env.send((out.rejected ? 'screen refused ' : 'screen ack ') + id);
  }
  async function proofStep() {
    if (F.proof) return;
    F.t.flash1 = now();
    F.outcome = compact({confirmed: confirmed(), success: verified() || null});
    const pr = proofOf(identifying() && F.raw ? await report('outcome') : null);
    if (F.confirm && F.confirm.state === 'kept') { proofNotAsked(); return; }   // @req WEB-25 the glass kept it (corners, key or code): no proof
    F.digits = pr ? pr.digits : digits();
    F.proof = {url: pr ? pr.url : null};
    F.t.screen0 = now();
    env.send('proof ' + (pr ? pr.url.toUpperCase() : '-') + ' ' + F.digits + (pr && pr.colours ? ' ' + pr.colours : ''));
    renderProof();
  }

  function proofNotAsked() {
    F.t.flash1 = F.t.screen0 = F.t.screen1 = now();
    F.proof = {url: null};
    $('fpCheck').dataset.state = 'done'; if (env.enter) env.enter('check');
    ended();
  }

  // The person skipped the check on the glass: no second one is asked, and the outcome says skipped.
  function skipProof() {
    F.t.flash1 = F.t.screen0 = now();
    F.outcome = {confirmed: confirmed()};
    F.proof = {url: null}; if (env.enter) env.enter('check');   // the card that says so, after the Wi-Fi step hid it
    screenDone('skipped');
  }

  function renderProof(msg) {
    $('fpCheck').dataset.state = 'active'; if (env.enter) env.enter('check');
    $('fpHelp').open = true;   // @req WEB-82 the panel is showing the code: its answer is not behind a fold
    if (F.proof.old) {
      $('fpProof').innerHTML = '<p><strong>' + tx('proof.old') + '</strong></p><p><button class="btn" id="fpLooks">' +
        tx('proof.looks') + '</button></p>' + moreOptions(tx('card.more'), failButtons());
      $('fpLooks').onclick = () => screenDone('looks');
      wireFail();
      return;
    }
    $('fpProof').innerHTML = (F.proof.url
      ? '<p><strong>' + tx('proof.qr') + '</strong></p><p><button class="btn" id="fpScanned">' + tx('proof.scanned') +
        '</button></p><p>' + tx('proof.nophone') + '</p>'
      : '<p><strong>' + tx('proof.digits') + '</strong></p>') +
      '<p><input id="fpDigits" inputmode="numeric" maxlength="2" autocomplete="off" size="4"> ' +
      button('fpDigitsGo', 'proof.check', F.proof.url ? 'btn ghost' : '') + '</p>' +
      moreOptions(tx('card.more'), '<button class="btn ghost" id="fpProofSkip">' + tx('proof.skip') + '</button> ' + failButtons()) +
      '<p id="fpProofMsg" class="hint"' + (msg ? '' : ' hidden') + '>' + esc(msg || '') + '</p>';
    if (F.proof.url) $('fpScanned').onclick = () => screenDone('qr');
    $('fpProofSkip').onclick = () => screenDone('skipped');
    $('fpDigitsGo').onclick = () => {
      const typed = String($('fpDigits').value).trim();
      if (typed === F.digits) { screenDone('digits', typed); return; }
      renderProof(t('proof.wrong'));
    };
    wireFail();
  }
  const failButtons = () => '<button class="btn ghost" id="fpMirror">' + tx('proof.mirror') + '</button> <button class="btn ghost" id="fpBlank">' + tx('proof.blank') + '</button>';
  function wireFail() {
    $('fpMirror').onclick = () => orient.card($('fpProof'), () => renderProof());
    $('fpBlank').onclick = () => screenFailed(t('fail.blank'));
  }

  // The panel answered the proof line as an unknown command: a build from before HW-39.
  function proofUnsupported() {
    if (!F.proof || F.t.screen1 !== undefined || now() - F.t.screen0 > 3000) return;
    F.proof.old = true;
    renderProof();
  }

  // What the person did goes to the outcome (§5.4): typed digits or a skip score lower than a scan, which the scan
  // itself records later. On the pick path the digits were checked here and nothing is sent.
  async function screenDone(how, typed) {
    F.t.screen1 = now();
    G.event({t: 'qr', out: {qr: 'scan', digits: 'digits', skipped: 'skip'}[how] || 'skip', ms: ms()});
    $('fpCheck').dataset.state = 'done';
    $('fpProof').innerHTML = '<div class="notice good"><strong>' + tx(how === 'skipped' ? 'proof.skipped' : 'proof.works') + '</strong></div>';
    if (how !== 'qr' && identifying() && F.session) {
      F.outcome = Object.assign({}, F.outcome, how === 'digits' ? {proof: 'digits', digits: typed} : {proof: 'skipped'});
      await report('outcome');
    } else if (identifying() && F.session) await probeUpload();   // a scan is the service's to record; the log is still ours
    await ended();
  }
  async function ended() { await endUnshared(); if (F.identify) F.identify.ended = true; renderContribute(); offerHelp(); }
  // @req WEB-37 - Get help once the screen check ends, kept or failed: a support link to post in the Home Assistant community.
  function offerHelp() { env.finished(!!F.confirm && F.confirm.state === 'kept'); help(env.boardNow() || confirmed().board); }
  // Help about the hardware on the port (`board`: what it was written as, null in the detection's own write): the run's session only where the run measured that hardware.
  function help(board) { if (env.setup && env.setup.offerHelp) env.setup.offerHelp(env.hardware(), board, F.session && identifying() && F.hardware && env.hardware(F.hardware) === env.hardware() ? F.session : null); }

  async function screenFailed(text, offerAnyway, verdict) {
    F.t.screen1 = now();
    G.event({t: 'qr', out: 'fail', ms: ms()});
    $('fpProof').innerHTML = '<div class="notice warn"><strong>' + tx('fail.head') + '</strong> ' + esc(text) + '</div>';
    env.troubleshoot(offerAnyway, timedOutSaid(verdict, t));
    // The service refuses an outcome without the board tried and how it was chosen; a first failure has no outcome yet.
    F.outcome = Object.assign({confirmed: confirmed()}, F.outcome, {success: false, failed_stage: 'screen'});
    if (identifying() && F.session) await report('outcome');
    offerHelp();
  }

  // --- Contribute: last, optional, only on a live identify session; the tick box gates the send -----------------
  function renderContribute() {
    if (!identifying() || !F.session || !B()) return;
    const ids = F.outcome && F.outcome.confirmed.board ? [F.outcome.confirmed.board] : [];
    for (const board of loop.seen) if (!ids.includes(board)) ids.push(board);
    const s = B().suggestLabels(ids, F.lib || {});   // no list was read where only the test's repair opened the session
    const box = $('fpContribute');
    box.hidden = false;
    box.innerHTML = '<p><strong>' + tx('contrib.head') + '</strong></p>' +
      '<p><label>' + tx('contrib.maker') + ' <input id="fpMaker" list="fpMakers" autocomplete="off" maxlength="128"></label> ' +
      '<label>' + tx('contrib.model') + ' <input id="fpModel" list="fpModels" autocomplete="off" maxlength="128"></label></p>' +
      '<datalist id="fpMakers">' + s.brands.map(v => '<option value="' + esc(v) + '">').join('') + '</datalist>' +
      '<datalist id="fpModels">' + s.models.map(m => [m.name, m.sku].filter(Boolean).map(v =>
        '<option value="' + esc(v) + '">').join('')).join('') + '</datalist>' +
      '<p><label>' + tx('contrib.photo') + ' <input id="fpPhoto" type="file" accept="image/jpeg,image/png,image/webp"></label></p>' +
      '<p><label>' + tx('contrib.shop') + ' <input id="fpShop" type="url" inputmode="url" maxlength="300" placeholder="https://"></label></p>' +
      '<label class="fpok"><input type="checkbox" id="fpLicence"> ' + tx('contrib.licence') + '</label>' +
      '<p><button class="btn" id="fpContribGo" disabled>' + tx('contrib.send') + '</button> ' +
      '<button class="mini" id="fpContribSkip">' + tx('contrib.skip') + '</button></p><p id="fpContribMsg" class="hint" hidden></p>';
    $('fpContribGo').disabled = true;
    $('fpLicence').checked = false;
    $('fpLicence').onchange = () => { $('fpContribGo').disabled = !$('fpLicence').checked; };
    $('fpContribSkip').onclick = () => { box.innerHTML = '<p class="after" style="display:block">' + tx('contrib.skipped') + '</p>'; };
    $('fpContribGo').onclick = () => contribute();
  }
  const say = m => { $('fpContribMsg').hidden = false; $('fpContribMsg').textContent = m; };

  async function contribute() {
    if (!$('fpLicence').checked) return;
    const photo = ($('fpPhoto').files || [])[0] || null;
    const c = B().buildContribution({maker: $('fpMaker').value, model: $('fpModel').value, shop_url: String($('fpShop').value || ''),
      photo: photo ? {type: photo.type, bytes: photo.size} : undefined,
      licence: {version: B().CONTRIBUTION_LICENCE_VERSION, accepted: $('fpLicence').checked}});
    if (!c.ok) { say(t(c.errors.some(e => e.startsWith('photo')) ? 'contrib.photo.bad' : 'contrib.shop.bad')); return; }
    if (!c.meta) { $('fpContribute').innerHTML = '<p class="after" style="display:block">' + tx('contrib.skipped') + '</p>'; return; }
    const form = new env.FormData();
    // §5.4's meta: maker, model, shop_url, licence. The builder's other fields (maker_raw, photo) are not sent;
    // the service keeps the raw text from these and reads the photo itself.
    const m = c.meta;
    form.append('meta', JSON.stringify(compact({maker: m.maker, model: m.model, shop_url: m.shop_url, licence: m.licence})));
    if (photo) form.append('photo', photo, photo.name || 'photo');
    const r = await call('POST', '/v1/identify/' + encodeURIComponent(F.session.id) + '/contribution', form, F.session.key);
    if (r) heldSession({given: true});
    $('fpContribute').innerHTML = '<p class="after" style="display:block">' + tx(r ? 'contrib.sent' : 'contrib.failed') + '</p>';
  }
  // --- a chosen board's install starts with the probe (DEC-136, WEB-24) -------------------------------------------
  // The page writes the first-flash layout, the probe tests the board's setup line on the glass with the owner's answers, and only a passed
  // test lets `boot panel` run. A flag flip the service's rule table names may repair a failed picture; a pin is never changed here.
  const trial = {job: null};
  const stopTest = () => { env.testing(false); env.waiting(false); trial.job = null; };
  const testCard = (id, body, slots) => { env.waiting(true); stepCard('test', '<div id="' + id + '">' + body + '</div>', slots); };
  const testButtons = handlers => { for (const [key, action] of Object.entries(handlers)) $(key).onclick = action; };
  const picker = () => { stopTest(); env.showPicker(); };

  async function testBoard(job) {
    Object.assign(loop, {pending: [], lines: [], step: null, current: null, reply: {}, consent: {}, said: []});
    F.halted = false;
    trial.job = Object.assign({repairs: 0, original: job.line}, job);
    env.testing(true);
    askHello();
    const hello = await F.gate;
    if (!trial.job) return;
    if (!hello || hello.fwk !== 'probe') { testFailed('test.nohello'); return; }
    if (hello.draws && !hello.draws.includes(lineFields(job.line).bus)) { testCannot('driver'); return; }   // @req HW-153 the probe's own report of the buses it draws on
    testConsent();
  }

  // Every drive asks first (DEC-134): the card names the pins the map drives and has no timer.
  function testConsent(changed) {
    const job = trial.job, pins = drivenPins(job.plan.lines);
    testCard('fpTest', '<p>' + (changed ? tx('repair.try', {settings: esc(changed)}) : tx('test.head')) + '</p>' + pinsDisclosure(pins, tx),
             {primary: button('testTry', 'consent.try'), secondary: changed ? undefined : button('testSkip', 'test.skip', 'btn ghost')});
    $('testTry').focus();
    testButtons(changed ? {testTry: testDrive} : {testTry: testDrive, testSkip: () => { loop.lines.push({t: 'test', outcome: 'skipped'}); testGoOn('test.cannot.going'); }});   // @req WEB-106 the test runs unless skipped
  }

  // `only`: the pictures whose question ran out, drawn again; the answers of `earlier` stay (owner, R67: no input never ends the test).
  function testDrive(only, earlier) {
    const job = trial.job, pictures = Array.isArray(only) ? only : picturesFor(F.hello);
    env.waiting(false);
    runStep({kind: 'draw', commands: job.plan.lines.concat(pictures.map(picture => 'draw ' + picture + ' hold=' + PICTURE_HOLD_MS)), after: seen => testRead((earlier || []).concat(seen))});
  }

  // Each picture's answer is a pass, a fault a flag can mend, or a failure no flag mends (no picture, noise, a missing square); a test that could not run is neither.
  function testRead(seen) {
    const job = trial.job, map = seen.filter(line => line.t === 'lamp_map').pop(), drawn = picturesFor(F.hello).map(picture => lastDraw(seen, picture));
    const cause = untestableCause(seen, map, drawn); if (cause) { testCannot(cause); return; }
    if (drawn.some(line => line.drawn !== true)) { testFailed('test.nodraw'); return; }
    const colours = colourOutcome(drawn), shapes = drawn.filter(line => !FILLS.includes(line.pattern));
    const faults = pictureFaults(shapes, colours.kinds), unsure = shapes.map(line => unsaid(line.answer));
    const tooFewNamed = drawn.filter(line => FILLS.includes(line.pattern) && !unsaid(line.answer)).length < COLOUR_SCORE_MIN;
    loop.lines.push(colours.line);
    // @req WEB-109 - a fault the person did state outranks one they could not: a wrong-looking ramp is still a failure beside a
    // letter nobody could name. Only where nothing was stated does what they could not tell leave the test without a verdict.
    if (faults.some((fault, index) => !fault && !unsure[index]) || (!colours.kinds && !tooFewNamed)) { testFailed(colours.kinds ? 'test.fail' : 'test.colours'); return; }
    const silent = picturesFor(F.hello).filter((picture, index) => drawn[index].answer == null);
    if (silent.length) { missedCard(env, {draw: stepCard, tx, button, running}, () => testDrive(silent, seen), () => { loop.lines.push({t: 'test', outcome: 'untestable', cause: 'unanswered'}); testGoOn('test.cannot.going'); }); return; }
    if (unsure.some(Boolean) || tooFewNamed) { testCannot('unanswered'); return; }
    const kinds = [...new Set(faults.flat().concat(colours.kinds))];
    if (!kinds.length) { job.repaired ? testKeep() : testPassed(); return; }
    if (job.repairs) { testFailed('repair.still'); return; }
    testRepair(kinds);
  }
  function testPassed() { touchTrial(); }
  // @req WEB-106 @req HW-107 - after the picture passed, a line with touch taps the probe's four marks unless skipped; the flips the taps call for
  // (the probe's `corrected`) go into the line as the touch-only keys, so touch matches the picture without a question.
  function touchTrial() {
    const job = trial.job, command = touchCommandOf(job.line);
    if (!command) { testGoOn(false); return; }
    testCard('fpTouchTrial', '<p>' + tx('test.touch.head') + '</p>', {primary: button('touchTry', 'test.touch.try'), secondary: button('touchSkip', 'test.skip', 'btn ghost')});
    $('touchTry').focus();
    testButtons({touchTry: () => { env.waiting(false); runStep({kind: 'touch', commands: job.plan.lines.concat(command), after: seen => touchTrialRead(seen)}); },
                 touchSkip: () => { loop.lines.push({t: 'test', outcome: 'skipped', part: 'touch'}); testGoOn('test.touch.going.skipped'); }});
  }
  function touchTrialRead(seen) {
    const job = trial.job, record = seen.filter(line => line.t === 'touch').pop() || null;
    const outcome = touchOutcome(record);
    loop.lines.push({t: 'test', part: 'touch', outcome});
    if (record && record.outcome === 'passed') {
      job.line = touchFlipsLine(job.line, Object.assign({}, record, {corrected: record.corrected || {}}));   // the taps outrank the board file: no correction clears its keys
      if (!record.corrected) { testGoOn(false); return; }
      testCard('fpTouchFixed', touchFixedHtml(tx), {head: tx('touch.corrected')});
      testButtons({fpTouchGo: () => testGoOn(false)});
      return;
    }
    const untouched = outcome === 'untouched', failed = outcome === 'failed';
    testCard('fpTouchTrialFailed', '<p>' + tx(untouched ? 'test.touch.none' : failed ? 'test.touch.failed' : 'test.touch.cannot') + '</p>', {primary: button('touchTry', 'touch.retry'), secondary: button('touchSkip', 'test.skip', 'btn ghost')});
    testButtons({touchTry: touchTrial, touchSkip: () => testGoOn(untouched ? 'test.touch.going.skipped' : failed ? 'test.touch.going.failed' : 'test.touch.going.cannot')});
  }
  // The panel follows a board the test could not judge too (its own screen check comes after), on the owner's word; bootPanel starts only for a line recorded here.
  // @req WEB-109 - `unproven` names what the test did not establish, and only a falsy one is a pass: a skipped or failed touch run used to be
  // recorded as "The test passed", so a board whose touch does not work was written down as a tested, passing board.
  function testGoOn(unproven) {
    const job = trial.job, going = unproven || (job.combined ? 'test.passed' : 'test.passed.second');
    F.passedLine = {board: job.board, line: job.line, unproven: unproven || null};
    stopTest();
    stepCard('test', '<div id="fpTestPassed"><p>' + tx(going) + '</p></div>');
    env.passedTest(unproven ? Object.assign({}, job, {going}) : job);
  }

  // The test did not run: no verdict on the board, so the card says so and the owner may go on (the cause class picks a text, probe text is never shown).
  // A question nobody could answer is worth putting again, so that cause leads with Test again; a missing driver is not, and leads with Continue.
  function testCannot(cause) {
    loop.lines.push({t: 'test', outcome: 'untestable', cause});
    env.testing(false);
    const askAgain = cause === 'unanswered';
    const goOn = button('testGoOn', 'test.cannot.continue', askAgain ? 'btn ghost' : undefined), again = button('testAgain', 'test.again', askAgain ? undefined : 'btn ghost');
    testCard('fpTestCannot', '<p>' + tx('test.cannot') + '</p><p class="hint">' + tx('test.cannot.' + cause) + '</p>',
      {head: tx('cards.test.cannot'), primary: askAgain ? again : goOn, secondary: askAgain ? goOn : button('testPicker', 'notrec.choose', 'btn ghost')});
    $(askAgain ? 'testAgain' : 'testGoOn').focus();
    testButtons(Object.assign({testGoOn: () => testGoOn('test.cannot.going')}, askAgain ? {testAgain: testFromStart} : {testPicker: picker}));
  }

  // The pictures again on the line the board was chosen with: every repair of this run is dropped first.
  function testFromStart() {
    const job = trial.job;
    Object.assign(job, {line: job.original, repairs: 0, repaired: false, plan: {lines: mapLines(job.original)}});
    env.testing(true);
    testConsent();
  }

  function testFailed(key) {
    loop.lines.push({t: 'test', outcome: 'failed', reason: key});
    env.testing(false);
    testCard('fpTestFailed', '<p>' + tx(key) + '</p><p class="hint">' + tx('test.failed.end') + '</p>',
      {head: tx('test.failed'), primary: button('testAgain', 'test.again'), secondary: button('testPicker', 'notrec.choose', 'btn ghost')});
    testButtons({testAgain: testFromStart, testPicker: picker});
  }

  // The service's rule table names the flags to flip for what the owner saw; asking sends the board and the answers, so the owner is asked first (WEB-26).
  function testRepair(kinds) {
    const ask = () => testAsk(kinds);
    if (!env.api) { testFailed('repair.none'); return; }
    if (F.session) { ask(); return; }
    testCard('fpRepairAsk', '<p>' + tx('repair.ask') + '</p>', {primary: button('repairYes', 'repair.yes')});
    testButtons({repairYes: ask});
  }
  async function testAsk(kinds) {
    const job = trial.job;
    stepCard('probing', '<p class="fpwait">' + tx('loop.asking') + '</p>');
    env.waiting(false);
    const reply = await env.working(async () => ((await testSession(job)) ? call('POST', '/v1/setups/' + encodeURIComponent(F.session.id) + '/candidates', compact({
      client: compact(payloadClient()), share: !env.shareOff(), attempts: [{line: job.line, verdict: 'reverted',
        observations: kinds.map(kind => (kind.startsWith('image.shape:') ? {kind: 'image.shape', value: kind.slice('image.shape:'.length), origin: 'user'} : {kind, value: kind === 'image.rotated' ? 180 : true, origin: 'user'}))}]}), F.session.key, true) : null));
    const candidate = reply && !reply.rejected && (reply.candidates || [])[0], repaired = candidate && candidate.source === 'heuristic' ? flagRepair(job.line, candidate.line) : null;
    if (!repaired) { testFailed(reply ? 'repair.none' : 'repair.down'); return; }
    Object.assign(job, {line: repaired.line, repairs: 1, changed: repaired.changed, repaired: true});
    job.plan = Object.assign({}, job.plan, {lines: mapLines(repaired.line)});
    testConsent(repaired.changed);
  }
  const payloadClient = () => ({kind: 'page', version: env.page});
  // The session the pick opened, else one for the chosen board alone: no fingerprint, so nothing of the board's measurements leaves the browser.
  async function testSession(job) {
    if (F.session) return true;
    const answer = F.pick ? {session: F.pick} : await call('POST', '/v1/setups', {client: payloadClient(), share: !env.shareOff(), claimed_board: job.board}, null, true);   // @req WEB-98
    if (!answer || answer.rejected || !answer.session || !answer.session.id) return false;
    addSession(answer.session, answer.session.key);
    Object.assign(F, {identify: {at: new Date().toISOString()}, session: {id: answer.session.id, key: answer.session.key}, hardware: env.hardware()});
    $('fpDelete').hidden = false;
    return true;
  }
  function testKeep() {
    const job = trial.job;
    testCard('fpTestKeep', '<p>' + tx('repair.keep', {settings: esc(job.changed)}) + '</p>', {primary: button('testKeep', 'repair.keep.yes'), secondary: button('testNot', 'repair.keep.no', 'btn ghost')});
    testButtons({testKeep: testPassed, testNot: () => testFailed('repair.declined')});
  }

  // --- start ---------------------------------------------------------------------------------------------------
  // Identify is offered only once the service answers GET /v1/health; until then, or if it does not, Pick and
  // local identification. The health check carries nothing; its answer says whether this client may run the decay.
  async function health() {
    if (!env.api) return;
    try {
      const answer = await env.within(env.fetch(env.api + '/v1/health', {method: 'GET', credentials: 'omit', mode: 'cors'}).then(reply => (reply.ok ? reply.json() : {})), 'service');
      F.healthy = !!answer.ok;
      F.decayAllowed = answer.decay === true;
    } catch (error) { F.healthy = false; F.healthRefused = true; }
    F.healthChecked = true;
    if (B()) renderChoice();
  }

  function init() {
    // Both buttons come from one render once the package has loaded, so Identify never runs without it.
    const tick = () => (B() ? renderChoice() : env.setTimeout(tick, 50));
    tick();
    health().then(flush);
    $('fpDelete').textContent = t('delete');
    $('fpDelete').hidden = true;
    $('fpDelete').onclick = () => deleteNow();
    if (sessions().some(held => !held.del && temporary(held))) deleteRecords('unshared').then(m => m && env.log('[identify records: ' + m.trim() + ']'));
  }

  return {say: t, help, glassKept: () => !!F.confirm && F.confirm.state === 'kept', detailsReport: extra => runReport({env, choice: F.choice, log: G, loop}, extra), stop, probeCard: answer => probeCardHtml(answer, env.probeCurrent || [], t, tx), runsCurrentProbe: answer => runsCurrentProbe(answer, env.probeCurrent || []), probeUpdating: answer => t('probe.card.updating', {version: probeVersion(answer, t)}), testPlan, testBoard, shareChanged, forgetPass: () => { F.passedLine = loop.installed = null; }, forgetVerdict: () => forgetVerdict(env, F), glassAsks: () => !!F.confirm && ['waiting', 'asking', 'overdue'].includes(F.confirm.state), passed: (board, line) => !!F.passedLine && F.passedLine.board === board && testedAs(F.passedLine.line) === testedAs(line), proven: (board, line) => !!F.passedLine && !F.passedLine.unproven && F.passedLine.board === board && testedAs(F.passedLine.line) === testedAs(line), passedLine: board => (F.passedLine && F.passedLine.board === board ? F.passedLine.line.split(SPACES).filter(word => word && !word.startsWith('borrow=')).join(' ') : null), init, begin, unread: () => !F.raw && !F.halted && F.tried.length > 0, running, redraw: () => { if (B()) renderChoice(); }, isRunning: () => F.running, identifying, onRecord, onRaw, onOpen: G.opened, onLine: line => { loopLine(line, G.line(line)); }, onHello, unsupported, picked, session: () => { const held = F.session || F.pick; return held && held.key ? {id: held.id, key: held.key} : null; }, adopt: made => { F.pick = made; }, setupDone, keepUnverified: () => { F.skipNext = true; }, proofUnsupported, onConfirm, onScreen};
}

const SILICON_TRIES = 3;   // 3 x WAIT.silicon: longer than a USB-Serial-JTAG board takes to come back
// @req WEB-25 - the probe never gave its first record: said as that, with the way to ask again and the list; never a dead card.
function readDownCard({tx, button}) {
  return ['<div id="fpReadDown" class="notice warn"><p>' + tx('read.down') + '</p></div>', {primary: button('fpReadAgain', 'read.again'), secondary: button('fpPicker', 'notrec.choose', 'btn ghost')}];
}

// @req WEB-93 - the rows the service ranked at each reply, newest last: an AI's reason is never copied (DEC-141), the shortlist's own is.
function rankedTrace(trace, reply, stepKind) {
  const rows = (reply.candidates || []).slice(0, 5).map((row, index) => ({n: index + 1, board: row.board, source: row.source || 'unknown', step: stepKind,
    why: row.source === 'shortlist' ? String(row.why || '').slice(0, 200) : ''}));
  return trace.concat(rows).slice(-200);
}
// @req WEB-93 - the run so far as text: what it asked and was answered, the rows it ranked, the board it named; the page adds its own facts.
function runReport({env, choice, log, loop}, extra) {
  const named = choice && {board: choice.board, how: choice.how, source: (loop.trace.filter(row => row.board === choice.board).pop() || {}).source};
  return detailsReportText(Object.assign({page: env.page, panel: env.panelVersion, lines: log.lines(), ranked: loop.trace, answers: loop.given,
    verdicts: loop.lines.filter(line => ['test', 'colour'].includes(line.t)), named}, extra), extra.secrets);
}

// @req WEB-108 - what a card offers past its one primary and one secondary action waits behind one closed More; `label` is escaped.
const moreOptions = (label, html) => '<details class="more"><summary>' + label + '</summary><p>' + html + '</p></details>';

// The markup of the Wi-Fi card, drawn only in its own step: @req WEB-57 keeps every earlier card free of a credential field.
function wifiCardHtml(say, escapeHtml) {
  return '<div class="wifi" id="wifiCard"><h3>' + escapeHtml(say('wifi.head')) + '</h3>' +
    '<div id="wifiFields">' +
    '<label for="wifiSsid">' + escapeHtml(say('wifi.ssid')) + '</label><input id="wifiSsid" list="wifiNets" autocomplete="off" spellcheck="false">' +
    '<datalist id="wifiNets"></datalist>' +
    '<label for="wifiPass">' + escapeHtml(say('wifi.pass')) + '</label><input id="wifiPass" type="password" autocomplete="off">' +
    '<p class="hint">' + escapeHtml(say('wifi.private')) + '</p></div>' +
    '<p><button class="btn" id="wifiSend">' + escapeHtml(say('wifi.send')) + '</button> ' +
    '<button class="btn" id="wifiChange">' + escapeHtml(say('wifi.change')) + '</button> ' +
    '<button class="btn ghost" id="wifiSkip">' + escapeHtml(say('wifi.skip')) + '</button></p>' +
    '<p class="hint">' + escapeHtml(say('wifi.offline')) + '</p><p class="hint" id="wifiStatus" role="status"></p></div>';
}

const WIFI_MESSAGE = {sending: 'wifi.state.sending', stored: 'wifi.state.stored', skipped: 'wifi.state.skipped'};
// What the card says of the owner's choice and of the board's own Wi-Fi flag.
function wifiStatusHtml(card, say, escapeHtml) {
  const lines = [card.phase === 'failed' ? say('wifi.state.failed', {why: card.why}) : WIFI_MESSAGE[card.phase] ? say(WIFI_MESSAGE[card.phase]) : '',
    card.board ? say('wifi.board.' + card.board) : ''];
  return lines.filter(Boolean).map(escapeHtml).join('<br>');
}

// @req WEB-57 - the Wi-Fi card, drawn in the step after the glass kept the configuration and on no card before it: a person
// whose install fails has handed over no secret, and the board is still on the serial port, so the line costs no second write.
// The password lives only in its field: sent as one setup line, emptied, never held here, stored or logged (`send` masks it).
function makeWifiCard(environment) {
  const {$, esc: escapeHtml, say} = environment;
  const card = {host: null, phase: 'idle', board: null, why: '', changing: false, done: null, aps: [], sends: 0};
  const field = id => ($(id) && $(id).value) || '';
  function drawStatus() {
    if (!$('wifiStatus')) return;
    $('wifiStatus').innerHTML = wifiStatusHtml(card, say, escapeHtml);
    const folded = card.board === 'had' && !card.changing;
    [$('wifiFields').hidden, $('wifiChange').hidden, $('wifiSend').hidden] = [folded, !folded, folded];
    $('wifiNets').innerHTML = card.aps.map(name => '<option value="' + escapeHtml(name) + '">').join('');
  }
  function draw(typed) {
    card.host.innerHTML = wifiCardHtml(say, escapeHtml);
    $('wifiSsid').value = typed.ssid;
    $('wifiPass').value = typed.pass;
    const retype = () => { if (card.phase !== 'idle' && card.phase !== 'sending' && card.phase !== 'stored') { card.phase = 'idle'; drawStatus(); } };
    $('wifiSsid').oninput = $('wifiPass').oninput = retype;
    $('wifiSend').onclick = submit;
    $('wifiSkip').onclick = () => choose('skipped');
    $('wifiChange').onclick = () => { card.changing = true; drawStatus(); };
    drawStatus();
  }
  function choose(phase) {
    card.phase = phase;
    $('wifiSsid').value = $('wifiPass').value = '';
    drawStatus();
    finish();
  }
  function fail(why) {
    if (card.phase !== 'sending') return;
    card.phase = 'failed';
    card.why = why;
    drawStatus();
  }
  function submit() {
    const ssid = field('wifiSsid').trim(), password = field('wifiPass');
    if (!ssid) { card.phase = 'failed'; card.why = say('wifi.state.missing'); drawStatus(); return; }
    card.phase = 'sending';
    drawStatus();
    environment.send('setup ssid=' + environment.encode(ssid) + (password ? ' pass=' + environment.encode(password) : '') +
      (environment.address() ? ' mac=' + environment.address() : ''));   // @req WEB-115 - a board swapped before this step refuses another board's network
    $('wifiPass').value = '';
    const attempt = ++card.sends;
    environment.setTimeout(() => { if (attempt === card.sends) fail(say('wifi.state.noanswer')); }, 20000);
  }
  function finish() {
    const done = card.done;
    card.done = null;
    environment.asks(false);
    if (done) done();
  }
  // The panel's answer to the setup line: stored (it restarts and announces itself next), or refused with its reason.
  function result(message) {
    if (card.phase !== 'sending') return false;
    if (message.stored === true) { card.phase = 'stored'; card.board = 'saved'; drawStatus(); environment.setTimeout(finish, 15000); } else fail(message.err === 'wrong board' ? say('wifi.state.other') : message.err || message.note || '');
    return true;
  }
  // The panel's own `wifi` flag is stored credentials; credentials the page did not send are named as already there.
  // It is kept whether or not a card is up: the handover announces it, and the step draws minutes later (WEB-57).
  function announced(message) {
    if (typeof message.wifi !== 'boolean') return;
    card.board = message.wifi ? (card.phase === 'stored' ? 'saved' : 'had') : 'none';
    if (card.board === 'none' && card.phase === 'stored') card.phase = 'idle';
    if ($('wifiStatus')) drawStatus();
    if (card.phase === 'stored') finish();
  }
  function heard(message) {
    if (typeof message.ap !== 'string') return;
    let name = message.ap;
    try { name = decodeURIComponent(name); } catch (error) { /* a name the panel printed raw stays as it is */ }
    if (!card.aps.includes(name)) card.aps.push(name);
    if ($('wifiNets')) drawStatus();
  }
  function show(host) {
    const typed = card.host ? {ssid: field('wifiSsid'), pass: field('wifiPass')} : {ssid: '', pass: ''};
    if (card.host && card.host !== host) card.host.innerHTML = '';
    Object.assign(card, {host, changing: false});
    draw(typed);
  }
  // Another board, or another port: nothing asked yet, and nothing known about its Wi-Fi until it announces itself.
  function reset() {
    if (card.done) environment.asks(false);
    if (card.host) card.host.innerHTML = '';
    Object.assign(card, {host: null, phase: 'idle', board: null, why: '', changing: false, aps: [], done: null});
  }
  // The step, the only place the question is put: it asks, and the check waits for the owner.
  function step(host, done) {
    show(host);
    if (['stored', 'skipped'].includes(card.phase)) { done(); return; }   // a second verdict must not ask again once the owner has answered
    card.done = done;
    environment.asks(true);
    environment.send('wifi scan');
  }
  // @req WEB-116 - the step's card closes as it is answered: what became of the network, for the cards after it.
  const said = () => card.phase === 'stored' ? say('wifi.board.saved') : card.phase !== 'skipped' ? '' : say(card.board === 'had' ? 'wifi.board.had' : 'wifi.offline');
  return {reset, step, submit, result, announced, heard, phase: () => card.phase, said};
}

// The button names the step it consents to; a lamp map whose backlight slot (last of the bus's signals, as the probe's pl_backlight_slot) is a pin is a test, else a search.
const BACKLIGHT_SLOT = {spi: 6, rgb: 4, qspi: 7, dsi: 1, i80: 5};
// The card while the glass asks (HW-73, HW-106): what to do, the code field when a code is typed, the ways out.
// @req HW-134. null: the panel set no deadline (an e-paper trial), else the time the countdown ends.
const confirmDeadline = (seconds, at) => (seconds === 0 ? null : at + 1000 * (Number(seconds) || 30));
// @req WEB-75 - the panel's own deadline and this grace passed without a verdict: the page says so and asks again, it never counts on. A paper panel has no deadline.
const CONFIRM_GRACE_MS = 15000;
const confirmOverdue = (confirm, at) => confirm.until !== null && at > confirm.until + CONFIRM_GRACE_MS;
const confirmOverdueHtml = tx => '<div class="notice warn"><p>' + tx('confirm.overdue') + '</p></div><p><button class="btn" id="fpConfirmAsk">' + tx('confirm.ask') + '</button></p>';
const confirmSecondsLeft = (until, at) => (until === null ? null : Math.max(0, Math.ceil((until - at) / 1000)));
// The cable checklist after a failed e-paper trial: a loose ribbon gives no error.
const paperCheck = (confirm, translate) => (confirm.paper ? ' ' + translate('confirm.paper.check') : '');
const typedInput = confirm => ['digits', 'keys'].includes(confirm.input);
// The check the message belongs to; a panel that asks after a verdict was installed again, and that check has an end of its own.
function checkOf(flow, message) {
  if (message.state === 'asking' && flow.confirm && ['kept', 'reverted'].includes(flow.confirm.state)) flow.confirm = flow.proof = null;
  if (!flow.confirm) flow.confirm = {state: 'waiting', reached: []};
  return flow.confirm;
}
// @req HW-134
// Drawn again only when its shape changes: a redraw on every tick replaced the code field and dropped what was typed and the focus.
function drawConfirm(confirm, {box, $, tx, escapeHtml, send, seconds, orient, again}) {
  if (confirm.state === 'overdue') {
    box.innerHTML = confirmOverdueHtml(tx); delete box.dataset.shape;
    $('fpConfirmAsk').onclick = () => { Object.assign(confirm, {state: 'asking', until: Date.now()}); send('screen'); again(); };
    return;
  }
  const shape = confirm.orient ? orientCardHtml(tx) : confirmCardHtml(confirm, tx, escapeHtml);
  if (box.dataset.shape !== shape || !$('fpConfirmHead')) {   // a notice or nothing may stand where the question was
    box.dataset.shape = shape;
    box.innerHTML = '<p id="fpConfirmHead"></p>' + shape;
    if (confirm.orient) { orient.wire(); $('fpConfirmHead').innerHTML = confirmHeadHtml(confirm, seconds, tx); return; }
    $('fpOrient').onclick = () => orient.open();
    // Picture right, touch wrong: the panel goes on with the digits; nothing usable: reverted now, not in 30 s.
    if (confirm.input === 'touch') $('fpTouchWrong').onclick = () => send('screen digits');
    $('fpNothing').onclick = () => send('setup restore');
    $('fpSkip').onclick = () => send('screen skip');
    if (typedInput(confirm)) {
      $('fpConfirmGo').onclick = () => send('screen confirm ' + String($('fpConfirmDigits').value).trim().slice(0, 2));
      $('fpConfirmDigits').focus();
    }
  }
  $('fpConfirmHead').innerHTML = confirmHeadHtml(confirm, seconds, tx);
}
// @req WEB-91. The line under the corners: a miss, wrong digits, and once the panel worked the touch setting out (`derived`) a sentence that stays to the verdict.
function confirmNote(confirm, message, translate) {
  if (message.state === 'derived') confirm.derived = true;
  confirm.msg = message.state === 'missed' ? translate('confirm.missed', {n: Number(message.misses) || 1, of: Number(message.of) || 3})
    : message.state === 'digits' && !message.right ? translate('confirm.wrong', {tries: Number(message.tries_left) || 0}) : null;
}
function confirmHeadHtml(confirm, seconds, tx) {
  const touch = confirm.input === 'touch', typed = typedInput(confirm);
  return '<strong>' + tx('confirm.' + (touch || typed ? confirm.input : 'touch')) + '</strong> <span class="hint">' + (seconds === null ? tx('confirm.patient') : tx('confirm.left', {seconds})) + '</span>';
}
// Everything below that line; it holds the code field, so it is drawn again only when it differs.
function confirmCardHtml(confirm, tx, escapeHtml) {
  const touch = confirm.input === 'touch', typed = typedInput(confirm);
  return (touch ? '<p class="hint">' + tx('confirm.reached', {n: confirm.reached.length}) + '</p>' : '') +
    (typed ? '<p><input id="fpConfirmDigits" inputmode="numeric" maxlength="2" autocomplete="off" size="4"> ' +
      '<button class="btn" id="fpConfirmGo">' + tx('proof.check') + '</button></p>' : '') +
    (confirm.paper ? '<p class="hint">' + tx('confirm.slow') + ' ' + tx('confirm.paper.check') + '</p>' : '') +
    (confirm.derived ? '<p class="hint">' + tx('confirm.derived') + '</p>' : '') +
    (confirm.msg ? '<p class="hint">' + escapeHtml(confirm.msg) + '</p>' : '') +
    '<p><button class="btn ghost" id="fpNothing">' + tx('confirm.nothing') + '</button></p>' +   // @req WEB-108: one primary and one secondary, the rest behind More
    moreOptions(tx('card.more'), (touch ? '<button class="btn ghost" id="fpTouchWrong">' + tx('confirm.touchwrong') + '</button> ' : '') +
      '<button class="btn ghost" id="fpSkip">' + tx('confirm.skip') + '</button> <button class="btn ghost" id="fpOrient">' + tx('orient.link') + '</button>');
}

// @req WEB-91. A picture's turn as [swap, mirror x, mirror y]: the RGB driver swaps the axes first and mirrors the result, so a point lands at mirror(swap(point)).
const ORIENT_SHAPES = {mirror_x: [0, 1, 0], upside_down: [0, 1, 1], mirror_y: [0, 0, 1], turn_cw: [1, 1, 0], turn_ccw: [1, 0, 1], transpose: [1, 0, 0], transpose_anti: [1, 1, 1]};
const ORIENT_TRIES = 3;
// `second` first, then `first`.
const orientAfter = (first, second) => [first[0] ^ second[0], first[1] ^ (first[0] ? second[2] : second[1]), first[2] ^ (first[0] ? second[1] : second[2])];
const orientUndone = turn => (turn[0] ? [1, turn[2], turn[1]] : turn);
// The wiring that makes a picture upright, from the wiring it was drawn with and the shape the person saw (the glass's own turn is what is left over).
const orientCorrected = (wiring, seen) => orientAfter(wiring, orientUndone(seen));
const orientWord = (line, key) => { const found = new RegExp('(?:^| )' + key + '=(\\d+)').exec(line); return found ? Number(found[1]) : 0; };
// A shown rotation (rot, else rotm) turns the picture before the wiring draws it: what the person sees went out under the wiring after that turn, so the shape is undone there and the result turned back.
const ORIENT_QUARTERS = [[0, 0, 0], [1, 1, 0], [0, 1, 1], [1, 0, 1]];
const orientTurns = line => (/(?:^| )rot=\d/.test(line) ? orientWord(line, 'rot') : orientWord(line, 'rotm')) / 90 % 4;
const orientationOf = line => orientAfter([orientWord(line, 'swap_xy'), orientWord(line, 'mirror_x'), orientWord(line, 'mirror_y')], ORIENT_QUARTERS[orientTurns(line)]);
const orientWiringOf = (line, drawn) => orientAfter(drawn, ORIENT_QUARTERS[(4 - orientTurns(line)) % 4]);
function lineOriented(line, wiring) {
  const words = line.split(' ').filter(word => !/^(?:swap_xy|mirror_x|mirror_y)=/.test(word));
  return words.concat('swap_xy=' + wiring[0], 'mirror_x=' + wiring[1], 'mirror_y=' + wiring[2]).join(' ');
}
// @req WEB-24 @req WEB-61 @req HW-107 - what a probe test settled about a board, as the words of its setup line the test did
// not itself write: the orientation words a repair flips, the touch flips and SPI touch pins a passing tap run writes in, the
// `mac=` the panel alone is addressed with, the page's own `borrow=1`, and the order the words happen to stand in. Compared as
// whole strings, a board whose passing taps corrected its touch keys could not be recognised as the board that passed, so
// `boot panel` refused it with a log line nobody reads and the install planned the same pictures for the person again.
const TESTED_SETTLED = new RegExp('^(?:swap_xy|mirror_x|mirror_y|tswap_xy|tmirror_x|tmirror_y|tsda|tscl|tctrl|tcs|tmiso|mac|borrow)=');
const testedAs = line => String(line || '').split(' ').filter(word => word && !TESTED_SETTLED.test(word)).sort().join(' ');
// How the sample letter F looks in a shape, as the CSS matrix that draws it: x' = a x + c y, y' = b x + d y.
const orientMatrix = turn => (turn[0] ? [0, turn[2] ? -1 : 1, turn[1] ? -1 : 1, 0] : [turn[1] ? -1 : 1, 0, 0, turn[2] ? -1 : 1]);
const orientGlyph = turn => '<span class="fporient" style="display:inline-block;transform:matrix(' + orientMatrix(turn).join(',') + ',0,0)">F</span> ';
// @req WEB-106 - only a mirror is offered: a turn goes away when the person turns the screen, and one mirror flag mends either mirror.
const ORIENT_OFFERED = ['mirror_x'];
function orientCardHtml(tx) {
  const tiles = ORIENT_OFFERED.map((name, index) =>
    '<button class="btn" id="fpOrient' + index + '" data-v="' + name + '" aria-label="' + tx('orient.shape.' + name) + '">' + orientGlyph(ORIENT_SHAPES[name]) + tx('orient.shape.' + name) + '</button>').join(' ');
  return '<p><strong>' + tx('orient.head') + '</strong></p><div class="fpaskgrid" data-options="' + ORIENT_OFFERED.length + '">' + tiles +
    '<button class="btn ghost" id="fpOrientBack">' + tx('orient.back') + '</button></div>';
}

// @req WEB-91. The person names the shape the text has on the glass; the page sends the line that undoes it and the panel asks again.
function makeOrient({flow, environment, $, tx, translate, loop, redraw, failed}) {
  let tries = 0;
  const orient = {
    open() { flow.confirm.orient = true; redraw(); },
    // The tiles, wired; `back` draws what they replaced.
    wire(back) {
      ORIENT_OFFERED.forEach((name, index) => { $('fpOrient' + index).onclick = () => orient.send(name); });
      $('fpOrientBack').onclick = back || (() => { flow.confirm.orient = false; $('fpConfirm').dataset.shape = ''; redraw(); });
    },
    send(name) {
      if (tries >= ORIENT_TRIES) { failed(translate('fail.mirror')); return; }
      let refused = false;
      const sent = environment.orientLine(line => {
        const wiring = orientWiringOf(line, orientCorrected(orientationOf(line), ORIENT_SHAPES[name])), next = lineOriented(line, wiring);
        if (wiring[0] && orientWord(line, 'w') !== orientWord(line, 'h')) { refused = true; return null; }   // the RGB driver clips a swapped picture to a square
        environment.detail('orientation ' + (++tries) + ' of ' + ORIENT_TRIES + ': the text looked ' + name + '; sent swap_xy=' + wiring[0] + ' mirror_x=' + wiring[1] + ' mirror_y=' + wiring[2]);
        if (loop.installed || flow.passedLine) loop.installed = {line: next, board: flow.passedLine ? flow.passedLine.board : loop.installed.board};   // a kept verdict, from the proof too, is the corrected line's
        environment.clearTimeout(flow.confirmTimer);
        flow.confirm = flow.proof = null;
        $('fpProof').innerHTML = '';
        return next;
      });
      if (!sent) failed(translate(refused ? 'orient.nonsquare' : 'fail.mirror'));
    },
    // The same card where no check is running: the proof's answer, and a check that went back.
    card(host, back) { host.innerHTML = orientCardHtml(tx); orient.wire(back); },
    // The detection's own letter question: its answer is a line in Details, like each correction here.
    noted(line) { if (line.t === 'draw' && line.pattern === 'letter' && line.answer) environment.detail('orientation: the letter looked ' + line.answer + ' on ' + (line.map || 'the map')); },
    // After a revert: the countdown can run out while the shapes are read.
    late(back) {
      if (!environment.orientLine) return;
      $('fpProof').innerHTML += '<p><button class="btn ghost" id="fpOrientLate">' + tx('orient.link') + '</button></p>';
      $('fpOrientLate').onclick = () => orient.card($('fpProof'), back);
    },
  };
  return orient;
}

function consentAction(step) {
  const lines = step.commands.map(String), word = (line, key) => ((line.split(' ').find(part => part.startsWith(key + '=')) || '').split('=')[1] || '');
  const map = lines.find(line => line.startsWith('lamp map ') && line !== 'lamp map clear') || '';
  const known = Number(word(map, 'sig').split(',')[BACKLIGHT_SLOT[word(map, 'bus')] || 5]) >= 0;
  if (step.kind === 'lamp') return known ? 'consent.act.lamp' : 'consent.act.find';
  if (step.kind === 'draw') return 'consent.act.draw';
  // A rail step pulses the touch reset with the panel's supply held, which on some boards (a Tab5) blinks the screen: it tests power, not touch (R67).
  if (step.kind === 'rail') return 'consent.act.rail';
  return lines.some(line => /^(touchrst|xpt2046) /.test(line)) ? 'consent.act.touch' : 'consent.try';
}
// A weak candidate: the API says so, else only the probe's pin readings back it (the text is only parsed, never shown).
function weakOf(candidate) {
  const why = String(candidate.why || ''), i2c = Number((/I2C evidence (-?[\d.]+)/.exec(why) || [])[1]);
  return typeof candidate.weak === 'boolean' ? candidate.weak : why.includes('probe\'s shortlist') && !(i2c > 0);
}
// The pins a consent drives, in the closed disclosure every consent card carries (DEC-140).
const pinsDisclosure = (pins, tx) => '<details id="fpConsentPins"><summary>' + tx('cards.details') + '</summary><p>' + (pins.length ? tx('consent.drive', {pins: pins.join(', ')}) : tx('consent.drive.some')) + '</p></details>';
// Why the probe could not test, as the cause class that picks a text, or null when the pictures are the verdict: a map that is not ready (`why` "ctrl" is a refused controller name), a
// controller with no driver, any other error row, or a picture never answered. A picture answered `failed` is a real failure and outranks the rows after it.
// No square touched at all is no answer (R67): `untouched`, as the card says, never a touch that failed; no record at all is `silent`.
const touchOutcome = record => (!record ? 'silent' : record.outcome === 'failed' && !(record.hits || []).length ? 'untouched' : record.outcome);
// A picture's record: the last one that carries an answer, since a question that ran out is drawn and asked again (R67).
const lastDraw = (seen, picture) => { const own = seen.filter(line => line.t === 'draw' && line.pattern === picture); return own.filter(line => line.answer != null).pop() || own.pop(); };
function untestableCause(seen, map, drawn) {
  if (!map || map.ready !== true) return map && map.why === 'ctrl' ? 'ctrl' : 'map';
  if (seen.some(line => (line.t === 'driver' && line.using === 'none') || (line.t === 'lamp' && line.white === 'none')) || drawn.some(line => line && line.drawn === 'none')) return 'driver';
  if (drawn.some(line => line && line.drawn === 'failed')) return null;
  if (seen.some(line => line.t === 'err')) return 'map';
  return drawn.some(line => !line || line.drawn !== true) ? 'silent' : null;
}
// The consent is the offer card: the board in the heading, one fact line, the pins behind Details. The primary slot holds the step for a strong candidate, Not this board for a weak one.
function showConsent({$, environment, tx, draw}, shown, handlers) {
  const {candidate, card, commands, step} = shown, pins = drivenPins(commands), weak = weakOf(candidate);
  const facts = [card.inch && tx('consent.size', {inch: card.inch}), ['round', 'rect'].includes(card.shape) && tx('consent.shape.' + card.shape), card.controller && environment.esc(card.controller)].filter(Boolean);   // @req SEC-30 - the list's own words
  const tryButton = '<button class="btn' + (weak ? ' ghost' : '') + '" id="fpTry">' + tx(consentAction(step)) + '</button>', notButton = '<button class="btn' + (weak ? '' : ' ghost') + '" id="fpNotThis">' + tx('consent.no') + '</button>';
  environment.waiting(true);
  draw('offer', '<div id="fpConsent" data-board="' + shown.board + '">' + (facts.length ? '<p id="fpConsentFacts">' + facts.join(', ') + '</p>' : '') +
    (weak ? '<p class="hint warn" id="fpConsentWeak">' + tx('consent.weak') + '</p>' : '') + (blinks(commands) ? '<p id="fpConsentBlink">' + tx('consent.blink') + '</p>' : '') + pinsDisclosure(pins, tx) + '</div>',
    {head: tx(weak ? 'loop.possibly' : 'loop.candidate', {name: shown.name}), primary: weak ? notButton : tryButton, secondary: weak ? tryButton : notButton});
  $('fpTry').onclick = handlers.yes;
  $('fpNotThis').onclick = handlers.no;
  $(weak ? 'fpNotThis' : 'fpTry').focus();
}

// --- a verdict on the glass, joined to the setup session that led to it (@req WEB-30) ---------------------------------
// The panel's screen/1 report as the screen/2 attempt the service links to a session, by that session's key: the only way a kept
// setup is joined to the scan or the pick that led to it. It adds the session's random id and nothing about the person.
function linkedReport(report, session) {
  const r = report.result || {}, change = report.source === 'restore' ? 'restore' : ['settings', 'control', 'touch', 'display'].includes(report.source) ? 'setting' : 'initial';
  return compact({schema: 'screen/2', session: session.id, panel: report.panel || undefined, dropped: report.dropped, record: report.record, client: report.client,
    attempt: compact({id: report.id, config: report.config, change, source: report.source, firmware: report.firmware, provenance: report.origin ? {kind: report.origin} : undefined,
      verdict: r.ok ? 'kept' : 'reverted', reason: r.reason, elapsed_ms: r.seconds === undefined ? undefined : r.seconds * 1000}),
    test: compact({id: report.id, input: r.input, evidence: r.evidence, misses: r.misses, reached: r.reached, unreached: r.unreached})});
}
// Whether a report is about the board chosen from the list: the panel also lists older reports, of another setup.
const ofChosen = (report, chosen) => !!chosen && !!chosen.board && lineFields(report.config).id === lineFields(chosen.line).id;
// The outcome of a board chosen from the list, which the probe never measured: the board, that it was picked, and how the glass judged it.
function pickedOutcome(report, chosen, confirm) {
  const ok = !!(report.result || {}).ok;
  if (!ofChosen(report, chosen) || !confirm || confirm.state !== (ok ? 'kept' : 'reverted')) return null;
  return Object.assign({confirmed: {board: chosen.board, how: 'picked', variant: null}, success: ok}, ok ? {} : {failed_stage: 'screen'});
}
// Posts a report under the session held, then a pick's outcome: the service counts a success only once it holds the kept attempt.
// A session the service refuses the link for (gone, or a report it takes only unlinked) never costs the report: it goes alone.
function screenPost({flow, env, call, probed}) {
  return async report => {
    // The session a pick opened takes only reports about the board picked, also once the flow works in it.
    const chosen = env.chosen(), picked = !flow.session || (!!flow.pick && flow.session.id === flow.pick.id);
    const held = !picked ? flow.session : ofChosen(report, chosen) ? flow.pick : null;
    if (held && held.key && report.schema === 'screen/1' && !env.shareOff()) {
      const out = await call('POST', '/v1/screen-reports', linkedReport(report, held), held.key, true);
      if (!out) return out;
      const outcome = !out.rejected && !probed() && pickedOutcome(report, chosen, flow.confirm);
      if (outcome && !(await call('POST', '/v1/identify/' + encodeURIComponent(held.id) + '/outcome', outcome, held.key, true))) return null;   // the panel keeps the report, and both go again
      if (!out.rejected) return out;
    }
    return call('POST', '/v1/screen-reports', report, null, true);
  };
}

// @req WEB-46 A restart on the same board: its answers go to the fresh session and its struck lines with the first candidate request; another board starts clean.
const SAME_BOARD = ['chip', 'rev', 'flash', 'psram'];
async function carryOver(flow, loop, call) {
  const carry = loop.carry, asked = carry ? Object.keys(carry.answered) : [];
  loop.carry = null;
  if (!carry || !SAME_BOARD.every(field => JSON.stringify(carry.raw[field]) === JSON.stringify((flow.raw || {})[field]))) return;
  Object.assign(loop.answered, carry.answered);
  loop.pending.unshift(...carry.struck); loop.struck.push(...carry.struck);
  if (asked.length) await call('POST', '/v1/identify/' + encodeURIComponent(flow.session.id) + '/answers', {answers: carry.answered, asked}, flow.session.key, true);
}

// --- the probe-first install's pure parts ----------------------------------------------------------------------
// The pictures the probe draws for a chosen board, and what an answer to each means: a list of the faults a flag mends, [] for a pass;
// an answer not listed (noise, nothing, no square) is no flag's to mend.
const FILLS = ['blue', 'red', 'green', 'white'], PICTURE_HOLD_MS = 60000;
// @req WEB-88 - red and green come after the colours people tell apart best.
const PICTURES = ['stripes', 'blue', 'white', 'red', 'green', 'corner'];
// @req WEB-91. A probe that draws the letter (hello `letter`) is asked it in place of the corner square, which cannot see a transpose.
const picturesFor = hello => PICTURES.map(picture => (picture === 'corner' && hello && hello.letter === true ? 'letter' : picture));
const PICTURE_FAULTS = {
  stripes: {ok: []},
  corner: {tl: [], tr: ['image.mirrored_x'], bl: ['image.mirrored_y'], br: ['image.rotated']},
  letter: {ok: [], mirror_x: ['image.shape:mirror_x'], upside_down: ['image.shape:upside_down'], mirror_y: ['image.shape:mirror_y'], turn_cw: ['image.shape:turn_cw'],
    turn_ccw: ['image.shape:turn_ccw'], transpose: ['image.shape:transpose'], transpose_anti: ['image.shape:transpose_anti']},
};
// @req WEB-106 @req WEB-109 - "I do not know" (an answer the probe itself offers on every picture, probe/main/lamp.c) and a question that timed out with no
// answer at all are facts about the person, not about the board. Scored as a fault they made the page say "The settings did not pass the test"
// and stop the install, blaming the hardware for what the page does not know. A picture nobody could place, or too few fills named for the four
// to be scored at all (COLOUR_SCORE_MIN), leaves the test with no verdict instead.
const unsaid = answer => !answer || answer === 'unknown' || answer === 'other';   // `agreement`'s zero set: the answers that carry no evidence
// @req WEB-106 - a ramp drawn inverted, mirrored, turned or with red and blue swapped looks wrong too: where the other pictures name a fault a
// flag mends, "something looks wrong" on the stripes is that fault, which the flip mends and the test after it checks.
function pictureFaults(lines, colourKinds) {
  const faults = lines.map(line => (PICTURE_FAULTS[line.pattern] || {})[line.answer]);
  const excused = index => colourKinds && (colourKinds.length > 0 || faults.some(fault => fault && fault.length)) && faults.every((fault, other) => other === index || fault);
  return lines.map((line, index) => (line.pattern === 'stripes' && line.answer === 'garbled' && excused(index) ? [] : faults[index]));
}
// @req SRV-80 @req WEB-78 - what the glass shows of the four fills when the drawn line differs from it in these flags, or loses one colour channel;
// the service holds the same rows. A byte swap shows the green fill red or crimson.
const COLOUR_ROWS = [
  {flags: [], seen: ['blue', 'red', 'green', 'white']},
  {flags: ['colour.swapped'], seen: ['red', 'blue', 'green', 'white']},
  {flags: ['colour.inverted'], seen: ['yellow', 'cyan', 'magenta', 'black']},
  {flags: ['colour.inverted', 'colour.swapped'], seen: ['cyan', 'yellow', 'magenta', 'black']},
  {flags: ['image.garbled'], seen: ['green', 'blue', 'red|magenta', 'white']},
  {flags: ['image.garbled', 'colour.swapped'], seen: ['green', 'red', 'blue', 'white']},
  {flags: ['colour.inverted', 'image.garbled'], seen: ['magenta', 'yellow', 'cyan', 'black']},
  {flags: ['colour.inverted', 'image.garbled', 'colour.swapped'], seen: ['magenta', 'cyan', 'yellow', 'black']},
  {flags: [], dead: true, seen: ['black', 'red', 'green', 'yellow']},
  {flags: [], dead: true, seen: ['blue', 'black', 'green', 'cyan']},
  {flags: [], dead: true, seen: ['blue', 'red', 'black', 'magenta']},
];
// Agreement of one named colour with a row's: 1 equal (grey is white or black), -1 differs, 0 when the person could not say.
const agreement = (named, shown) => (!named || named === 'other' || named === 'unknown' ? 0
  : shown.split('|').includes(named) || (named === 'grey' && (shown === 'white' || shown === 'black')) ? 1 : -1);
// The best-agreeing rows and their score; three of the four colours must agree, or the test is failed and the person is not sent on.
const COLOUR_SCORE_MIN = 3;
function colourVerdict(named) {
  const scored = COLOUR_ROWS.map(row => ({row, score: row.seen.reduce((sum, shown, index) => sum + agreement(named[index], shown), 0)}));
  const score = Math.max(...scored.map(entry => entry.score)), rows = scored.filter(entry => entry.score === score).map(entry => entry.row);
  // A flag is flipped only if every best row has it; a dead channel or no common flag is no setting's to mend.
  const common = rows[0].flags.filter(flag => rows.every(row => row.flags.includes(flag)));
  const mendable = score >= COLOUR_SCORE_MIN && !rows.some(row => row.dead) && (common.length > 0 || rows.length === 1);
  return {score, kinds: mendable ? common : null};
}
// The four fills' records as the verdict and the `colour` line that goes back with the session: what was named and drawn, the swap each bus applied, the score.
function colourOutcome(drawn) {
  const fills = FILLS.map(fill => drawn.find(line => line.pattern === fill)), colours = colourVerdict(fills.map(line => line.answer));
  return {kinds: colours.kinds, line: {t: 'colour', answers: fills.map(line => line.answer), rgb565: fills.map(line => line.rgb565), swap_applied: fills.map(line => line.swap_applied), score: colours.score, outcome: colours.kinds ? 'placed' : 'failed'}};
}
const MAP_KEYS = ['ctrl', 'bus', 'w', 'h', 'dw', 'sig', 'data', 'ispi', 'rgb', 'invert', 'bl_low', 'swap_xy', 'mirror_x', 'mirror_y', 'pwr', 'bgr', 'swap_bytes', 'gap', 'exp', 'expa', 'expbus', 'expio', 'explow', 'expup', 'exhold', 'dsi', 'borrow'];   // borrow: HW-164, set only by the page for a card that has shown the borrowed callout
const MAP_BUSES = ['spi', 'i80', 'rgb', 'dsi', 'qspi'], REPAIR_FLAGS = ['invert', 'bgr', 'swap_xy', 'mirror_x', 'mirror_y', 'swap_bytes'];
const SPACES = new RegExp('\\s+'), MAP_ID = new RegExp('^[A-Za-z0-9_.-]{1,39}$'), EPAPER = new RegExp('^(SSD168|UC81)');
// An e-paper by its controller's family, or by the BUSY pin an SPI line names eighth, which only an e-paper's line carries (HW-23).
const epaperLine = fields => EPAPER.test(fields.ctrl || '') || (fields.bus === 'spi' && Number((fields.sig || '').split(',')[7]) >= 0);
const lineFields = line => Object.fromEntries(String(line || '').split(SPACES).filter(word => word.includes('=') && !word.startsWith('mac=')).map(word => [word.slice(0, word.indexOf('=')), word.slice(word.indexOf('=') + 1)]));
// The console lines that stage a setup line on the probe (`lamp map`, 95 bytes at most each), `lamp map clear` first; null when a word does not fit.
// MAP_KEYS is the probe's lamp-map key table (probe/main/logic.c): a key missing here is dropped silently and the panel stays dark.
function mapLines(line) {
  const fields = lineFields(line), words = ['id=' + (MAP_ID.test(fields.id || '') ? fields.id : 'chosen')].concat(MAP_KEYS.filter(key => key in fields).map(key => key + '=' + fields[key]));
  const lines = ['lamp map clear'];
  let current = 'lamp map';
  for (const word of words) {
    if (('lamp map ' + word).length > QUESTION_LINE_MAX) return null;
    if ((current + ' ' + word).length > QUESTION_LINE_MAX) { lines.push(current); current = 'lamp map'; }
    current += ' ' + word;
  }
  return lines.concat(current);
}
// What the probe can test of a chosen board, or why not: {lines} or {why}. `lamp map` takes every bus word the probe knows; which of them it draws is
// the probe's hello `draws`, read in testBoard once it is flashed. An e-paper (one picture, no touch), no setup line, or no probe build for the chip is checked on the panel after install.
function testPlan(chip, line, probeChips) {
  const fields = lineFields(line);
  if (!line) return {why: 'line'};
  if (!(probeChips || []).includes(chip)) return {why: 'chip'};
  if (!MAP_BUSES.includes(fields.bus)) return {why: 'bus'};
  if (epaperLine(fields)) return {why: 'epaper'};
  const lines = mapLines(line);
  return lines ? {lines} : {why: 'long'};
}
// @req WEB-106 - the probe's touch test for a line's own touch part: `touch i2c` with its pins, controller and reset, or `touch spi` with its CS; null without one.
function touchCommandOf(line) {
  const fields = lineFields(line), word = (key, name) => (fields[key] && fields[key] !== '-1' ? ' ' + name + '=' + fields[key] : '');
  if (fields.tcs && fields.tcs !== '-1') return 'touch spi cs=' + fields.tcs + word('tirq', 'int') + (fields.tctrl ? ' ctrl=' + fields.tctrl : '');
  if (!fields.tsda || !fields.tscl || fields.tsda === '-1' || fields.tscl === '-1') return null;
  return 'touch i2c sda=' + fields.tsda + ' scl=' + fields.tscl + word('tctrl', 'ctrl') + word('trst', 'rst');
}
// The service's repaired line judged: only flags of the chosen line differ, and those are flipped on the chosen line itself, so no pin or word
// the service's normal form dropped is lost. {line, changed} or null.
function flagRepair(original, offered) {
  const mine = lineFields(original), theirs = lineFields(offered);
  if (MAP_KEYS.some(key => !REPAIR_FLAGS.includes(key) && key !== 'bl_low' && key !== 'borrow' && (mine[key] || '') !== (theirs[key] || ''))) return null;
  const flips = REPAIR_FLAGS.filter(key => (theirs[key] || '0') !== (mine[key] || '0'));
  if (!flips.length) return null;
  const words = String(original).split(SPACES).filter(Boolean).map(word => (flips.includes(word.split('=')[0]) ? word.split('=')[0] + '=' + theirs[word.split('=')[0]] : word));
  for (const key of flips) if (!(key in mine)) words.push(key + '=' + theirs[key]);
  return {line: words.join(' '), changed: flips.map(key => key + '=' + theirs[key]).join(', ')};
}
// A console line the probe printed, as the service takes it: parsed, a MAC dropped at any depth; null for anything else or credential-like.
function probeLineOf(raw) {
  const text = String(raw).trim();
  if (!text.startsWith('{') || FP_SECRET.test(text)) return null;
  try {
    const line = JSON.parse(text, (key, value) => (key === 'mac' ? undefined : value));
    return line && typeof line === 'object' && typeof line.t === 'string' ? line : null;
  } catch (error) { return null; }
}
// An importer's board file read into the page's record: pins, RGB timing, flags and touch (the importer's `unknown`/`none` are -1).
const pin = v => (Number.isInteger(v) ? v : -1);
function pinsOf(src) {
  const pins = {};
  for (const k of ['sck', 'mosi', 'miso', 'cs', 'dc', 'rst', 'backlight', 'busy', 'wr', 'rd', 'de', 'vsync', 'hsync', 'pclk']) {
    if (k in src) pins[k] = pin(src[k]);
  }
  if (Array.isArray(src.data)) { pins.data = src.data.map(pin); pins.data_width = src.data.length; }
  if (src.backlight_active === 'low') pins.bl_low = true;
  return pins;
}
const rgbTimingOf = timing => (Number.isInteger(timing.pclk_hz) ? {pclk_hz: timing.pclk_hz, hpw: timing.hsync_pulse, hbp: timing.hsync_back,
  hfp: timing.hsync_front, vpw: timing.vsync_pulse, vbp: timing.vsync_back, vfp: timing.vsync_front, hsync_idle_low: !timing.hsync_active_low,
  vsync_idle_low: !timing.vsync_active_low, pclk_neg: !!timing.pclk_active_neg} : null);
const flagsOf = (p, pins) => ({swap_xy: !!p.swap_xy, mirror_x: !!p.mirror_x, mirror_y: !!p.mirror_y,
                               bgr: p.rgb_order === 'bgr', invert: !!p.invert, bl_low: !!pins.bl_low});
function touchOf(tc) {
  const tp = Object.assign({}, tc || {}, (tc || {}).pins || {});
  if (Number.isInteger(tp.cs) && Number.isInteger(tp.miso) && (tp.bus === 'spi' || /XPT2046/i.test(String(tp.controller)))) return {bus: 'spi', sda: -1, scl: -1, cs: tp.cs, miso: tp.miso, controller: (tc || {}).controller};
  return Number.isInteger(tp.sda) && Number.isInteger(tp.scl) ? {sda: tp.sda, scl: tp.scl, controller: (tc || {}).controller} : null;
}
// Milliseconds each phase took, for the phases that started and ended.
function timingOf(times) {
  const out = {};
  for (const phase of ['detect', 'questions', 'flash', 'screen']) if (times[phase + '0'] !== undefined && times[phase + '1'] !== undefined) out[phase] = Math.max(0, times[phase + '1'] - times[phase + '0']);
  return out;
}
// The package writes an absent optional as null; the service's strict schemas want it left out.
const compact = object => Object.fromEntries(Object.entries(object).filter(([, value]) => value !== null && value !== undefined));
// The service's proof, upper-cased for the QR's alphanumeric mode (§5.6), or null when it gave none usable.
function proofOf(r) {
  const c = r && r.proof && r.proof.url && r.proof.check;
  const d = c ? String(c.digits) : '';
  if (!c || d.length !== 2 || ![...d].every(x => x >= '0' && x <= '9')) return null;
  const col = String(c.colours || '').toLowerCase();
  return {url: String(r.proof.url), digits: d, colours: col.length === 3 && [...col].every(x => 'rgb'.includes(x)) ? col : ''};
}
// The card for a screen verdict that settles the setup: kept (the touch verdict missing is said) or none came.
function confirmNoticeHtml(message, method, unverified, tx) {
  const key = !message ? 'confirm.unverifiable' : method === 'skipped' ? 'confirm.skipped' : 'confirm.kept';
  return '<div class="notice ' + (message ? 'good' : 'warn') + '"><strong>' + tx(key) + '</strong>' +
    (message && method !== 'skipped' && unverified ? '<p>' + tx('confirm.touch.unverified') + '</p>' : '') + '</div>';
}
// @req WEB-75 - causes where a retry cannot differ: the probe has no way to test this part.
const TOUCH_CANNOT = ['no_driver', 'e_paper'];
// A step no finger failed but that could not be checked (no record at all counts): the card says so and that it blocks the confirmation.
const touchBlocked = record => !record || record.outcome === 'untestable';
const touchCannot = record => !!record && record.outcome === 'untestable' && TOUCH_CANNOT.includes(record.cause);
// The error card's heading and More (WEB-82: its two buttons are the card's own): another board always, a support request where the page can make one and the part has no driver.
const touchSlots = (record, tx, button, askable) => ({head: tx(touchBlocked(record) ? 'touch.blocked.head' : 'touch.failed.head'),
  link: moreOptions(tx('card.more'), button('fpTouchOther', 'consent.no', 'btn ghost') + (touchCannot(record) && askable ? ' ' + button('fpTouchSupport', 'notrec.support', 'btn ghost') : ''))});
// @req HW-107 - a passed test whose taps fit another orientation: said, and the person goes on.
const touchFixedHtml = tx => '<div id="fpTouchFixed"><p>' + tx('touch.corrected.body') + '</p><div class="fpaskgrid" data-options="1"><button class="btn" id="fpTouchGo">' + tx('touch.go') + '</button></div></div>';
// The error card: what happened in the page's words, and the ways on (never a way past).
function touchFailedHtml(record, tx) {
  const hits = record && Array.isArray(record.hits) ? record.hits.filter(hit => hit && hit.hit === true).length : 0, blocked = touchBlocked(record);
  const why = !record || record.cause === 'no_answer' ? 'touch.failed.silent' : touchCannot(record) ? 'touch.blocked.' + record.cause : record.outcome === 'untestable' ? 'touch.failed.unready' : null;
  const retry = touchCannot(record) ? '' : '<button class="btn ghost" id="fpTouchRetry">' + tx('touch.retry') + '</button>';
  return '<div id="fpTouch"><p>' + (why ? tx(why) : tx('touch.failed.some', {hit: hits, total: 4})) + (blocked ? ' ' + tx('touch.blocked.counts') : '') +
    '</p><div class="fpaskgrid" data-options="' + (retry ? 2 : 1) + '">' + retry + '<button class="btn ghost" id="fpTouchNone">' + tx('touch.none') + '</button></div></div>';
}
// @req WEB-73 - the button listen: one card on an e-paper shortlist, before any pin is driven. It waits for the person as long as it takes and re-asks the probe after each closing line.
const LISTEN_COMMAND = 'listen pins=auto ms=4000', LISTEN_HELLO_MS = 500, LISTEN_REFUSED = new RegExp('^(listen|usage: listen|a panel is up)');
const epaperLeads = (candidates, answered) => answered.tech === 'epaper' || (candidates.length > 0 && candidates.every(candidate => epaperLine(lineFields(candidate.line))));
function makeListen({env, $, t, button, draw, hold, lines}) { // namecheck: ok env and t are this file's own names for the page environment and the translator
  let now = null;
  const wanted = (reply, hello, loop) => stepOf(reply).kind !== 'ask' && !now && !!hello && hello.fwk === 'probe' && !loop.probeGone && epaperLeads(reply.candidates || [], loop.answered);
  function start(resume) {
    now = {pins: [], encoder: [], reset: false, restarting: false, over: false, timer: null, resume};
    hold(false); env.waiting(true);
    draw('listen', '<div id="fpListen"><p>' + esc(t('listen.body')) + '</p><p id="fpListenNote" role="status"></p><p id="fpListenPins"></p></div>',
      {head: esc(t('listen.head')), primary: button('fpListenDone', 'listen.done'), secondary: button('fpListenNone', 'listen.none', 'btn ghost')});
    $('fpListenDone').onclick = () => finish(false);
    $('fpListenNone').onclick = () => finish(true);
    env.send(LISTEN_COMMAND);
  }
  function heard(pin) {
    if (now.pins.includes(pin)) return;
    now.pins.push(pin);
    now.pins.sort((first, second) => first - second);
    if ($('fpListenPins')) $('fpListenPins').textContent = now.pins.map(known => t('listen.pin', {pin: known})).join(', ');
  }
  function closed(line) {
    const seen = pair => now.encoder.some(known => known[0] === pair[0] && known[1] === pair[1]);
    line.pressed.filter(Number.isInteger).forEach(heard);
    for (const pair of Array.isArray(line.encoder) ? line.encoder : []) if (Array.isArray(pair) && !seen(pair)) now.encoder.push(pair);
    if (!now.restarting) env.send(LISTEN_COMMAND);
  }
  function line(parsed) {
    if (!now || now.over) return;
    if (parsed.t === 'press' && Number.isInteger(parsed.pin)) heard(parsed.pin);
    else if (parsed.t === 'listen' && Array.isArray(parsed.pressed)) closed(parsed);
    else if (parsed.t === 'board' || parsed.t === 'state') restarted();
    else if (parsed.t === 'err' && (LISTEN_REFUSED.test(parsed.msg || '') || /^listen/.test(parsed.cmd || ''))) finish(false, true);
  }
  // The probe restarted under the card (RESET, or the link came back): keep the pins, say so, ask hello until it answers, then listen again.
  function restarted() {
    if (!now || now.over || now.restarting) return;
    now.restarting = now.reset = true;
    if ($('fpListenNote')) $('fpListenNote').textContent = t('listen.reset');
    const ask = () => { env.send('hello'); now.timer = env.setTimeout(ask, LISTEN_HELLO_MS); };
    ask();
  }
  function resume() {
    if (!now || now.over || !now.restarting) return;
    now.restarting = false;
    env.clearTimeout(now.timer);
    env.send(LISTEN_COMMAND);
  }
  // The result is a trace row among the probe lines: the identify record has no field for it.
  function finish(none, unavailable = false) {
    if (now.over) return;
    now.over = true;
    env.clearTimeout(now.timer);
    lines().push(compact({t: 'buttons', buttons: none || unavailable ? [] : now.pins, encoder: none || unavailable || !now.encoder.length ? null : now.encoder,
                          none: none || null, unavailable: unavailable || null, reset: now.reset || null}));
    now.resume();
  }
  return {wanted, start, line, restarted, resume, reset: () => { now = null; }, stop: () => { if (now) { now.over = true; env.clearTimeout(now.timer); } }};
}
// @req WEB-61 - the touch keys a passed SPI touch test established replace the line's own: the panel's SPI2 bus is the display's, so its MISO is the touch part's.
function touchLine(line, record) { return touchFlipsLine(touchPinsLine(line, record), record); }
// @req HW-107 - the orientation the taps called for goes into the line as the touch-only keys, in place of any the line had.
function touchFlipsLine(line, record) {
  const corrected = record && record.outcome === 'passed' && record.corrected;
  const keys = ['tswap_xy', 'tmirror_x', 'tmirror_y'];
  if (!corrected || typeof corrected !== 'object') return line;
  return line.split(' ').filter(word => !keys.some(key => word.startsWith(key + '='))).concat(keys.filter(key => corrected[key] === 1).map(key => key + '=1')).join(' ');
}
function touchPinsLine(line, record) {
  const signals = /(?:^| )sig=(-?\d+),(-?\d+),(-?\d+)/.exec(line), miso = signals ? Number(signals[3]) : -1;
  if (!record || record.bus !== 'spi' || !/(?:^| )bus=spi(?: |$)/.test(line) || !Number.isInteger(record.cs) || record.cs < 0 || miso < 0) return line;
  return line.split(' ').filter(word => !/^(?:tsda|tscl|tctrl|tcs|tmiso)=/.test(word)).concat('tsda=-1', 'tscl=-1', 'tctrl=XPT2046', 'tcs=' + record.cs, 'tmiso=' + miso).join(' ');
}
// A step the probe carries out: console lines of one of its kinds.
const PROBE_STEPS = ['scan', 'rail', 'lamp', 'draw', 'touch'], NOT_FOUND = ['none', 'not_found'];
// Only i2cscan needs no button: it pulls the candidate pair low and sends addresses, no data byte (DEC-142); every other verb holds or pulses pins the candidate's map names.
const drivesPins = step => step.commands.some(command => String(command).split(' ')[0] !== 'i2cscan');
const needsConsent = (loop, candidate, step) => drivesPins(step) && !(candidate && loop.consent[candidate.board] === 'yes');
const PIN_KEYS = ['sig', 'data', 'ispi', 'pairs', 'sda', 'scl', 'rst', 'int', 'cs', 'sck', 'mosi', 'miso', 'pin', 'control'];
// The pins a step's lines name, as numbers, sorted: `sig=` and the pin keys list them, `pins=` pairs each with a level.
function drivenPins(commands) {
  const pins = new Set();
  for (const command of commands) for (const word of command.split(' ').slice(1)) {
    const [key, value = ''] = word.split('=');
    if (key === 'pins' || key === 'pwr') value.split(',').forEach(entry => pins.add(entry.split(':')[0]));
    else if (PIN_KEYS.includes(key)) value.split(/[,/]/).forEach(pin => pins.add(pin));
  }
  return [...pins].filter(pin => /^\d+$/.test(pin)).map(Number).sort((first, second) => first - second);
}
const isProbeStep = step => PROBE_STEPS.includes(step.kind) && Array.isArray(step.commands) && step.commands.length > 0;
// While a run prepares or writes the board the page's one busy state refuses what would start a second serial action.
function busyNow(environment) { return !!(environment.busy && environment.busy()); }
// Start detection for the primary slot: none while the probe runs, or while a card or the remembered board waits on the person (its button is the one).
function identifyButton(environment, tx, running) {
  const busy = busyNow(environment);
  if ((environment.holding && environment.holding()) || (running && !busy)) return '';
  return '<button class="btn" id="fpIdentify"' + (busy ? ' disabled aria-disabled="true"' : '') + '>' + tx('choice.identify') + '</button>';
}
// @req WEB-76 - Start detection, focused when it appears late; once a run started, its question stands alone without the note, the check strip and the disclosure.
function drawStartSlot(byId, environment, tx, running, serviceUp) {
  const startShown = () => byId('slotPrimary').innerHTML.includes('id="fpIdentify"'), hadStart = startShown();
  byId('slotPrimary').innerHTML = serviceUp ? identifyButton(environment, tx, running) : '';
  const started = (environment.holding && environment.holding()) || running || busyNow(environment);
  for (const id of ['detectNote', 'detectShare', 'probeWarn', 'detectMore']) if (byId(id)) byId(id).hidden = !!started;
  const typing = document.activeElement && ['INPUT', 'TEXTAREA', 'SELECT'].includes(document.activeElement.tagName);
  if (startShown() && !hadStart && !running && !typing) byId('fpIdentify').focus();   // a late answer never takes focus from a field being typed in
}
// The line under the safety text: the probe running, or why Start detection waits.
function choiceLine(environment, tx, running) {
  const busy = busyNow(environment);
  if (environment.holding && environment.holding()) return '';
  if (running && !busy) return '<p class="fprunning" id="fpRunning"><strong>' + tx('choice.running') + '</strong> ' + tx('choice.running.next') + '</p>';
  return '<p class="busywhy" id="identifyWhy"' + (busy ? '>' + tx('busy.' + environment.busy()) : ' hidden>') + '</p>';
}
// A candidate the loop shows, and the boards it has shown.
function opened(loop, candidate) {
  if (!loop.seen.includes(candidate.board)) loop.seen.push(candidate.board);
  return candidate;
}
// The probe takes no answer outside its options: "I don't know" sends nothing and leaves the question to its own timeout.
// A question with no options is free text (the probe's `ui: text`); its console line holds 95 characters, the tag included.
const QUESTION_LINE_MAX = 95;
const answerTag = asked => '@' + asked.seq + ' ';
// One send per question: the field and button lock, a second line would reach the probe as a stale answer.
function wireTextAnswer(field, send, submit) {
  send.onclick = () => { field.disabled = send.disabled = true; submit(field.value.replace(/[\r\n]+/g, ' ')); };
  field.onkeydown = event => { if (event.key === 'Enter') send.onclick(); };
  field.focus();
}
// @req WEB-62 @req WEB-90 The lamp question in the page's language: it names what it tests (the picture, the backlight, or a screen with nothing driven) and offers a flash, no change, or dark.
const LAMP_ANSWERS = ['lit', 'steady', 'dark', 'again'];
const blinks = commands => commands.some(command => /^lamp .*\bblink=\d+/.test(command));
// The page words this question itself: a draw card always, any other when the service's step names it with options.
const ownsQuestion = (step, asked) => DRAW_QUESTIONS.includes(asked.id) || !!step.question && step.question.id === asked.id && Array.isArray(step.question.options);
function ownQuestion(step, translate) {
  const id = (step.question || step.asking).id;
  if (DRAW_QUESTIONS.includes(id)) return drawQuestion(id, step, translate);
  return id === 'lamp.lit' ? lampQuestion(step, translate) : step.question;
}
const commandNumber = (command, key) => Number((new RegExp('\\b' + key + '=(\\d+)').exec(command) || [])[1]);
function lampQuestion(step, translate) {
  const last = step.commands[step.commands.length - 1], pins = drivenPins([last]), white = /white=1/.test(last), shown = translate(white ? 'ask.lamp.white' : 'ask.lamp.nothing');
  const seconds = Math.round(commandNumber(last, 'hold') / 1000);
  if (!blinks([last])) {
    const nothing = !pins.length && !white, details = shown + (pins.length ? ' ' + translate('ask.lamp.pins', {pins: pins.join(', ')}) : '');
    return {id: 'lamp.lit', text: nothing ? translate('ask.lamp.bare', {seconds}) : translate('ask.lamp.lit'), details, preview: {kind: nothing ? 'glow' : 'steady'},
            options: [{value: 'lit', label: translate('ask.lamp.lit.yes')}, {value: 'dark', label: translate('ask.lamp.lit.no')}]};
  }
  const details = pins.length ? shown + ' ' + translate(/pins=\d+:0/.test(last) ? 'ask.lamp.pins.blink.low' : 'ask.lamp.pins.blink', {pins: pins.join(', ')}) : translate('ask.lamp.frame');
  const offered = step.asking.opts.map(option => option.v);
  return {id: 'lamp.lit', text: translate(pins.length ? 'ask.lamp.backlight' : 'ask.lamp.pixels', {seconds}), details, preview: {kind: 'blink', rate: commandNumber(last, 'blink')},
          options: LAMP_ANSWERS.filter(value => offered.includes(value)).map(value => ({value, label: translate('ask.lamp.blink.' + value)}))};
}
// @req WEB-68 - the colour checks of HW-111 in the page's words: one preview of what the probe drew, a button per answer it offers, and its own I do not know.
const LETTER_ASKED = ['ok', 'mirror_x', 'unknown'];
const DRAW_QUESTIONS = ['draw.bars', 'draw.corner', 'draw.letter', 'draw.blue', 'draw.red', 'draw.green', 'draw.white', 'draw.stripes'];
const DRAW_PREVIEWS = {'draw.bars': 'bars', 'draw.corner': 'corner', 'draw.letter': 'letter', 'draw.blue': 'fill-blue', 'draw.red': 'fill-red', 'draw.green': 'fill-green', 'draw.white': 'fill-white', 'draw.stripes': 'stripes'};
// @req WEB-88 - colour answers in the order people tell apart best, red and green late; the others keep the probe's order.
const COLOUR_TILES = ['blue', 'yellow', 'white', 'black', 'cyan', 'magenta', 'grey', 'red', 'green'];
const tileRank = value => (COLOUR_TILES.includes(value) ? COLOUR_TILES.indexOf(value) : COLOUR_TILES.length + (value === 'unknown' ? 1 : 0));
function drawQuestion(id, step, translate) {
  if (id === 'draw.bars') return barsQuestion(step, translate);
  // @req WEB-106 - of the letter only a mirror is asked: a turn goes away when the person turns the screen, and one mirror flag mends either mirror.
  const offered = step.asking.opts.map(option => option.v).filter(value => id !== 'draw.letter' || LETTER_ASKED.includes(value)), number = new RegExp('^\\d+$'), fill = FILLS.includes(id.slice('draw.'.length));
  const key = value => 'ask.' + (fill ? 'draw.colour' : id) + '.' + value;
  const options = offered.filter(value => number.test(value) || value === 'unknown' || translate(key(value)) !== key(value))
    .map(value => ({value, label: value === 'unknown' ? translate('ask.unknown') : number.test(value) ? value : translate(key(value)), colour: fill && COLOUR_TILES.includes(value) ? value : undefined,
      shape: id === 'draw.letter' ? (value === 'ok' ? [0, 0, 0] : ORIENT_SHAPES[value]) : undefined}));
  return {id, text: translate('ask.' + id), preview: {kind: DRAW_PREVIEWS[id]}, withUnknown: true, options: fill ? options.sort((first, second) => tileRank(first.value) - tileRank(second.value)) : options};
}
// @req WEB-88 - the bars as questions: coloured stripes at all, then the colour of the third bar (blue) and of the right bar (white); the two colours say the probe's answer.
const BARS_CHOICES = {seen: ['yes', 'dark', 'garbled'], third: ['blue', 'yellow', 'cyan', 'red', 'other'], right: ['white', 'black', 'other']};
const BARS_ASKED = {third: 2, right: 3}, BARS_ANSWERS = {'blue:white': 'rgbw', 'red:white': 'bgrw', 'yellow:black': 'inverted', 'cyan:black': 'inverted_bgr'};
// What a choice does: {answer} ends the question with the probe's value, {stage} goes on; a pair that fits no row, and something else, read as garbled.
function barsNext(stage, third, value) {
  if (value === 'unknown') return {answer: 'unknown'};
  if (stage === 'seen') return value === 'yes' ? {stage: 'third'} : {answer: value};
  if (stage === 'third') return value === 'other' ? {answer: 'garbled'} : {stage: 'right', third: value};
  return {answer: BARS_ANSWERS[third + ':' + value] || 'garbled'};
}
// The bars question is three cards: a choice that goes on shows the next, one that ends it reaches the probe.
function barsStep(step, value, send, redraw) {
  const next = barsNext(step.stage || 'seen', step.third, value);
  if (next.stage) { Object.assign(step, {stage: next.stage, third: next.third}); redraw(); } else send(next.answer);
}
function barsQuestion(step, translate) {
  const stage = step.stage || 'seen', colour = value => ({value, label: translate('ask.draw.colour.' + value), colour: COLOUR_TILES.includes(value) ? value : undefined});
  const options = BARS_CHOICES[stage].map(value => (stage === 'seen' ? {value, label: translate('ask.draw.bars.seen.' + value)} : colour(value)));
  return {id: 'draw.bars', text: translate('ask.draw.bars.' + stage), preview: {kind: 'bars', asked: BARS_ASKED[stage]}, withUnknown: true,
          options: options.concat({value: 'unknown', label: translate('ask.unknown')})};
}
// What the probe drew, drawn again beside the question; the colours are the ones it writes (display.c), the blink runs at the period it was told.
const BAR_COLOURS = ['red', 'green', 'blue', 'white'], FILL_COLOURS = {'fill-blue': 'blue', 'fill-red': 'red', 'fill-green': 'green', 'fill-white': 'white'};
// @req WEB-106 - the ramps `draw stripes` draws (probe logic.c pl_ramps_pixel): each from black under the 0 to the full colour, its label at the black end.
const RAMPS = [['R', '#ff0000'], ['G', '#00ff00'], ['B', '#0000ff']];
function previewHtml(preview, tx) {
  const frame = (kind, description, inner, extra) => '<div class="fpprev" data-preview="' + kind + '"' + (extra || '') + ' role="img" aria-label="' + description + '">' + inner + '</div>';
  preview = Object.assign({}, preview, {rate: Number(preview.rate) || 0});   // @req SEC-30 - a service's step may name any value
  if (preview.kind === 'steady') return frame('steady', tx('preview.steady.alt'), '<span class="fpsw" data-colour="white"></span>');
  if (preview.kind === 'glow') return frame('glow', tx('preview.glow.alt'), '<span class="fpsw" data-glow="1">' + tx('preview.glow.lit') + '</span><span class="fpsw" data-colour="black">' + tx('preview.glow.dark') + '</span>');
  if (preview.kind === 'blink') {
    const seconds = String(preview.rate / 1000).replace('.', tx('step.ask.decimal'));
    return frame('blink', tx('preview.blink.alt', {seconds}), '<span class="fpsw fpsw-blink" data-colour="white" style="animation-duration:' + preview.rate + 'ms"></span>' +
      '<span class="fpsw fpsw-still" data-colour="white"></span><span class="fpsw fpsw-still" data-colour="black"></span>', ' data-rate="' + preview.rate + '"') +
      '<p class="hint fpprev-note">' + tx('preview.blink.still', {seconds}) + '</p>';
  }
  if (preview.kind === 'bars') {
    const marked = preview.asked !== undefined;
    return frame('bars', tx(marked ? 'preview.bars.' + (preview.asked === 2 ? 'third' : 'right') + '.alt' : 'preview.bars.alt'),
      BAR_COLOURS.map((colour, index) => '<span class="fpsw" data-colour="' + colour + '"' + (index === preview.asked ? ' data-asked="1"' : '') + '></span>').join(''), marked ? ' data-asking="1"' : '');
  }
  if (preview.kind === 'letter') return frame('letter', tx('preview.letter.alt'), '<span class="fpsw" data-colour="black"><b class="fpletter">F</b></span>');
  if (preview.kind === 'corner') return frame('corner', tx('preview.corner.alt'), '<span class="fpsw" data-colour="black"><i class="fpcorner"></i></span>');
  if (FILL_COLOURS[preview.kind]) return frame(preview.kind, tx('preview.' + preview.kind + '.alt'), '<span class="fpsw" data-colour="' + FILL_COLOURS[preview.kind] + '"></span>');
  if (preview.kind === 'stripes') {
    const ramps = RAMPS.map(([label, colour]) => '<span class="fpramp" data-ramp="' + label + '"><b>' + label + '</b><i style="background:linear-gradient(to right,#000,' + colour + ')"></i></span>');
    return frame('stripes', tx('preview.stripes.alt'), '<span class="fpsw" data-colour="black"><span class="fpramp-zero">0</span>' + ramps.join('') + '</span>');
  }
  return '';
}
// @req WEB-52 - the ask steps the page knows by question_key (the service's text never shows); an option's own id says its range (lt2, 2to3, gt8) or its printed size (3.5).
// @req WEB-63 - a size, shape, technology or resolution question is a grid of the page's own labels made from the option ids, with "I don't know" always.
const ASK_IDS = {'step.ask.diagonal': 'ask.diagonal', 'step.ask.shape': 'ask.shape', 'step.ask.tech': 'ask.tech', 'step.ask.resolution': 'ask.resolution', 'step.ask.photo': 'ask.photo', 'step.ask.touch': 'ask.touch'};
const ASK_CHOICES = {shape: ['rect', 'square', 'round'], tech: ['epaper', 'colour', 'mono']};
const PRINTED_SIZE = new RegExp('^\\d{1,2}(?:\\.\\d{1,2})?$'), RESOLUTION = new RegExp('^\\d{2,5}x\\d{2,5}$');
const ASK_ID = new RegExp('^[a-z][a-z0-9._]{0,39}$');
const DIAGONAL_SIZES = ['lt2', '2to3', '3to4', '4to5', '5to6', '6to8', 'gt8'];
// @req WEB-63 - a diagonal is answered by looking at the glass in hand, so every size is offered in centimetres as well as
// the inches a board is sold by. One conversion, from the number in the option's own id, so a band or a printed size added
// later carries both units with no second string to keep in step. Above this many inches an id names no screen at all.
const MILLIMETRES_PER_INCH = 25.4, DIAGONAL_INCHES_MAX = 100;
const centimetresOf = inches => Math.round(inches * MILLIMETRES_PER_INCH) / 10;
const decimalIn = (number, tx) => String(number).replace('.', tx('step.ask.decimal'));
const ASK_PHOTOS = 4, ASK_PHOTO_BYTES = 10 * 1024 * 1024;   // one upload's limits at the service
function sizeRange(option) {
  const parts = new RegExp('^(?:lt(\\d+)|(\\d+)to(\\d+)|gt(\\d+))$').exec(option);
  return !parts ? null : parts[1] ? [0, +parts[1]] : parts[4] ? [+parts[4], Infinity] : [+parts[2], +parts[3]];
}
const sizeOf = (inches, options) => (inches > 0 && inches < 100 && options.find(option => { const range = sizeRange(option); return range && inches >= range[0] && inches < range[1]; })) || null;
// @req WEB-89 - why a photo is asked now: the last lamp or picture answer sent before it, kept because the request that brings the ask has already carried it away.
const PHOTO_CAUSES = ['board', 'lamp', 'picture'], PICTURE_UNPLACED = ['garbled', 'unknown', 'dark'];
function photoCause(records) {
  const last = records.filter(line => line.t === 'lamp' || line.t === 'draw').pop();
  if (!last) return undefined;
  return last.t === 'lamp' && last.answer === 'dark' ? PHOTO_CAUSES[1] : last.t === 'draw' && PICTURE_UNPLACED.includes(last.answer) ? PHOTO_CAUSES[2] : PHOTO_CAUSES[0];
}
// @req WEB-28 - of the board's own records only the probe's are sent, without what it repeats of a typed line; a row with no place is the page's own.
// One the probe has not shown itself for yet waits here: what follows a restart is needed, and is known for the probe's a little later.
const recordWaits = place => !!place && place.own && !place.stretch.probe && !place.stretch.ended;
const recordLeaves = (line, place) => (!place ? line : place.own && place.stretch.probe ? JSON.parse(probeEcho(JSON.stringify(line))) : null);
function takeSent(loop) {
  const place = line => loop.places.get(line), waits = loop.lines.findIndex(line => recordWaits(place(line)));   // what stands behind one that waits, waits too: the order says which line a picture was of
  const taken = loop.lines.splice(0, waits < 0 ? 600 : Math.min(waits, 600));
  const sent = {probe: taken.map(line => recordLeaves(line, place(line))).filter(Boolean), attempts: loop.pending.splice(0)};
  loop.cause = photoCause(sent.probe) || loop.cause;
  return sent;
}
// @req WEB-77 - what the touch bus measured and what its scan could mean: a clue worded as possible, never as an identification; service text outside the safe set is dropped.
const TOUCH_WORD = new RegExp('^[A-Za-z0-9 ._-]{1,24}$'), TOUCH_PRESENCE = ['present', 'absent', 'untestable', 'unmeasured'];
const touchSafe = value => typeof value === 'string' && TOUCH_WORD.test(value);
function touchMeasuredHtml(measured, tx) {
  if (!measured || !TOUCH_PRESENCE.includes(measured.presence)) return '';
  const found = (Array.isArray(measured.found) ? measured.found : []).filter(item => item && touchSafe(item.address) && Array.isArray(item.could_be));
  const rows = found.map(item => [item, item.could_be.filter(touchSafe).join(', ')]).filter(([, names]) => names).map(([item, names]) => {
    const id = touchSafe(item.id) ? item.id : null;
    const how = item.sure === 'id_read' && id ? tx('touch.found.id', {id}) : tx('touch.found.address');
    return '<li>' + tx('touch.found.row', {address: '0x' + item.address, names}) + ' ' + how + (item.shared ? ' ' + tx('touch.found.shared') : '') + '</li>';
  });
  return (measured.presence === 'unmeasured' && rows.length ? '' : '<p class="hint">' + tx('touch.measured.' + measured.presence) + '</p>') +
    (rows.length ? '<p class="hint">' + tx('touch.found.head') + '</p><ul>' + rows.join('') + '</ul>' : '<p class="hint">' + tx(Array.isArray(measured.pair) ? 'touch.found.none' : 'touch.found.unscanned') + '</p>');
}
// Steps the page answers with a card of its own, the owner's word or a refusal to go on.
const OWNER_CARDS = {ask: renderAsk, touch_issue: renderTouchIssue};
const probeBeside = (state, loop) => !loop.probeGone && !!state.hello && state.hello.fwk === 'probe';
// @req WEB-77 - the conflict and the cannot-be-checked cards: the service refuses to go on, so the card says why and offers only what settles it.
function renderTouchIssue(step, {$, environment, tx, call, session, lines, hold, next, draw, answered, probe, measure}) {
  const conflict = step.issue === 'conflict', kind = conflict ? 'conflict' : 'cannot_check', said = step.answered === 'yes' ? 'yes' : 'no', flipped = said === 'yes' ? 'no' : 'yes', measured = step.measured || {};
  const again = probe && Array.isArray(measured.pair) && measured.pair.length === 2 ? '<button class="btn ghost" id="fpIssueAgain">' + tx('touch.issue.again') + '</button>' : '';
  const supports = !!(environment.setup && environment.setup.askSupport);
  const buttons = (conflict ? '<button class="btn ghost" id="fpIssueCorrect">' + tx('touch.issue.' + flipped) + '</button>'
    : '<button class="btn ghost" id="fpIssueNone">' + tx('touch.none') + '</button>') + again + (supports ? '<button class="btn ghost" id="fpIssueReport">' + tx('touch.issue.report') + '</button>' : '');
  hold(false); environment.waiting(true);
  draw('ask', '<div id="fpIssue" data-issue="' + kind + '"><p class="fperror" role="alert"><strong>' + tx(conflict ? 'touch.conflict.' + said : 'touch.cannot.body') + '</strong></p>' +
    touchMeasuredHtml(measured, tx) + '<div class="fpaskgrid" data-options="' + (1 + !!again + supports) + '">' + buttons + '</div></div>', {head: tx(conflict ? 'touch.conflict.head' : 'touch.cannot.head')});
  let over = false;
  const settle = async value => {
    if (over) return;
    over = true; lines.push({t: 'asked', id: 'ask.touch'});
    if (session) await call('POST', '/v1/identify/' + encodeURIComponent(session.id) + '/answers', {answers: {touch: value}, asked: ['touch']}, session.key, true);
    answered('touch', value, tx(value === 'yes' ? 'summary.touch' : 'summary.notouch'), 'touch');
    next();
  };
  if ($('fpIssueCorrect')) $('fpIssueCorrect').onclick = () => settle(flipped);
  if ($('fpIssueNone')) $('fpIssueNone').onclick = () => settle('no');
  if ($('fpIssueAgain')) $('fpIssueAgain').onclick = () => measure(measured.pair);
  if ($('fpIssueReport')) $('fpIssueReport').onclick = () => environment.setup.askSupport(session);
}
// A size band's label, both units from the numbers in the band's own id; null where the id names no screen anyone holds.
function diagonalBandLabel(range, tx) {
  const decimal = number => decimalIn(number, tx);
  const asCentimetres = inches => decimal(centimetresOf(inches));
  if ((range[1] === Infinity ? range[0] : range[1]) >= DIAGONAL_INCHES_MAX) return null;
  if (range[0] === 0) return tx('step.ask.diagonal.under', {in: decimal(range[1]), cm: asCentimetres(range[1])});
  if (range[1] === Infinity) return tx('step.ask.diagonal.over', {in: decimal(range[0]), cm: asCentimetres(range[0])});
  return tx('step.ask.diagonal.between', {from: decimal(range[0]), to: decimal(range[1]), fromCm: asCentimetres(range[0]), toCm: asCentimetres(range[1])});
}
// The label of one option, in the page's words and made from the id alone; null for an id the page has no words for.
function optionLabel(question, option, tx) {
  if (question === 'diagonal') {
    const range = sizeRange(option);
    if (range) return diagonalBandLabel(range, tx);
    return PRINTED_SIZE.test(option) ? tx('step.ask.diagonal.sized', {size: decimalIn(Number(option), tx), cm: decimalIn(centimetresOf(Number(option)), tx)}) : null;
  }
  if (question === 'resolution') return RESOLUTION.test(option) ? option.replace('x', ' \u00d7 ') : null;
  return ASK_CHOICES[question].includes(option) ? tx('step.ask.' + question + '.' + option) : null;
}
// @req WEB-52 - an ask step: the page's own words for its question_key, one primary action, and an `asked` line however it ends.
function renderAsk(step, {$, environment, tx, escapeHtml, call, session, lines, hold, next, answered, draw, cause}) {
  const key = typeof step.question_key === 'string' ? step.question_key : '', known = ASK_IDS[key];
  const id = known || (typeof step.id === 'string' && ASK_ID.test(step.id) ? step.id : null);
  let over = false;
  const done = () => { if (over) return; over = true; if (id) lines.push({t: 'asked', id}); next(); };
  const card = (html, slots) => { hold(false); environment.waiting(true); draw('ask', '<div id="fpAsk" data-ask="' + (known || 'unknown') + '">' + html + '</div>', slots); $('fpAskSkip').onclick = done; };
  const skip = (label, primary) => '<button class="' + (primary ? 'btn' : 'btn ghost') + '" id="fpAskSkip">' + tx(label) + '</button>';
  const sending = () => { environment.waiting(false); draw('probing', '<p class="fpwait">' + tx('loop.asking') + '</p>'); };
  const grid = (buttons, count) => '<div class="fpaskgrid" data-options="' + count + '">' + buttons + '</div>';
  const reply = async (question, value, label) => {
    sending();
    if (session) await call('POST', '/v1/identify/' + encodeURIComponent(session.id) + '/answers', {answers: {[question]: value}, asked: [question]}, session.key, true);
    answered(question, value, label, question);
    done();
  };
  if (known === 'ask.touch') askTouch();
  else if (known === 'ask.diagonal') askChoice('diagonal', true);
  else if (known === 'ask.shape' || known === 'ask.tech' || known === 'ask.resolution') askChoice(known.slice(4), false);
  else if (known === 'ask.photo') askPhoto();
  else card('<p>' + tx('step.ask.unknown') + '</p>', {primary: skip('step.ask.skip', true)});
  // @req WEB-61 - the owner's word on touch: yes tests it, no ends it, "I don't know" leaves the setup unverified.
  function askTouch() {
    const answer = value => reply('touch', value, tx(value === 'yes' ? 'summary.touch' : 'summary.notouch'));
    card('<p><strong>' + tx('step.ask.touch') + '</strong></p><p class="hint">' + tx('step.ask.touch.hint') + '</p>' + touchMeasuredHtml(step.measured, tx) +
      grid('<button class="btn ghost" id="fpAskYes">' + tx('step.ask.touch.yes') + '</button><button class="btn ghost" id="fpAskNo">' + tx('step.ask.touch.no') + '</button>', 2),
      {link: skip('step.ask.touch.unknown')});
    $('fpAskYes').onclick = () => answer('yes');
    $('fpAskNo').onclick = () => answer('no');
  }
  function labelOf(question, option) { return optionLabel(question, option, tx); }
  // One card shape for every question: the question, its hint, a grid of the options, the size field if asked, a message slot, then I don't know; nothing is removed once shown.
  function askChoice(question, sized) {
    const given = Array.isArray(step.options) ? step.options.filter(option => typeof option === 'string') : [], options = given.length || question !== 'diagonal' ? given : DIAGONAL_SIZES;
    const shown = options.filter(option => labelOf(question, option) !== null);
    const answer = value => reply(question, value, labelOf(question, value) || value);
    card('<p><strong>' + tx('step.ask.' + question) + '</strong></p><p class="hint">' + tx('step.ask.' + question + '.hint') + '</p>' +
      grid(shown.map((option, index) => '<button class="btn ghost" id="fpAskSize' + index + '">' + escapeHtml(labelOf(question, option)) + '</button>').join(''), shown.length) +
      (sized ? '<p><label>' + tx('step.ask.diagonal.type') + ' <input id="fpAskInches" type="text" inputmode="decimal" maxlength="5" size="4"></label> <button class="btn" id="fpAskUse">' + tx('step.ask.diagonal.use') + '</button></p>' : '') +
      '<p class="hint fpaskmsg" id="fpAskBad" style="visibility:hidden">' + tx('step.ask.diagonal.bad') + '</p>', {link: skip('step.ask.dontknow')});
    shown.forEach((option, index) => { $('fpAskSize' + index).onclick = () => answer(option); });
    if (!sized) return;
    $('fpAskUse').onclick = () => {
      const typed = Number(String($('fpAskInches').value).replace(',', '.')), size = options.some(sizeRange) ? sizeOf(typed, options) : PRINTED_SIZE.test(String(typed)) && typed > 0 ? String(typed) : null;
      if (size) answer(size); else $('fpAskBad').style.visibility = 'visible';
    };
  }
  // @req WEB-67 - Upload here (the file box) and Via phone (a QR code and its photos); Continue counts the photos that arrived, Skip sends nothing.
  async function askPhoto() {
    const consent = await call('GET', '/v1/setups/consent', null, null, true), photos = [], ready = !!(consent && consent.version && session);
    card('<p><strong>' + tx('step.ask.photo.' + cause) + '</strong></p><p class="hint">' + tx('step.ask.photo.hint') + '</p>' +
      '<p><strong>' + tx('step.ask.photo.here') + '</strong></p>' +
      '<p><input id="fpAskFile" type="file" accept="image/*" multiple aria-label="' + tx('step.ask.photo.add') + '"></p><p id="fpAskPreview"></p>' +
      (ready ? '<label class="fpok"><input type="checkbox" id="fpAskConsent" style="width:auto"> ' + escapeHtml(consent.text) + '</label>' : '') +
      (session ? '<p><button class="mini" id="fpAskPhoneOpen">' + tx('step.ask.photo.phone') + '</button></p><div id="fpAskPhone"></div>' : '') +
      '<p class="hint" id="fpAskMessage"' + (ready ? ' hidden' : '') + '>' + tx(ready ? 'step.ask.photo.failed' : 'step.ask.photo.offline') + '</p>',
      {primary: '<button class="btn" id="fpAskSend" disabled>' + tx('step.ask.photo.continue') + '</button>', secondary: skip('step.ask.skip')});
    const phone = session ? phoneChannel({$, environment, tx, escapeHtml, call, session, changed: sendable}) : null;
    const finish = () => { if (phone) phone.stop(); done(); };
    $('fpAskSkip').onclick = finish;
    if (phone) $('fpAskPhoneOpen').onclick = () => { $('fpAskPhoneOpen').hidden = true; phone.start(); };
    function refresh() {
      $('fpAskPreview').innerHTML = photos.map((photo, index) => '<span class="fpaskphoto">' +
        (photo.thumb ? '<img alt="' + tx('step.ask.photo.alt.local', {n: index + 1}) + '" width="64" height="64" src="' + escapeHtml(photo.thumb) + '"> ' : '') + escapeHtml(photo.file.name || '') +
        ' <button class="mini" id="fpAskDrop' + index + '" aria-label="' + tx('step.ask.photo.drop.label', {name: photo.file.name || ''}) + '">' + tx('step.ask.photo.remove') + '</button> </span>').join(' ');
      photos.forEach((photo, index) => { $('fpAskDrop' + index).onclick = () => { photos.splice(index, 1); refresh(); }; });
      sendable();
    }
    function sendable() {
      $('fpAskSend').disabled = photos.length ? !ready || !$('fpAskConsent').checked : !(phone && phone.photoCount());
    }
    $('fpAskFile').onchange = async () => {
      const chosen = Array.from($('fpAskFile').files || []).filter(file => file.type.startsWith('image/') && file.size <= ASK_PHOTO_BYTES);
      $('fpAskFile').value = '';
      for (const file of chosen.slice(0, ASK_PHOTOS - photos.length)) photos.push({file, thumb: environment.thumb ? await environment.thumb(file) : null});
      refresh();
    };
    if (ready) $('fpAskConsent').onchange = refresh;
    $('fpAskSend').onclick = async () => {
      if (!photos.length) { finish(); return; }
      const form = new environment.FormData();
      form.append('consent', consent.version);
      for (const photo of photos) form.append('photo', photo.file, photo.file.name || 'photo');
      $('fpAskSend').disabled = true;
      const sent = await call('POST', '/v1/setups/' + encodeURIComponent(session.id) + '/evidence', form, session.key, true);
      if (sent && !sent.rejected) { finish(); return; }
      refresh();
      $('fpAskMessage').hidden = false;
    };
  }
}
// @req WEB-67 - the phone path of the photo card: a fresh single-use link as a QR code, the session's photos polled every 3 s while the card is open and the tab visible, thumbnails fetched with the key.
const PHONE_POLL_MS = 3000, PHONE_RENEW_EARLY_MS = 30000, PHOTO_HASH = new RegExp('^[0-9a-f]{64}$');
function phoneChannel({$, environment, tx, escapeHtml, call, session, changed}) {
  const at = '/v1/setups/' + encodeURIComponent(session.id), host = $('fpAskPhone');
  const phone = {open: false, link: undefined, spent: false, said: '', photos: [], polled: false, thumbs: new Map(), poll: null, renew: null, shown: ''};
  const phoneCount = () => phone.photos.filter(photo => photo.via === 'phone').length;
  const failed = () => { phone.said = 'step.ask.photo.phone.refused'; paint(); };
  function qrOf(url) {
    try { return environment.qr(url, tx('step.ask.photo.phone.qr')); } catch (tooLong) { return ''; }   // the link as text stands in
  }
  function photoHtml(photo, index) {
    const number = index + 1, url = phone.thumbs.get(photo.sha256), alt = tx('step.ask.photo.alt', {n: number});
    return '<p class="fpaskphoto">' + (url ? '<img alt="' + alt + '" width="64" height="64" src="' + escapeHtml(url) + '"> ' : alt + ' ') +
      '<button class="mini" id="fpAskRemove' + index + '" aria-label="' + tx('step.ask.photo.remove.label', {n: number}) + '">' + tx('step.ask.photo.remove') + '</button></p>';
  }
  function html() {
    const live = phone.link && !phone.spent;
    return (live ? '<p class="hint">' + tx('step.ask.photo.phone.scan') + '</p>' + qrOf(phone.link) + '<p class="hint"><code>' + escapeHtml(phone.link) + '</code></p>'
        : phone.link === undefined ? '' : '<p><button class="mini" id="fpAskMore">' + tx(phone.link ? 'step.ask.photo.phone.more' : 'step.ask.photo.phone.again') + '</button></p>') +
      phone.photos.map(photoHtml).join('') +
      (phone.said ? '<p class="hint" role="status">' + tx(phone.said) + '</p>' : '');
  }
  function paint() {
    if (!phone.open) return;
    const markup = html();
    if (markup === phone.shown) return;
    phone.shown = markup;
    host.innerHTML = markup;
    if ($('fpAskMore')) $('fpAskMore').onclick = mint;
    phone.photos.forEach((photo, index) => { $('fpAskRemove' + index).onclick = () => removePhoto(photo); });
    changed();
  }
  async function mint() {
    environment.clearTimeout(phone.renew);
    const reply = await call('POST', at + '/upload', null, session.key, true);
    if (!phone.open) return;
    const upload = reply && !reply.rejected && reply.upload && typeof reply.upload.url === 'string' ? reply.upload : null;
    Object.assign(phone, {link: upload && upload.url, spent: false, said: upload ? '' : 'step.ask.photo.phone.failed'});
    const wait = upload ? Date.parse(upload.expires) - Date.now() - PHONE_RENEW_EARLY_MS : NaN;
    if (wait > 0) phone.renew = environment.setTimeout(mint, wait);
    paint();
  }
  async function thumbOf(sha256) {
    if (phone.thumbs.has(sha256)) return;
    phone.thumbs.set(sha256, null);   // one try per photo: the alt text stands in
    try {
      const blob = await environment.within(environment.fetch(environment.api + at + '/photos/' + sha256, {credentials: 'omit', mode: 'cors', headers: {authorization: 'Bearer ' + session.key}})
        .then(response => (response.ok ? response.blob() : null)), 'service');
      const url = blob ? environment.objectUrl(blob) : null;
      if (url && phone.open) phone.thumbs.set(sha256, url); else if (url) environment.revokeUrl(url);
    } catch (offline) { /* none */ }
  }
  async function refresh() {
    const reply = await call('GET', at, null, session.key, true);
    if (!phone.open || !reply || reply.rejected || !Array.isArray(reply.photos)) return;
    const before = phoneCount();
    phone.photos = reply.photos.filter(photo => photo && PHOTO_HASH.test(photo.sha256))
      .map(photo => ({sha256: photo.sha256, via: photo.via === 'phone' ? 'phone' : 'page'}));
    if (phone.polled && phoneCount() > before) { phone.spent = true; environment.clearTimeout(phone.renew); }   // the token died with its upload
    phone.polled = true;
    for (const photo of phone.photos) await thumbOf(photo.sha256);
    paint();
  }
  async function tick() {
    if (!phone.open || $('fpAskPhone') !== host) { stop(); return; }
    if (!environment.hidden()) await refresh();
    if (phone.open) phone.poll = environment.setTimeout(tick, PHONE_POLL_MS);
  }
  async function removePhoto(photo) {
    const reply = await call('DELETE', at + '/photos/' + photo.sha256, null, session.key, true);
    if (!phone.open) return;
    if (!reply || (reply.rejected && reply.rejected !== 404)) { failed(); return; }
    phone.photos = phone.photos.filter(other => other !== photo);
    if (phone.thumbs.get(photo.sha256)) environment.revokeUrl(phone.thumbs.get(photo.sha256));
    phone.thumbs.delete(photo.sha256);
    phone.said = '';
    paint();
  }
  function stop() {
    phone.open = false;
    environment.clearTimeout(phone.poll);
    environment.clearTimeout(phone.renew);
    for (const url of phone.thumbs.values()) if (url) environment.revokeUrl(url);
    phone.thumbs.clear();
  }
  function start() {
    if (phone.open) return;
    phone.open = true;
    tick();
    mint();
  }
  return {start, stop, photoCount: () => phone.photos.length};
}
// @req WEB-69 - the summary strip: the board in question (tested, once its test passed), then the owner's answers in the page's words.
function summaryHtml(board, tested, said, escapeHtml, tx) {
  return [board ? escapeHtml(board) + (tested ? ' · ' + tx('summary.tested') : '') : '', said.map(escapeHtml).join(' · ')].filter(Boolean).join('<br>');
}
// How the screen was confirmed without a scan (§5.4): `proof` "digits" with the digits typed, or "skipped". The
// builder carries them once lumilang-tools#77 lands; until then exactly these two checked fields are added here.
function proofFields(given, outcome) {
  const proof = (given && given.proof) || (outcome && outcome.proof), digits = (given && given.digits) || (outcome && outcome.digits);
  if (proof === 'skipped') return {proof: 'skipped'};
  return proof === 'digits' && typeof digits === 'string' && digits.length === 2 && [...digits].every(digit => digit >= '0' && digit <= '9') ? {proof: 'digits', digits} : {};
}
// @req SRV-97 A firmware that said hello with a build hash declares a board; the service lets a host or QEMU marker outrank it.
const declaredBody = (body, hello) => Object.assign(body, hello && hello.hashed ? {record_origin: 'board'} : {});
const evidenceOf = (body, unshared) => Object.assign({fingerprint: body.record, record_origin: body.record_origin}, unshared ? {share: false} : {});
// The device's fwk and build, only in their typed shapes, read when the gate opens: a hello after the report still counts.
function deviceExtras(raw, hello) {
  const record = raw || {}, said = hello || {}, out = {}, fwk = said.fwk || record.fwk, build = String(said.build || record.build || '');
  if (fwk === 'probe' || fwk === 'panel') out.fwk = fwk;
  if (HEX16.test(build)) out.build = build;
  return out;
}
// No board the service can offer or test: said as that, with the import behind Details.
function notFoundHtml(form, tx, unshared) {
  return '<div id="fpNotFound"><p>' + tx(unshared ? 'loop.notfound.unshared' : 'loop.notfound') + '</p><details id="fpImport"><summary>' + tx('cards.details') + '</summary><p>' + tx('not.import') + '</p>' + form + '</details></div>';
}
// @req WEB-100 - the touch card's body: the four squares as a small screen, how many are done and where the green one is, then only the hints that apply.
const TOUCH_MARKS = ['top-left', 'top-right', 'bottom-left', 'bottom-right'], TOUCH_STALL_MS = 10000;
// The probe notes each square as it draws it, so the one before was reached; no new square for TOUCH_STALL_MS adds the hint to press firmly and tap the board.
const tapPercent = (at, span) => (Number.isFinite(at) && Number.isFinite(span) && span > 0 ? Math.round(Math.min(Math.max(at / span, 0), 1) * 100) : 50);
function makeTouchWatch(env, current, redraw) {
  let timer = null;
  const arm = step => {
    env.clearTimeout(timer);
    step.stalled = false;
    timer = env.setTimeout(() => { if (current() === step) { step.stalled = true; redraw(); } }, TOUCH_STALL_MS);
  };
  return {clear: () => env.clearTimeout(timer), arm: (step, command) => { if (command.startsWith('touch ')) arm(step); },
    note: (step, line) => {
      if (step.kind !== 'touch') return;
      if (line.t === 'tap') {   // @req HW-107: a tap off the square is drawn where it landed; the count moves only when the probe draws the next square
        step.miss = line.hit === false ? {x: tapPercent(line.x, line.w), y: tapPercent(line.y, line.h)} : null;
        arm(step);
        if (current() === step) redraw();
        return;
      }
      const mark = line.t === 'note' && TOUCH_MARKS.find(id => String(line.msg).includes('(' + id + ')'));
      if (!mark) return;
      if (!step.marks.includes(mark)) step.marks.push(mark);
      step.miss = null;
      arm(step);
      if (current() === step) redraw();
    }};
}
const RESISTIVE_TOUCH = new RegExp('^touch\\s+spi\\b|\\b(?:XPT2046|STMPE610|ADS7846|TSC2046|TSC2007|NS2009|AR1021)\\b', 'i');
function touchCardHtml(step, tx) {
  const done = Math.max(0, step.marks.length - 1), now = step.marks[step.marks.length - 1];
  const squares = TOUCH_MARKS.map((id, index) => '<i data-state="' + (index < done ? 'done' : id === now ? 'now' : 'todo') + '">' + (index < done ? '\u2713' : '') + '</i>').join('');
  const resistive = step.commands.some(command => command.startsWith('touch ') && RESISTIVE_TOUCH.test(command));
  const dot = step.miss ? '<b class="fpdot" id="fpTouchDot" style="left:' + step.miss.x + '%;top:' + step.miss.y + '%"></b>' : '';
  return '<div id="fpLoop"><div class="fptouch"><span class="fpmap" id="fpTouchMap" role="img" aria-label="' + tx('touch.map', {done}) + '">' + squares + dot + '</span>' +
    '<p class="fptouchcount" id="fpTouchCount" aria-live="polite"><strong>' + tx('touch.count', {done}) + '</strong><span>' + (now ? tx('touch.at', {corner: tx('corner.' + now)}) : tx('touch.coming')) + '</span></p></div>' +
    (step.miss ? '<p class="fptouchmiss" id="fpTouchMiss" role="alert">' + tx('touch.miss') + '</p>' : '') +
    (resistive ? '<p class="hint" id="fpTouchResistive">' + tx('touch.resistive') + '</p>' : '') +
    (step.stalled ? '<p class="hint" id="fpTouchStalled">' + tx('touch.stalled') + '</p>' : '') + '</div>';
}
// A probe step's card: the question's own (look with a preview) while the probe asks, the touch test's, else probing with Not this beside a candidate.
function stepView(step, parts, board, tx, button) {
  const beside = board ? ' data-board="' + board + '"' : '';
  if (parts) return [parts.preview ? 'look' : 'ask', '<div id="fpLoop"' + beside + '>' + parts.body + '</div>', parts.slots];
  if (step.kind === 'touch' && step.after) {
    const refresh = !!step.drawn;
    step.drawn = true;
    return ['touch', touchCardHtml(step, tx), {head: tx('touch.head'), refresh}];
  }
  return ['probing', '<div id="fpLoop"' + beside + '><p class="fpwait">' + tx('loop.step.' + step.kind) + '</p>' + (step.slow ? '<p class="hint" id="fpSlow">' + tx('loop.slow') + '</p>' : '') + (board ? '<p class="hint">' + tx('loop.measuring') + '</p>' : '') + '</div>',
    board ? {secondary: button('fpNo', 'loop.no', 'btn ghost')} : {}];
}
function stepOf(reply) { return reply.step || {kind: 'unconfirmed', why: ''}; }
// The probe's question: its sentence, the preview of what was drawn, one button per answer in a fixed grid (or a text field), I don't know in the link slot.
function questionParts(question, unsure, tx, escapeHtml, tagLength) {
  const swatches = question.options.some(option => option.colour) ? ' data-swatches=""' : '';   // colours are compared side by side; words are not
  const choices = question.options.length
    ? '<div class="fpaskgrid" data-options="' + question.options.length + '"' + swatches + '>' + question.options.map((option, index) =>
      '<button class="btn ghost" id="fpAnswer' + index + '" data-value="' + escapeHtml(option.value) + '"' + (option.colour ? ' data-colour="' + escapeHtml(option.colour) + '"' : '') + '>' + (option.shape ? orientGlyph(option.shape) : '') + escapeHtml(option.label) + '</button>').join('') + '</div>'
    : '<p><input id="fpAnswerText" type="text" maxlength="' + (QUESTION_LINE_MAX - tagLength) + '" placeholder="' + tx('loop.answer.placeholder') +
      '"> <button class="btn" id="fpAnswerSend">' + tx('loop.answer.send') + '</button></p>';
  return {body: '<p><strong>' + escapeHtml(question.text) + '</strong></p>' + (question.preview ? previewHtml(question.preview, tx) : '') + choices +
    (question.details ? '<details id="fpAnswerDetails"><summary>' + tx('cards.details') + '</summary><p>' + escapeHtml(question.details) + '</p></details>' : '') +
    (unsure ? '<p class="hint">' + tx('loop.dontknow.wait') + '</p>' : ''),
  preview: !!question.preview, slots: question.withUnknown ? {} : {link: '<button class="btn ghost" id="fpUnsure">' + tx('loop.dontknow') + '</button>'}};
}

// The service says no library board is near: never an install or the list. A finding (SRV-72) is said in the page's own sentences,
// its fields filled in; the primary slot stays empty for the support request (WEB-70).
const FINDING_POLL_MS = 5000, FINDING_POLLS = 36, FINDING_WAITS = 2, FINDING_BLOCKED = ['epaper', 'no-driver', 'not-in-catalogue'];
function httpsHost(url) {
  const found = new RegExp('^https:[/]{2}([^/?#\\s]+)').exec(String(url || ''));
  return found ? found[1] : null;
}
function findingOf(reply) { return reply.finding && FINDING_BLOCKED.includes(reply.finding.blocked) ? reply.finding : null; }
function notRecognisedHtml(reply, tx, escapeHtml, unshared) {
  const finding = findingOf(reply), host = finding && httpsHost(finding.url);
  const looks = !finding ? '' : finding.name ? tx('notrec.looks', {name: (finding.maker && !finding.name.includes(finding.maker.split(' ')[0]) ? finding.maker + ' ' : '') + finding.name})
    : finding.maker ? tx('notrec.looks.maker', {maker: finding.maker}) : tx('notrec.looks.unnamed');
  const body = finding
    ? '<p id="fpFinding">' + looks + (host ? ' · <a id="fpFindingSource" href="' + escapeHtml(finding.url) + '" target="_blank" rel="noopener">' + escapeHtml(host) + '</a>' : '') + '</p>' +
      '<p class="hint">' + tx('notrec.blocked.' + finding.blocked + (unshared ? '.unshared' : '')) + '</p>'
    : '<p class="hint">' + tx('notrec.why') + '</p>' + (reply.ai === 'pending' ? '<p class="fpwait" id="fpLooking">' + tx('notrec.looking') + '</p>' : '');
  return '<div id="fpNotRecognised">' + body + '<details id="fpTellMore"><summary>' + tx('notrec.tell') + '</summary><p class="hint" id="fpHave"></p>' +
    '<p><input id="fpTell" maxlength="500" autocomplete="off" placeholder="' + tx('notrec.tell.ph') + '"> <button class="mini" id="fpTellSend">' + tx('notrec.tell.send') + '</button></p>' +
    '<p class="hint" id="fpTellSaid" role="status"></p></details></div>';
}
// @req WEB-34 - the not-recognised end gives back what the session holds: the finding, what happens next, one optional field, Get help.
async function showNotRecognised(reply, card) {
  const {$, environment, translate, session} = card, at = '/v1/setups/' + encodeURIComponent(session.id), helps = !!(environment.setup && environment.setup.showHelp);
  const asks = !!(environment.setup && environment.setup.askSupport);
  card.show(notRecognisedHtml(reply, card.tx, card.escapeHtml, environment.shareOff()), {head: card.tx(findingOf(reply) ? 'notrec.found' : 'notrec.head'),
    primary: asks ? '<button class="btn" id="fpAskSupport">' + card.tx('notrec.support') + '</button>' : '',
    secondary: helps ? '<button class="btn ghost" id="fpAskHelp">' + card.tx('notrec.help') + '</button>' : ''});
  // @req WEB-70 - the support request fills the primary slot, for this probed session.
  if (asks) $('fpAskSupport').onclick = () => environment.setup.askSupport(session);
  const held = await readSession(card, at);
  if (!$('fpNotRecognised')) return;
  const photos = (held.photos || []).filter(photo => photo && photo.confirmed === true && PHOTO_HASH.test(photo.sha256)).map(photo => ({sha256: photo.sha256}));
  $('fpHave').textContent = translate(photos.length ? 'notrec.have.photo' : 'notrec.have', {n: photos.length});
  $('fpTellSend').onclick = async () => {
    const text = $('fpTell').value.trim();
    if (!text) return;
    const answer = await card.call('POST', at + '/evidence', httpsHost(text) || text.startsWith('http:') ? {url: text} : {listing: text}, session.key, true);
    $('fpTellSaid').textContent = translate(answer && !answer.rejected ? 'notrec.tell.added' : 'notrec.tell.failed');
  };
  if (helps) $('fpAskHelp').onclick = () => {
    environment.setup.showHelp({id: session.id, key: session.key, photos});
    if ($('ssHelp') && $('ssHelp').scrollIntoView) $('ssHelp').scrollIntoView();
  };
  if (reply.ai === 'pending' && !reply.finding) awaitFinding(card, at, held);
}
async function readSession(card, at) {
  const read = await card.call('GET', at, null, card.session.key, true);
  return read && !read.rejected ? read : {};
}
// The AI call ends after the answer that started it (DEV a3623d24): read the session, never a counted write, until none runs; then ask once more.
async function awaitFinding(card, at, held) {
  const {$, loop} = card;
  loop.findingWaits = (loop.findingWaits || 0) + 1;
  if (loop.findingWaits > FINDING_WAITS) { $('fpLooking').hidden = true; return; }
  for (let read = held, polls = 0; polls <= FINDING_POLLS; polls++) {
    if (!(read.ai || []).some(row => row && row.status === 'running')) { card.askAgain(); return; }
    await new Promise(resolve => card.environment.setTimeout(resolve, FINDING_POLL_MS));
    if (!$('fpNotRecognised') || !card.identifying()) return;
    read = await readSession(card, at);
  }
  $('fpLooking').hidden = true;
}
// The WEB-32 form, opened from its link; a closed one is not shown at all.
function openDescribe($) {
  const details = $('ssDetails');
  details.open = true;
  if (details.ontoggle) details.ontoggle();
  if (details.scrollIntoView) details.scrollIntoView();
}
// The probe's open question: in the service's words when it gave its own for that id, else in the probe's; null when none is open.
function stepQuestion(step, translate) {
  const asked = step.asking;
  if (!asked) return null;
  if (ownsQuestion(step, asked)) return ownQuestion(step, translate);
  return {text: asked.q, options: asked.opts.map(option => ({value: option.v, label: option.l}))};
}
// @req WEB-83 - a candidate the probe cannot draw on says it was not tested, not that it failed.
function notPassedWhy(probeStep, drawn, step) {
  if (probeStep) return 'loop.needs.probe';
  if (!drawn) return 'loop.notdrawn';
  return step.kind === 'untested' ? 'loop.unfinished' : 'loop.notpassed';
}
// The install button only for a passed probe; else the reason, with the probe again when the step needs it, and Not this one.
// @req WEB-39 - with the panel already beside the probe the press writes only the settings, and the line before it says so.
function offerParts(passed, probeStep, step, tx, panelBeside, candidate) {
  const drawn = !candidate || candidate.probe_draws !== false;   // a bus the probe cannot draw on fails every run alike
  const again = probeStep || (drawn && step.kind === 'untested');   // a test nobody finished is offered once more, never a dead end
  const beside = !!panelBeside && panelBeside(), no = '<button class="btn' + (passed || again ? ' ghost' : '') + '" id="fpNo">' + tx('loop.no') + '</button>';
  const hint = passed ? [step.note === 'epaper_untested' ? tx('loop.epaper') : '', beside ? tx('loop.apply.note') : ''].filter(Boolean).join(' ') : tx(notPassedWhy(probeStep, drawn, step));
  return {body: hint ? '<p class="hint"' + (passed ? '' : ' id="fpNotPassed"') + '>' + hint + '</p>' : '',
    slots: passed ? {primary: '<button class="btn" id="fpUse">' + tx(beside ? 'loop.apply' : 'loop.install') + '</button>', secondary: no}
      : again ? {primary: '<button class="btn" id="fpRun">' + tx('not.run') + '</button>', secondary: no} : {primary: no}};
}
// The service unknown, unreachable, or refused by the browser; once checked, a way to check again.
function serviceDownHtml(api, state, tx) {
  const key = !api ? 'choice.local' : !state.healthChecked ? 'choice.checking' : state.healthRefused ? 'choice.refused' : 'choice.down';
  return '<p class="hint">' + tx(key) + '</p>' + (api && state.healthChecked ? '<p><button class="mini" id="fpHealthAgain">' + tx('choice.again') + '</button></p>' : '');
}


function boardName(id, boards, library) {
  const board = boards.find(x => x.id === id), entry = library && library.catalogue[id];
  if (board) return board.name;
  if (!entry || !entry.name) return id;
  return (entry.vendor && !entry.name.startsWith(entry.vendor) ? entry.vendor + ' ' : '') + entry.name;
}

// Under an imported configuration: its install button only once the probe passed, else why not (DEC-130).
function importUseHtml(record, probeWhole, tx) {
  if (!record) return '';
  if (!probeWhole) return '<p class="hint" id="fpImpWait">' + tx('imp.needs.probe') + '</p>';
  return '<p><button class="btn" id="fpImpUse">' + tx('imp.use') + '</button></p>';
}
// The import form: a format list and a box to paste into.
function importFormHtml(importer, tx, esc) {
  const formats = importer && importer.FORMATS ? (Array.isArray(importer.FORMATS) ? importer.FORMATS : Object.keys(importer.FORMATS)) : [];
  const options = formats.map(f => '<option value="' + esc(f) + '">' + esc(f) + '</option>').join('');
  return '<p><select id="fpFmt"><option value="">' + tx('imp.detect') + '</option>' + options + '</select></p>' +
    '<textarea id="fpImpText" rows="5" spellcheck="false" placeholder="' + tx('imp.paste') + '"></textarea>' +
    '<p><button class="mini" id="fpImpGo">' + tx('imp.go') + '</button></p><div id="fpImpOut"></div>';
}

// The one comparison: a probe's hello `build` (16 hex of its app ELF sha256) against the builds of the probe images this page flashes.
const runsCurrentProbe = (answer, current) => !!answer && new RegExp('^[0-9a-f]{16}$').test(String(answer.build)) && current.includes(answer.build);

const probeVersion = (answer, say) => (answer && typeof answer.fw === 'string' && answer.fw.trim().slice(0, 40)) || say('probe.card.unknown');

// @req WEB-35 - the card a restart shows when a probe answers hello: the current one offers Continue first, an older or unreadable one the flash.
function probeCardHtml(answer, currentBuilds, say, tx) {
  const current = runsCurrentProbe(answer, currentBuilds), version = probeVersion(answer, say), primary = current ? 'probeContinue' : 'probeFlash';
  const style = id => (id === primary ? 'btn' : 'btn ghost');
  const keep = '<button class="' + style('probeContinue') + '" id="probeContinue">' + tx('probe.card.continue') + '</button>';
  const flash = '<button class="' + style('probeFlash') + '" id="probeFlash">' + tx(current ? 'probe.card.again' : 'probe.card.current') + '</button>';
  return {primary, html: current
    ? '<strong>' + tx('probe.card.is.current') + '</strong><p class="hint">' + tx('probe.card.has', {version}) + '</p><p>' + keep + ' ' + flash + '</p>'
    : '<strong>' + tx('probe.card.is.older', {version}) + '</strong><p>' + flash + ' ' + keep + '</p>'};
}

// --- the first flash (WEB-39): the measured flash picks the build; the smaller size wins when the two sources disagree ---
const EFUSE_FLASH_MB = {'ESP32-C3': {1: 4, 2: 2, 3: 1, 4: 8}, 'ESP32-S3': {1: 8, 2: 4}};   // esptool-js getChipFeatures

// MB from the ID's capacity byte (2^n bytes; 0x3n and 0x2n are vendor variants esptool knows), or null.
function jedecFlashMb(flashId) {
  const code = (flashId >> 16) & 0xff;
  const power = code >= 0x12 && code <= 0x1c ? code - 0x14 : code >= 0x32 && code <= 0x38 ? code - 0x34
    : code >= 0x20 && code <= 0x22 ? code - 0x1a : null;
  return power === null ? null : Math.pow(2, power);
}

function measuredFlash(chip, flashId, efuseCode) {
  const jedec = jedecFlashMb(flashId), efuse = (EFUSE_FLASH_MB[chip] || {})[efuseCode] || null;
  return {mb: jedec && efuse ? Math.min(jedec, efuse) : jedec || efuse, jedec, efuse, disagree: !!(jedec && efuse && jedec !== efuse)};
}

// The published directory a build's panel parts live in, which names its image class (panel-esp32s3-4mb-quad).
const panelDirectory = build => ((build.parts || []).map(part => part.path.split('/')).find(path => path[1] && path[1].startsWith('panel-')) || [])[1] || null;
function firstFlashBuild(builds, chip, mb, directory, revision) {
  // @req HW-274 - an experimental image only for the board whose pick named its directory, never by chip and flash alone
  return (builds || []).filter(build => build.chipFamily === chip && build.flash <= mb && (directory ? panelDirectory(build) === directory : !build.experimental) && revisionFits(build, revision))
    .sort((smaller, larger) => larger.flash - smaller.flash)[0] || null;
}

// The S3's eFuse names the PSRAM in its package (esptool getPsramCap): 8 MB is octal, 2 MB quad; 0 says nothing.
const EFUSE_PSRAM_MODE = {'ESP32-S3': {1: 'oct', 2: 'quad'}};
async function measuredPsram(loader, chip) {
  return EFUSE_PSRAM_MODE[chip] && loader.chip.getPsramCap ? EFUSE_PSRAM_MODE[chip][await loader.chip.getPsramCap(loader)] || null : null;
}

// @req HW-208 - the silicon revision (major x 100 + minor, esptool getChipRevision), null when unread. A build naming `revisions` boots
// only those (the P4's rev 3 image, not rev 1's); with none read, the build for the lowest revision, as before revisions were read.
async function measuredRevision(loader, log) {
  let revision = null;
  try { revision = loader.chip.getChipRevision ? await loader.chip.getChipRevision(loader) : null; } catch (unread) { /* an older ROM: unknown */ }
  if (revision !== null) log('step revision · ' + revision);
  return revision;
}
const revisionFits = (build, revision) => !build.revisions
  || (revision === null || revision === undefined ? build.revisions[0] === 0 : build.revisions[0] <= revision && revision <= build.revisions[1]);

// The library reports only bytes sent: none sent reads as erasing, all sent as verifying; the speed window is what makes a stall show.
// @req WEB-81
const SPEED_WINDOW_MS = 5000, STEADY_MS = 3000, STALL_MS = 1500, MIN_SPEED = 1024;
function writeProgress(sizes, say, now) {
  const total = sizes.reduce((sum, size) => sum + size, 0), startedAt = now(), megabyte = 1048576;
  const decimal = value => value.toFixed(1).replace('.', say('flash.decimal'));
  const amount = (bytes, inMegabytes) => inMegabytes ? decimal(bytes / megabyte) : String(Math.round(bytes / 1024));
  let samples = [], part = 0, partFraction = 0, sentAllAt = null;
  function event(index, written, partTotal) {
    part = index; partFraction = partTotal ? Math.min(1, written / partTotal) : 1;
    const bytes = sizes.slice(0, index).reduce((sum, size) => sum + size, 0) + partFraction * sizes[index];
    samples.push({at: now(), bytes});
    if (bytes >= total && sentAllAt === null) sentAllAt = now();
  }
  function view() {
    const at = now(), seconds = since => Math.round((at - since) / 1000);
    while (samples.length > 1 && samples[1].at <= at - SPEED_WINDOW_MS) samples.shift();
    const last = samples[samples.length - 1];
    if (!last || last.bytes === 0) return {percent: 0, text: say('flash.erasing', {seconds: seconds(startedAt)})};
    if (sentAllAt !== null) return {percent: 100, text: say('flash.verifying', {seconds: seconds(sentAllAt)})};
    const span = at - samples[0].at, speed = span >= 1000 ? (last.bytes - samples[0].bytes) / (span / 1000) : null;
    const gaps = samples.map((sample, index) => (index + 1 < samples.length ? samples[index + 1].at : at) - sample.at);
    const steady = span >= STEADY_MS && Math.max(...gaps) <= STALL_MS && speed >= MIN_SPEED;
    const left = steady ? Math.round((total - last.bytes) / speed) : null, inMegabytes = total >= megabyte;
    const text = say('flash.writing', {part: part + 1, parts: sizes.length, partPercent: Math.floor(100 * partFraction),
      totalPercent: Math.floor(100 * last.bytes / total), done: amount(last.bytes, inMegabytes), all: amount(total, inMegabytes),
      unit: inMegabytes ? 'MB' : 'KB', speed: speed === null ? '…' : Math.round(speed / 1024)});
    return {percent: Math.floor(100 * last.bytes / total),
            text: text + (left === null ? '' : say('flash.left', {time: Math.floor(left / 60) + ':' + String(left % 60).padStart(2, '0')}))};
  }
  return {event, view};
}

// What the write does to the settings area: 'kept' only when no erase-all and no part reaches it, 'replaced' when a part starts on it;
// a build that names no NVS slot is judged by the IDF default table's (0x9000, 24 KB).
function settingsFate(files, eraseAll, nvs) {
  const start = nvs && nvs.size ? nvs.offset : 0x9000, end = start + (nvs && nvs.size ? nvs.size : 0x6000);
  const reaches = file => file.address < end && file.address + file.data.length > start;
  if (files.some(file => file.address === start && file.data.length)) return 'replaced';
  return eraseAll || files.some(reaches) ? 'erased' : 'kept';
}

const RETRY_BACKOFF_MS = [500, 1500];
// A request the connection dropped before any answer is sent again after each wait; the last error is the caller's.
async function fetchAgain(environment, url, init) {
  for (let attempt = 0; ; attempt++) {
    try { return await environment.fetch(url, init); } catch (error) {
      if (attempt === RETRY_BACKOFF_MS.length) throw error;
      await new Promise(done => environment.setTimeout(done, RETRY_BACKOFF_MS[attempt]));
    }
  }
}
// One request to the board service and its body read whole, both inside the service deadline; a status other than 2xx comes back with an empty body.
function serviceExchange(environment, url, method, body, key) {
  const multipart = body instanceof environment.FormData;
  const headers = Object.assign(body && !multipart ? {'content-type': 'application/json'} : {}, key ? {authorization: 'Bearer ' + key} : {});
  return environment.within((async () => {
    const response = await fetchAgain(environment, url, {method, headers, credentials: 'omit', mode: 'cors', body: body && !multipart ? JSON.stringify(body) : body});
    return {response, body: response.ok && response.status !== 204 ? await response.json() : {}};
  })(), 'service');
}
// The words for a request that ran out of its deadline, empty for any other failure.
const silenceSaid = (say, error) => (error && error.timedOut ? say('wait.timeout', {seconds: error.seconds}) : '');
// @req WEB-39 - every part a run writes is fetched whole and size-checked before the board is erased. A 5xx, a 429 or a dropped
// connection is retried after PART_BACKOFF_MS (Retry-After wins, up to PART_WAIT_MAX_MS); another status fails at once.
// The parts wait on `run`, so a retry after a failed write downloads nothing. A part whose sha256 is not its manifest's is refused, never retried.
const PART_BACKOFF_MS = [500, 1500, 4000], PART_WAIT_MAX_MS = 30000;
// A port that died with the chip's own USB never settles a reset or a close: the flasher gives up on both after this.
const RESET_WAIT_MS = 3000;
// The ROM loader's sync takes seconds on a board that answers; a step that outlasts these is a board that will not (WEB-82).
const CONNECT_MS = 30000, STEP_MS = 15000;
// A step the board must answer: named, bounded, and the owner's Stop ends it; the caller's finally lets the port go.
function bounded(flasher, step, work, milliseconds) {
  work.catch(() => { /* ended after the race was lost: nobody is left to tell */ });
  const ends = new Promise((resolve, reject) => {
    flasher.wait(milliseconds).then(() => reject(Object.assign(new Error('no answer to ' + step + ' within ' + milliseconds / 1000 + ' s'), {timedOut: step, seconds: milliseconds / 1000})));
    flasher.offerStop(step, milliseconds, () => reject(Object.assign(new Error('stopped at ' + step), {stopped: step})));
  });
  return Promise.race([work, ends]).finally(() => flasher.offerStop(null));
}
const RUN_BYTES_MAX = 32 * 1048576;   // the largest flash a board file names; a build's parts fit its flash
const downloadError = (flasher, key, params) => Object.assign(new Error(flasher.say(key, params)), {download: true});
async function downloadPart(flasher, part) {
  const failed = (key, params) => downloadError(flasher, key, Object.assign({path: part.path}, params));
  for (let attempt = 0; ; attempt++) {
    let response = null, data = null, dropped = null;
    try {
      response = await flasher.fetch(part.path);
      if (response.ok) data = new Uint8Array(await response.arrayBuffer());
    } catch (error) { response = null; dropped = error; }
    if (data) {
      if (data.length !== part.bytes) throw failed('flash.download.size', {got: data.length, want: part.bytes});
      if (await partDigest(flasher, data) !== part.sha256) throw failed('flash.download.hash');
      return data;
    }
    if (response && response.status !== 429 && response.status < 500) throw failed('flash.download.missing', {status: response.status});
    if (attempt === PART_BACKOFF_MS.length) throw failed('flash.download.failed', {why: notDownloaded(flasher, response, dropped)});
    const header = response && response.headers && response.headers.get('retry-after'), seconds = header ? Number(header) : NaN;
    await flasher.wait(seconds >= 0 ? Math.min(seconds * 1000, PART_WAIT_MAX_MS) : PART_BACKOFF_MS[attempt]);
  }
}
// The part's sha256 as lowercase hex; a manifest part without one never matches, so it is refused. @req WEB-39
async function partDigest(flasher, data) {
  const subtle = flasher.crypto.subtle;   // the page's window.crypto
  return [...new Uint8Array(await subtle.digest('SHA-256', data))].map(byte => byte.toString(16).padStart(2, '0')).join('');
}
// Why a part did not come: the status it answered with, the deadline it ran out, or a dropped connection.
const notDownloaded = (flasher, response, dropped) => (response ? 'HTTP ' + response.status
  : silenceSaid((key, params) => flasher.say(key, params), dropped) || flasher.say('flash.download.offline'));
const runBytes = parts => parts.reduce((sum, part) => sum + part.bytes, 0), tooBig = parts => runBytes(parts) > RUN_BYTES_MAX;
const planFile = part => ({address: part.offset, data: {length: part.bytes}, part});
// A prefetch guess that misses costs bandwidth only; its failure stays in the job until take(), so the install reports it and the choice never does.
function makePrefetch(flasher) {
  const jobs = new Map();
  return {
    start(parts) {
      if (tooBig(parts)) return;
      for (const path of [...jobs.keys()]) if (!parts.some(part => part.path === path)) jobs.delete(path);
      for (const part of parts) {
        if (jobs.has(part.path)) continue;
        const job = downloadPart(flasher, part);
        job.catch(() => {});   // told at the install through take(), not here
        jobs.set(part.path, job);
      }
    },
    take(path) { const job = jobs.get(path); jobs.delete(path); return job; },
  };
}
function likelyParts(manifest, firstManifest, chip) {
  const stated = ((manifest && manifest.builds) || [])[0];
  if (!stated) return [];
  const combined = firstManifest && firstFlashBuild(firstManifest.builds, chip, stated.flashMb, panelDirectory(stated));
  return (combined || stated).parts || [];
}
async function fetchedFiles(flasher, planned) {
  const run = flasher.run || {}, held = run.parts || (run.parts = new Map());
  for (const file of planned) {
    if (!file.part) continue;
    if (!held.has(file.part.path)) held.set(file.part.path, await (flasher.prefetch && flasher.prefetch.take(file.part.path) || downloadPart(flasher, file.part)));
    file.data = held.get(file.part.path);
  }
  return planned;
}

// The owner has confirmed this port, chip and board in this run (`flasher.run`, the page's, emptied when a run starts), or says so now.
async function ownerConfirmed(flasher, picked) {
  const run = flasher.run || {}, address = flasher.evidence.mac();
  if (run.port === flasher.port && run.chip === picked.chip && run.address === address) return true;
  if (!(await flasher.confirm(picked))) return false;
  Object.assign(run, {port: flasher.port, chip: picked.chip, address});
  return true;
}

// An update writes only app slots and otadata: never NVS, its key partition, storage or pluginstore. A write overlapping
// one of those, or a build with no partition table to tell, is refused whole; the bootloader and table are left as they are.
// @req WEB-4
const NVS_RANGE = {offset: 0x9000, size: 0x6000}, PLAIN_DATA = [0, 1];   // otadata, phy_init
function updateWrites(files, table, say) {
  if (!table || !table.length) return {why: say('flash.update.merged')};
  const kept = table.filter(entry => entry.type === 1 && !PLAIN_DATA.includes(entry.subtype)).concat([NVS_RANGE]);
  const overlap = (file, entry) => file.address < entry.offset + entry.size && entry.offset < file.address + file.data.length;
  const hit = files.find(file => kept.some(entry => overlap(file, entry)));
  if (hit) return {why: say('flash.update.overlap', {address: '0x' + hit.address.toString(16)})};
  const slots = table.filter(entry => entry.type === 0 || (entry.type === 1 && entry.subtype === 0));
  const written = files.filter(file => slots.some(entry => file.address >= entry.offset && file.address + file.data.length <= entry.offset + entry.size));
  return written.length ? {files: written} : {why: say('flash.update.noslot')};
}

const layoutKey = table => table.map(entry => [entry.type, entry.subtype, entry.offset, entry.size].join()).sort().join(' ');
const sameLayout = (board, build) => !!board && layoutKey(board) === layoutKey(build);

// @req WEB-79 A full install over a table that is not the build's replaces whatever the board runs now. The flash is read in 1 MiB
// calls (esptool-js 0.6 gets quadratic per call); the time is an upper bound from the link, 80 % of the baud as bytes a second.
const BACKUP_CHUNK = 1048576;
const backupMinutes = (megabytes, baud) => Math.ceil((megabytes * 1048576) / ((baud / 10) * 0.8) / 60);
async function readBackup(loader, megabytes, progress) {
  const parts = [], total = megabytes * 1048576;
  for (let at = 0; at < total; at += BACKUP_CHUNK) {
    parts.push(await loader.readFlash(at, Math.min(BACKUP_CHUNK, total - at)));
    progress(Math.min(at + BACKUP_CHUNK, total) / 1048576, megabytes);
  }
  return parts;
}
// The layouts of the page's own images (any of them means the board runs this software, e.g. a panel being given the probe).
function ownTables(flasher, build) {
  const lists = [build, ...((flasher.manifests && [flasher.manifests.first, flasher.manifests.probe]) || [])].map(item => (item && item.builds) || [item]);
  return lists.concat([flasher.classes || flasher.builds || [], (flasher.board && (flasher.board.classes || flasher.board.builds)) || []]).flat().map(item => item && item.table).filter(Boolean);
}
function foreignFirmware(board, flasher, build) {
  return !board || !ownTables(flasher, build).some(table => sameLayout(board, table));
}

// What the question says of the board's present firmware, and the copy it can offer when the flash size is known.
async function backupOffer(loader, board, flasher, build, flash, baud) {
  const foreign = foreignFirmware(board, flasher, build);
  return foreign && flash.mb ? {foreign, backupMinutes: backupMinutes(flash.mb, baud), backup: progress => readBackup(loader, flash.mb, progress)} : {foreign};
}

// The files an update may write, or why not: the build's table forbids them, or the board's own table differs (`layout`).
function updatePlan(board, files, table, say) {
  const verdict = updateWrites(files, table, say);
  if (!verdict.files) return verdict;
  return sameLayout(board, table) ? verdict : {layout: board ? 'different' : 'unreadable'};
}

// Native USB (Espressif's vendor id) has no baud; CP2102 and CP2102N share an id, so only FTDI, CH343 and CH9102 get 921600. @req WEB-39
const ROM_BAUD = 115200, FLASH_BAUDS = [ROM_BAUD, 460800, 921600], NATIVE_USB_VENDOR = 0x303a;
const FAST_BRIDGES = [[0x0403], [0x1a86, 0x55d3], [0x1a86, 0x55d4]];
const hex4 = value => (value >>> 0).toString(16).padStart(4, '0');
function portIds(port) {
  try { const info = (port.getInfo && port.getInfo()) || {}; return {vendor: info.usbVendorId, product: info.usbProductId}; } catch (unreadable) { return {}; }
}
function portSummary(port) {
  const ids = portIds(port);
  return ids.vendor === undefined ? 'without ids' : hex4(ids.vendor) + ':' + hex4(ids.product || 0);
}
const baudKey = ids => (ids.vendor === undefined || ids.vendor === NATIVE_USB_VENDOR ? null : 'LumiLang:flash-baud:' + hex4(ids.vendor) + ':' + hex4(ids.product || 0));
function remembered(flasher, key) {
  try { return key && flasher.store ? JSON.parse(flasher.store.getItem(key) || 'null') : null; } catch (unreadable) { return null; }
}
function flashBaud(flasher, ids) {
  if (ids.vendor === NATIVE_USB_VENDOR) return ROM_BAUD;
  const kept = remembered(flasher, baudKey(ids));
  if (FLASH_BAUDS.includes(kept)) return kept;
  return FAST_BRIDGES.some(([vendor, product]) => vendor === ids.vendor && (product === undefined || product === ids.product)) ? 921600 : 460800;
}
function rememberBaud(flasher, key, baud) {
  try { if (key && flasher.store && remembered(flasher, key) !== baud) flasher.store.setItem(key, JSON.stringify(baud)); } catch (blocked) { /* a private window keeps nothing */ }
}

// @req WEB-97 - a failure after the speed was raised (not the files, not Stop) demotes this bridge to 115200 before it is reported; a lost cable is not rerun here, the person's next start is slow.
const cableLost = error => !!error && ['NetworkError', 'InvalidStateError'].includes(error.name);
async function romFlash(flasher, choose) {
  const ids = portIds(flasher.port), key = baudKey(ids), baud = flashBaud(flasher, ids);
  let result;
  try { result = await romSession(flasher, choose, baud, false);
  } catch (error) {
    if (baud === ROM_BAUD || !error.afterBaudChange || error.download || error.stopped) throw error;
    rememberBaud(flasher, key, ROM_BAUD);
    error.slower = true;
    if (cableLost(error)) throw error;
    flasher.log('the write failed at ' + baud + ' baud, again at ' + ROM_BAUD + ': ' + ((error && error.message) || error));
    try { result = await romSession(flasher, choose, ROM_BAUD, true);
    } catch (slowError) { throw Object.assign(slowError, {slower: true}, error.boardTouched ? {boardTouched: true} : {}); }
  }
  if (result.build) rememberBaud(flasher, key, result.baud);
  return result;
}

// @req WEB-39 - an install erases what the build's table holds, not the whole chip: every data partition no part covers is written blank
// (0xFF, a few bytes compressed), so no setting, store or key of earlier firmware survives, and a 16 MB flash is not erased for 3 MB of image.
// App slots no part covers are left: otadata, always written, boots the written slot, and an update erases a slot before it writes it.
// A build without a table, or a part that covers a data partition only in part, keeps the whole-chip erase (null).
function blankedData(table, files) {
  if (!table || !table.length) return null;
  const overlaps = (entry, file) => file.address < entry.offset + entry.size && entry.offset < file.address + file.data.length;
  const covers = (entry, file) => file.address <= entry.offset && entry.offset + entry.size <= file.address + file.data.length;
  const data = table.filter(entry => entry.type === 1);
  if (data.some(entry => files.some(file => overlaps(entry, file) && !covers(entry, file)))) return null;
  return data.filter(entry => !files.some(file => covers(entry, file))).map(entry => ({address: entry.offset, data: new Uint8Array(entry.size).fill(0xff)}));
}

// A first install blanks the data partitions no part covers and erases nothing else; a table-less build erases the chip; an update neither.
async function writeChosen(flasher, loader, files, picked, note) {
  const erasing = !!flasher.erase && !picked.update;
  const blanks = erasing ? blankedData(picked.build.table, files) : null;
  await writeImage(flasher, loader, blanks ? files.concat(blanks) : files, picked, note, erasing && !blanks);
}

// The erase and the write, with the progress line; from here the board is touched.
async function writeImage(flasher, loader, fileArray, picked, note, eraseAll) {
  flasher.busy('writing');
  const progress = writeProgress(fileArray.map(file => file.data.length), flasher.say, flasher.now);
  const show = () => { const {percent, text} = progress.view(); flasher.progress(percent, text + note); };
  const stopTicking = flasher.every(show, 1000);
  show();
  let confirmedBlocks = 0;
  let since = tabClock(flasher);   // @req WEB-110 - counted from the last confirmed block: an earlier glance away says nothing about this failure
  try {
    await loader.writeFlash({fileArray, flashMode: 'keep', flashFreq: 'keep', flashSize: 'keep', eraseAll, compress: true,
      reportProgress: (index, written, total) => { if (written > 0) { confirmedBlocks++; since = tabClock(flasher); } progress.event(index, written, total); show(); }});
  } catch (error) { throw Object.assign(error, {boardTouched: true, noBlockConfirmed: confirmedBlocks === 0, tabHidden: tabWasHidden(flasher, since)});
  } finally { stopTicking(); }
  if (flasher.run) delete flasher.run.parts;
  await hardReset(flasher, loader);
}

// The chip handed to the page's own state the moment the loader names it, as `sawMac` hands back the MAC: without it a run
// that ended before the write reported "chip unknown" beside its own log line naming the chip. A keeper with nowhere to put
// it never breaks the write.
function sawTheChip(flasher, chip) {
  try { if (flasher.evidence && flasher.evidence.sawChip) flasher.evidence.sawChip(chip); } catch (nowhere) { /* the report keeps "unknown" rather than the write failing */ }
}

// @req WEB-109 - a loader that synced and named no chip has told the page nothing about this silicon, which is what the
// unidentified error says; a nameless chip must not be compared with the board's and called the wrong one.
function nameOfChip(loader) {
  const named = loader.chip.CHIP_NAME;
  if (!named) throw Object.assign(new Error('the loader named no chip'), {unidentified: true});
  return named;
}

// A chip that synced but is no known one: 0.6 reads a null chip, 0.7 throws the unexpected chip id or magic.
const UNIDENTIFIED = new RegExp('getChipDescription|unexpected chip (id|magic)', 'i');
async function mainNamingUnknownChip(loader) {
  try { await loader.main(); } catch (error) { throw UNIDENTIFIED.test((error && error.message) || '') ? Object.assign(error, {unidentified: true}) : error; }
}

// One ROM-loader session at `baud`: measure, let `choose` pick the build (and any part it adds), ask, write, reset; no build, or no
// yes, writes nothing. The only erase or write of a board in the page (WEB-39); loader.main(), readFlashId() and readFlash() touch RAM and read only (WEB-79: a copy; WEB-102: the evidence).
function romLoader(flasher) {
  const transport = new flasher.esptool.Transport(flasher.port);
  return {transport, loader: new flasher.esptool.ESPLoader({transport, baudrate: ROM_BAUD, terminal: {clean() {}, writeLine: flasher.log, write: flasher.log}})};
}
async function hardReset(flasher, loader) {
  if (flasher.restarting) flasher.restarting();   // native USB leaves the port now, and that is no unplugging
  try { await Promise.race([loader.after('hard_reset'), flasher.wait(RESET_WAIT_MS)]); } catch (error) { flasher.log('the restart from the ROM loader failed: ' + ((error && error.message) || error)); }
}
const letGo = async (flasher, transport) => { try { await Promise.race([transport.disconnect(), flasher.wait(RESET_WAIT_MS)]); } catch (closed) { /* already closed */ } };

// @req WEB-115 - the address of the board now on the port, read and nothing else; null where the ROM loader gives none. The board then restarts.
async function boardAddress(flasher) {
  const {transport, loader} = romLoader(flasher);
  try {
    await bounded(flasher, 'connect', mainNamingUnknownChip(loader), CONNECT_MS);
    return (await bounded(flasher, 'connect', loader.chip.readMac(loader), STEP_MS)) || null;
  } catch (unread) { flasher.log('the board\'s address was not read: ' + ((unread && unread.message) || unread)); return null;
  } finally { await hardReset(flasher, loader); await letGo(flasher, transport); }
}

async function romSession(flasher, choose, baud, slower) {
  const {transport, loader} = romLoader(flasher);
  const note = slower ? ' · ' + flasher.say('flash.slower', {baud: ROM_BAUD}) : '';
  let raised = false;
  try {
    flasher.log('step connect · port ' + portSummary(flasher.port) + ' · ' + ROM_BAUD + ' baud');
    flasher.progress(2, flasher.say('flash.reach') + note);
    await bounded(flasher, 'connect', mainNamingUnknownChip(loader), CONNECT_MS);
    if (loader.syncStubDetected) loader.IS_STUB = true;   // esptool-js 0.6 keeps the ROM dialect for a stub left by a failed write
    if (baud !== ROM_BAUD) {
      raised = true;
      loader.baudrate = baud;
      flasher.log('step baud · ' + baud + ' baud');
      await bounded(flasher, 'baud', loader.changeBaud(), STEP_MS);
    }
    const chip = nameOfChip(loader);
    flasher.log('step flash · chip ' + chip);
    sawTheChip(flasher, chip);
    const flash = measuredFlash(chip, await bounded(flasher, 'flash', loader.readFlashId(), STEP_MS), loader.chip.getFlashCap ? await loader.chip.getFlashCap(loader) : null);
    const psram = await measuredPsram(loader, chip), revision = await measuredRevision(loader, flasher.log), {board} = await collectEvidence(loader, flasher, chip);   // @req WEB-102 - read-only, before any choice of image
    const picked = Object.assign({chip, flash, psram, revision, baud}, choose(chip, flash, psram, revision));
    if (!picked.build) return picked;
    flasher.busy('preparing');
    if (tooBig(picked.build.parts)) throw downloadError(flasher, 'flash.download.big', {mb: Math.ceil(runBytes(picked.build.parts) / 1048576), max: RUN_BYTES_MAX / 1048576});
    let fileArray = picked.build.parts.map(planFile).concat(picked.extra || []);
    if (picked.update) {
      const plan = updatePlan(board, fileArray, picked.build.table, flasher.say);
      if (!plan.files) return Object.assign(picked, {build: null}, plan);
      fileArray = plan.files;
    }
    if (!picked.update) Object.assign(picked, await backupOffer(loader, board, flasher, picked.build, flash, baud));
    picked.settings = settingsFate(fileArray, !!flasher.erase, picked.build.nvs);
    if (!(await ownerConfirmed(flasher, picked))) return Object.assign(picked, {build: null, declined: true});
    await writeChosen(flasher, loader, await fetchedFiles(flasher, fileArray), picked, note);
    picked.touched = true;   // @req WEB-109 - from here the page may not say nothing was written: it wrote
    return picked;
  } catch (error) {
    throw raised ? Object.assign(error, {afterBaudChange: true}) : error;
  } finally {
    await letGo(flasher, transport);
  }
}

// `flasher.board` ({classes, builds}, a chosen board's manifest) makes the panel beside the probe that board's own image class, and `want` its chip.
// A chosen board: its own panel image beside the probe, or the refusal that stops before anything is erased (no image that fits; a second write that could not carry NVS).
function boardFirst(flasher, chip, flash, psram, combinedFor, revision) {
  const own = boardBuild(flasher.board.classes || flasher.board.builds, chip, flash.mb, psram, (flasher.board.builds || [])[0], revision);
  if (!own) return {build: null, why: noImageFits(flasher, flasher.board.classes || flasher.board.builds, chip, flash, psram, revision)};
  const combined = combinedFor(panelDirectory(own));
  if (!combined && (!own.nvs || own.nvs.refused)) return {build: null, why: (own.nvs && own.nvs.refused) || flasher.say('flash.nonvs')};
  return {combined};
}
async function firstFlash(flasher) {
  return romFlash(flasher, (chip, flash, psram, revision) => {
    if (flasher.want && chip !== flasher.want) return {build: null, wrong: true};
    const combinedFor = directory => (flash.mb ? firstFlashBuild(flasher.manifests.first.builds, chip, flash.mb, directory, revision) : null);
    const picked = flasher.board && flash.mb ? boardFirst(flasher, chip, flash, psram, combinedFor, revision) : {combined: combinedFor(undefined)};
    if (!('combined' in picked)) return picked;
    const nvs = picked.combined && flasher.nvs && picked.combined.nvs && !picked.combined.nvs.refused ? picked.combined.nvs : null;   // @req WEB-57 - the Wi-Fi typed before the write rides in it
    return {build: picked.combined || (flasher.manifests.probe.builds || []).find(candidate => candidate.chipFamily === chip && revisionFits(candidate, revision)) || null, combined: !!picked.combined,
            ...(nvs ? {extra: [{data: flasher.nvs({nvs}), address: nvs.offset}], nvs: true} : {}),
            ...(flasher.board ? classMatches(flash, (flasher.board.builds || [])[0]) : {})};
  });
}

// The panel image the first flash left beside the probe, against the one this board's manifest needs: the same directory is not written again.
// @req WEB-39
function besideImage(manifest, beside) {
  const own = boardBuild(manifest.classes || manifest.builds, beside.chip, beside.mb, beside.psram, (manifest.builds || [])[0], beside.revision);
  const need = own && panelDirectory(own);
  return {same: !!need && need === beside.directory, have: beside.directory, need: need || '-'};
}

// A header larger than the flash fails to boot (HW-54), and an image for another PSRAM leaves it unused (HW-94): the largest that
// fits, of the measured PSRAM, else of the PSRAM the board file's class states; and for the revision read, else the stated class's lowest.
function boardBuild(classes, chip, mb, psram, stated, revision) {
  const modes = build => build.psram || [], wanted = psram ? [psram] : modes(stated || {});
  const read = revision === null || revision === undefined ? ((stated || {}).revisions || [])[0] : revision;
  const fits = (classes || []).filter(build => build.chipFamily === chip && build.flashMb && build.flashMb <= mb && revisionFits(build, read) &&
    (!wanted.length || !modes(build).length || wanted.some(mode => modes(build).includes(mode))));
  return fits.sort((smaller, larger) => larger.flashMb - smaller.flashMb || !!smaller.class - !!larger.class)[0] || null;
}
// Why no image is for this board: its flash is too small for every one, or its chip holds another kind of memory than they are built for.
function noImageFits(flasher, classes, chip, flash, psram, revision) {
  const kind = psram && (classes || []).some(build => build.chipFamily === chip && build.flashMb && build.flashMb <= flash.mb && revisionFits(build, revision));
  return kind ? flasher.say('flash.wrongram', {mode: psram}) : flasher.say('flash.toosmall', {mb: flash.mb});
}
// The owner named this board: its chip was read and its flash holds the image class the board file states (the question is skipped, WEB-39).
const classMatches = (flash, stated) => ({matched: !!(flash.mb && stated && stated.flashMb && flash.mb >= stated.flashMb), needMb: stated && stated.flashMb});
async function boardFlash(flasher) {
  return romFlash(flasher, (chip, flash, psram, revision) => {
    if (flasher.want && chip !== flasher.want) return {build: null, wrong: true};
    if (flasher.sameBoard && !flasher.sameBoard()) return {build: null, otherBoard: true};   // @req WEB-115 - the test that let this write skip the pictures was another board's
    const build = flash.mb ? boardBuild(flasher.classes || flasher.builds, chip, flash.mb, psram, (flasher.builds || [])[0], revision)
      : (flasher.builds || []).find(candidate => candidate.chipFamily === chip && revisionFits(candidate, revision)) || null;
    if (!build) return {build, ...((flasher.classes || flasher.builds || []).some(candidate => candidate.chipFamily === chip) && flash.mb ? {why: noImageFits(flasher, flasher.classes || flasher.builds, chip, flash, psram, revision)} : {})};   // a chip the panel is built for, no image that fits its flash
    const named = flasher.want ? classMatches(flash, (flasher.builds || [])[0]) : {};
    if (!flasher.nvs) return {build, update: true, ...named};
    if (!build.nvs || build.nvs.refused) return {build: null, why: (build.nvs && build.nvs.refused) || flasher.say('flash.nonvs')};
    return {build, extra: [{data: flasher.nvs(build), address: build.nvs.offset}], ...named};
  });
}

// What a write measured and wrote, in one line for the progress bar (tools/i18n/fingerprint.<lang>.json).
const flashSize = (flash, say) => (flash.mb ? say('flash.size', {mb: flash.mb}) : say('flash.size.unknown'));
function boardFlashSaid(result, say) {
  return say(result.build.flashMb ? 'said.board.mb' : 'said.board',
    {chip: result.chip, flash: flashSize(result.flash, say), psram: result.psram ? say('said.psram', {mode: result.psram}) : '', mb: result.build.flashMb});
}

// What the first flash wrote, in one line for the progress bar.
function firstFlashSaid(result, say) {
  const flash = result.flash, size = flash.mb ? say('flash.size', {mb: flash.mb}) : say('flash.size.unknown');
  const sources = flash.disagree ? ' ' + say('flash.disagree', {jedec: flash.jedec, efuse: flash.efuse}) : '';
  return result.chip + ', ' + size + sources + ': ' + say(result.combined ? 'flash.first.combined' : 'flash.first.alone') + (result.combined ? '' : ' ' + say('flash.probe.replaced'));
}
