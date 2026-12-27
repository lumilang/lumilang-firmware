// @req WEB-119
// The box "don't share" ticked, then Detect my board: what leaves the page, what is deleted, and what the person reads (tools/test_page.js runs this).
'use strict';
const {fpSession, confirmOnGlass, API} = require('./pageharness');
const {BOARD} = require('./test_page_fp');

const BUILD = '0123456789abcdef', EARLIER = {id: 'earlier-setup', key: 'earlier-key', token: 'earlier-token', at: '2026-09-18T10:00:00Z'};
const BUILDS = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, 'panel-ota-esp32s3.bin', {file: 'probe-builds.json', text: JSON.stringify({builds: [{build: BUILD}]})}];
const posts = (page, tail) => page.requests.filter(request => request.method === 'POST' && request.url.endsWith(tail));
const body = request => JSON.parse((request && request.body) || '{}');
const deleted = page => page.requests.filter(request => request.method === 'DELETE').map(request => request.url.slice(API.length));
const held = page => JSON.parse(page.store.get('df.identify') || '[]').map(entry => entry.id);
const choose = (page, off) => { page.$('shareOff').checked = off; page.$('shareOff').fire('change'); };
const tick = page => { choose(page, true); page.click('detectOpen'); };
const seeded = store => ({fp: BOARD, page: {builds: BUILDS, seedStore: {'df.identify': JSON.parse(store.get('df.identify'))}}});
const optedOut = (options = {}) => Object.assign({fp: BOARD, identify: true, before: tick, page: {builds: BUILDS, seedStore: {'df.identify': [EARLIER]}}}, options);
const refusing = (path, answer) => { const base = fpSession.service(); return async (url, init) => (init.method === 'POST' && url === API + path ? answer() : base(url, init)); };

// Every way a search told not to share could still leave something behind.
function shared(page) {
  const found = [];
  for (const tail of ['/v1/identify', '/probe', '/outcome', '/v1/screen-reports', '/v1/evidence-reports', '/contribution']) if (posts(page, tail).length) found.push('sent to ' + tail);
  for (const request of posts(page, '/v1/setups').concat(posts(page, '/candidates'))) if (body(request).share !== false) found.push(request.url.slice(API.length) + ' does not say share: false');
  return found;
}

// Install the proposed board and let its glass answer; the box may change on the way.
async function toGlass(page, answer) {
  page.click('fpUse');
  await page.clock.advance(10);
  page.sim.mode = 'panel';
  await page.install('new');
  page.sim.say({t: 'panel', mac: page.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'x', wifi: false});
  await confirmOnGlass(page, answer);
}
const unknownBoard = reply => { const base = fpSession.service({candidates: [], steps: []}); return async (url, init) => { const answer = await base(url, init); if (url.endsWith('/candidates')) Object.assign(answer.body, reply); return answer; }; };

// @req WEB-30 @req WEB-102 - the choice is offered on both cards that send something, and each says what it sends.
async function bothCards({check, scenario}) {
  await scenario('the board card names the report sent before the install, the detection card has the box, and both boxes are one choice (WEB-30, WEB-102)', async function oneChoice() {
    for (const [language, sends, stopped, label] of [['en-US', 'Sends a technical report first', 'Sends no technical report', 'Don\u2019t share my results'], ['de-DE', 'Schickt vorher einen technischen Bericht', 'Schickt keinen technischen Bericht', 'Meine Ergebnisse nicht teilen']]) {
      const page = await fpSession({fp: BOARD, page: {builds: BUILDS, lang: language}}), box = page.$('shareReport').textContent, board = page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'esp32-4848s040c');
      board.click();
      check(page.$('installSends').textContent.includes(sends), language + ': the board card says it: ' + page.$('installSends').textContent);
      check(/before the page writes to it|bevor die Seite darauf schreibt/.test(box), language + ': and beside the box, that a tick stops it: ' + box);
      page.click('detectOpen');
      check(page.$('detectShareText').textContent === label && !page.$('detectShareOff').checked, language + ': an unticked box on the detection card');
      const shares = page.$('detectNote').textContent;
      page.$('detectShareOff').checked = true;
      page.$('detectShareOff').fire('change');
      check(page.$('shareOff').checked === true && page.$('detectNote').textContent !== shares, language + ': ticked there, the board card\u2019s box is ticked and the note follows');
      board.click();
      check(page.$('installSends').textContent.includes(stopped), language + ': and the board card says nothing is sent: ' + page.$('installSends').textContent);
      choose(page, false);
      check(page.$('detectShareOff').checked === false && page.$('installSends').textContent.includes(sends), language + ': unticked on the board card, both are');
    }
  });
  await scenario('ticks the browser restores on Back, with no change event, are the state of both boxes and of what the cards say (WEB-30)', async function restoredTicks() {
    const page = await fpSession({fp: BOARD, page: {builds: BUILDS}}), restore = (board, detect) => { page.$('shareOff').checked = board; page.$('detectShareOff').checked = detect; page.win.fire('pageshow'); };
    page.click('detectOpen');
    const shares = page.$('detectNote').textContent;
    restore(true, true);
    check(page.$('detectShareOff').checked && page.$('detectNote').textContent !== shares, 'both ticked: the note says so: ' + page.$('detectNote').textContent);
    restore(false, true);
    check(!page.$('detectShareOff').checked && page.$('detectNote').textContent === shares, 'a tick moved to the detection box alone does not stand there uncounted');
  });
  await scenario('a box ticked on the detection card counts for the detection it starts (WEB-119, WEB-102)', async function tickedThere() {
    const tickThere = page => { page.click('detectOpen'); page.$('detectShareOff').checked = true; page.$('detectShareOff').fire('change'); };
    const page = await fpSession(optedOut({before: tickThere}));
    check(posts(page, '/v1/setups').length === 1 && shared(page).length === 0, 'nothing is sent as shared: ' + shared(page));
    const loose = await fpSession(optedOut({before: tickThere, page: {builds: BUILDS, mutate: [["$('shareOff').checked = $('detectShareOff').checked; ", '']]}}));
    check(shared(loose).length > 0, 'mutation: a box that is not passed on shares');
  });
}

async function keptOnPurpose({check, scenario}) {
  await scenario('what a person sends on purpose is not deleted with the search: a support request, and a contribution (WEB-119, WEB-70)', async function purpose() {
    const asking = await fpSession(optedOut({agree: false, svc: unknownBoard({not_recognised: true})}));
    asking.click('fpAskSupport');
    asking.$('ssRequestWords').value = 'TEST-R66 the board stays dark after the install.';
    asking.$('ssRequestCheck').onclick();
    await asking.$('ssRequestSend').onclick();
    await asking.clock.advance(200);
    const later = await fpSession(seeded(asking.store));
    check(posts(asking, '/support-request').length === 1 && deleted(later).length === 0 && held(later).includes('t1'), 'the request stands at the next visit: ' + deleted(later) + ' ' + held(later));
    const giving = await fpSession(optedOut());
    choose(giving, false);
    await toGlass(giving);
    giving.$('fpMaker').value = 'Guition';
    giving.$('fpLicence').checked = true;
    giving.$('fpLicence').onchange();
    await giving.$('fpContribGo').onclick();
    const after = await fpSession(seeded(giving.store));
    check(posts(giving, '/contribution').length === 1 && deleted(after).length === 0, 'so does the contribution: ' + posts(giving, '/contribution').length + ' ' + deleted(after));
  });
}

// The evidence form of an earlier step: photos and a shop link go into a setup of their own.
async function giveHints(page) {
  const settle = async () => { for (let turn = 0; turn < 4; turn++) { await new Promise(resolve => setImmediate(resolve)); await page.clock.advance(300); } };
  page.$('ssDetails').open = true;
  page.$('ssDetails').ontoggle();
  await settle();
  page.$('ssUrl').value = 'https://shop.example/x';
  page.$('ssSend').onclick();
  await settle();
  page.$('ssDetails').open = false;
}
// The same setup as this tab holds it afterwards.
const holdsHints = page => { page.store.set('df.identify', JSON.stringify([{id: 't1', key: 'k1', token: 'd1', at: '2026-09-18T10:00:00Z', photos: [{sha256: 'aa'.repeat(32)}]}])); page.session.set('df.current', 't1'); page.click('detectOpen'); };
async function whenTicked({check, scenario}) {
  await scenario('a search the service has not taken yet leaves the queue with the tick, and no later visit sends it (WEB-119)', async function untaken() {
    const waiting = mutate => fpSession({fp: BOARD, identify: true, agree: false, svc: fpSession.service({down: 'later'}), page: {builds: BUILDS, mutate}});
    const later = async page => { choose(page, true); await page.clock.advance(1000); const next = await fpSession({fp: BOARD, page: {builds: BUILDS, idbRows: new Map(page.idb.rows)}}); await next.clock.advance(30000); return posts(next, '/v1/identify').length; };
    const page = await waiting();
    check(page.idb.rows.size === 1 && await later(page) === 0, 'nothing is sent at the next visit');
    check(await later(await waiting([['queue.del(entry.client_id); }   // not taken', '}   // not taken']])) === 1, 'mutation: a row left in the queue is sent as a shared one');
  });
  await scenario('ticked while the service is down, the same visit goes on unshared once it answers (WEB-119)', async function answersAgain() {
    const base = fpSession.service();
    let down = true;
    const page = await fpSession({fp: BOARD, identify: true, agree: false, page: {builds: BUILDS}, svc: async (url, init) => { if (down && init.method === 'POST') throw new TypeError('Failed to fetch'); return base(url, init); }});
    page.requests.length = 0;
    choose(page, true);
    down = false;
    await page.clock.advance(60000);
    check(posts(page, '/v1/setups').length === 1 && shared(page).length === 0, 'asked again, without sharing: ' + posts(page, '/v1/setups').length + ' ' + shared(page));
  });
  await scenario('what a person gave a setup of their own stays when the box is ticked first, and is said to be gone when it is ticked later (WEB-119, WEB-32)', async function hints() {
    const base = fpSession.service();
    const svc = async (url, init) => { const answer = await base(url, init); return init.method === 'POST' && url === API + '/v1/setups' && !body(init).fingerprint ? Object.assign({}, answer, {body: Object.assign({}, answer.body, {session: Object.assign({}, answer.body.session, {id: 'given-setup'})})}) : answer; };
    const own = await fpSession(optedOut({svc, before: async loaded => { await giveHints(loaded); tick(loaded); }}));
    const opened = held(own);
    check(opened.join() === 'earlier-setup,given-setup,t1' && posts(own, '/evidence').length === 0, 'the search has a record of its own: ' + opened);
    await toGlass(own);
    check(deleted(own).join() === '/v1/identify/t1' && held(own).join() === 'earlier-setup,given-setup', 'and only that one goes: ' + deleted(own) + ' ' + held(own));
    for (const [lang, words, row] of [['en-US', 'The photos and hints you gave it are gone too', 'Get help'], ['de-DE', 'Die Fotos und Angaben dazu sind auch weg', 'Hilfe holen']]) {
      const joined = await fpSession(optedOut({before: holdsHints, page: {builds: BUILDS, lang}}));
      check(posts(joined, '/evidence').length > 0 && held(joined).length === 1, 'shared, the search joins that setup');
      choose(joined, true);
      await toGlass(joined);
      check(deleted(joined).length === 1 && held(joined).length === 0 && joined.$('banner').textContent.includes(words), lang + ': ' + deleted(joined) + ' ' + joined.$('banner').textContent);
      check(!joined.$('ssMine').textContent.includes(row), 'and My setups no longer offers it: ' + joined.$('ssMine').textContent);
      const failing = await fpSession(optedOut({before: holdsHints, svc: fpSession.service({deleteFails: true}), page: {builds: BUILDS, lang}}));
      choose(failing, true);
      await toGlass(failing);
      check(!failing.$('banner').textContent.includes(words), 'nor are they said to be gone when the deletion failed: ' + failing.$('banner').textContent);
    }
  });
  await scenario('the tick counts for the search under way: a finished one stays shared, one that began unshared goes although unticked (WEB-119)', async function whose() {
    const finished = await fpSession(optedOut({before: undefined}));
    await toGlass(finished);
    await finished.clock.advance(3000);
    choose(finished, true);
    check(deleted(await fpSession(seeded(finished.store))).length === 0, 'the board set up before the tick keeps its record');
    const nextBoard = async mutate => {
      const page = await fpSession(optedOut({before: undefined, page: {builds: BUILDS, mutate}}));
      await toGlass(page);
      await page.clock.advance(3000);
      page.click('cardBack');
      await page.clock.advance(200);
      page.$('boardList').querySelectorAll('[data-pick]').find(row => row.dataset.pick === 'esp32-4848s040c').click();
      choose(page, true);
      await page.install('new');
      page.sim.say({t: 'panel', mac: page.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'x', wifi: false});
      await confirmOnGlass(page);
      return deleted(page).length;
    };
    check(await nextBoard() === 0 && await nextBoard([[' || flow.identify.ended) return;', ') return;']]) === 1, 'also when the next board is finished with the box ticked');
    const began = await fpSession(optedOut());
    choose(began, false);
    check(deleted(await fpSession(seeded(began.store))).join() === '/v1/identify/t1', 'a search that promised to go goes');
    const helped = Object.assign({}, EARLIER, {id: 'helped', unshared: true, support: {url: 'https://x.example/s', expires: '2099-01-01T00:00:00Z'}});
    check(deleted(await fpSession(seeded(new Map([['df.identify', JSON.stringify([helped])]])))).length === 0, 'a record with a help thread stays');
    const refusing = {request: () => new Promise(() => {}), query: async () => { throw new Error('refused'); }};
    const page = await fpSession.oneGo(optedOut({page: {builds: BUILDS, locks: refusing}}));
    check(deleted(page).join() === '/v1/identify/t1', 'a browser that names no locks does not stop the deletion: ' + deleted(page));
  });
}

async function everyEnd({check, scenario}) {
  await scenario('ticked in the middle, then the screen fails or the page is closed: the record goes at the next visit (WEB-119)', async function failed() {
    for (const answer of [{state: 'reverted', reason: 'timeout'}, null]) {
      const page = await fpSession(optedOut({before: undefined}));
      choose(page, true);
      if (answer) await toGlass(page, answer);
      const next = await fpSession(seeded(page.store));
      check(deleted(next).join() === '/v1/identify/s1' && held(next).join() === EARLIER.id, (answer ? 'failed: ' : 'closed: ') + deleted(next) + ' ' + held(next));
    }
    const undone = await fpSession(optedOut({before: undefined}));
    choose(undone, true);
    choose(undone, false);
    check(deleted(await fpSession(seeded(undone.store))).length === 0, 'ticked and unticked again, a shared record stays');
  });
  await scenario('another detection deletes the unshared search before it, and an earlier visit\u2019s queued record waits while the box is ticked (WEB-119, WEB-28)', async function another() {
    const stopped = Object.assign({}, EARLIER, {id: 'stopped-search', unshared: true});
    const page = await fpSession(optedOut({before: loaded => { loaded.store.set('df.identify', JSON.stringify([stopped])); tick(loaded); }}));
    check(deleted(page).join() === '/v1/identify/stopped-search' && held(page).join() === 't1', 'the stopped one is gone, the new one stands: ' + deleted(page) + ' ' + held(page));
    const queued = await fpSession({fp: BOARD, identify: true, agree: false, svc: fpSession.service({down: 'later'}), page: {builds: BUILDS}}), rows = [...queued.idb.rows.values()];
    check(rows.length === 1, 'a shared record waits in the browser');
    const real = fpSession.service();
    let refusesAll = true;
    const next = await fpSession(optedOut({page: {builds: BUILDS, idbRows: new Map(queued.idb.rows)},
      svc: async (url, init) => { if (refusesAll && init.method === 'POST') throw new TypeError('Failed to fetch'); return real(url, init); },
      before: async loaded => { await loaded.clock.advance(3000); loaded.requests.length = 0; refusesAll = false; tick(loaded); }}));
    await next.clock.advance(300000);
    check(next.idb.rows.size === 1 && shared(next).length === 0, 'and still waits: ' + next.idb.rows.size + ' ' + shared(next));
  });
  await scenario('a delete that answers late neither loses the new record nor touches one another tab is still at (WEB-119)', async function late() {
    const old = Object.assign({}, EARLIER, {id: 'old-unshared', unshared: true}), base = fpSession.service();
    let answer = null;
    const waits = new Promise(resolve => { answer = resolve; });
    const page = await fpSession(optedOut({page: {builds: BUILDS, seedStore: {'df.identify': [old]}}, svc: async (url, init) => { if (init.method === 'DELETE' && url.endsWith(old.id)) { await waits; return {status: 503, body: {}}; } return base(url, init); }}));
    answer();
    await page.clock.advance(500);
    check(held(page).sort().join() === 'old-unshared,t1', 'both are still listed: ' + held(page));
    const names = [], locks = {request: name => { names.push(name); return new Promise(() => {}); }, query: async () => ({held: names.map(name => ({name}))})};
    const first = await fpSession(optedOut({page: {builds: BUILDS, locks}})), second = seeded(first.store);
    second.page.locks = locks;
    check(deleted(await fpSession(second)).length === 0, 'a second tab leaves the search under way alone');
    names.length = 0;   // the first tab is closed
    check(deleted(await fpSession(second)).join() === '/v1/identify/t1', 'and deletes it once that tab is gone');
  });
  await scenario('an unknown board is not said to be kept when the box is ticked, in both languages (WEB-119)', async function notKept() {
    const KEEPS = /90 (days|Tage)|is kept|we keep|behalten wir|bleibt?, damit/, GOES = /is deleted again|wieder gelöscht/;
    for (const lang of ['en-US', 'de-DE']) for (const reply of [null, ...['epaper', 'no-driver', 'not-in-catalogue'].map(blocked => ({not_recognised: true, finding: {blocked, name: 'X'}}))]) {
      const svc = reply ? unknownBoard(reply) : fpSession.service({candidates: [], steps: [{kind: 'none', commands: [], why: ''}]});
      const ticked = await fpSession(optedOut({agree: false, svc, page: {builds: BUILDS, lang}})), said = ticked.cardSeen().body;
      check(GOES.test(said) && !KEEPS.test(said), lang + ' ' + (reply ? reply.finding.blocked : 'not found') + ': ' + said.slice(0, 180));
      const usual = await fpSession({fp: BOARD, identify: true, agree: false, svc, page: {builds: BUILDS, lang}});
      check(KEEPS.test(usual.cardSeen().body), 'unticked it says what is kept: ' + usual.cardSeen().body.slice(0, 120));
    }
  });
}

module.exports = async function optOutScenarios({check, scenario}) {
  await bothCards({check, scenario});
  await keptOnPurpose({check, scenario});
  await everyEnd({check, scenario});
  await whenTicked({check, scenario});
  await scenario('ticked before Detect my board: the first request says so, nothing else is sent to keep, and the record goes when the screen is confirmed (WEB-119)', async function whole() {
    const page = await fpSession.oneGo(optedOut());
    const first = page.requests.find(request => request.method === 'POST');
    check(first.url === API + '/v1/setups' && body(first).share === false && body(first).fingerprint.t === 'fp', 'the fingerprint and the choice leave together: ' + first.url + ' ' + first.body.slice(0, 60));
    check(shared(page).length === 0, 'no log, outcome or report, and no request that shares: ' + shared(page).join('; '));
    check(page.idb.rows.size === 0, 'nothing waits in the browser to be sent later');
    check(deleted(page).join() === '/v1/identify/t1' && held(page).join() === EARLIER.id, 'this record is deleted, an earlier shared one is not: ' + deleted(page) + ' ' + held(page));
    check(page.$('banner').textContent.includes("Deleted this setup's record"), 'the person is told: ' + page.$('banner').textContent);
  });

  await scenario('the detection card says what an unshared search sends and when it is deleted, in both languages (WEB-119)', async function words() {
    for (const [lang, sends, keeps] of [['en-US', 'this page deletes them after the test, or on your next visit', 'You ticked not to share'], ['de-DE', 'diese Seite löscht sie nach dem Test oder bei deinem nächsten Besuch', 'Du möchtest nicht teilen']]) {
      const page = await fpSession(optedOut({page: {builds: BUILDS, lang}}));
      check(page.$('detectNote').textContent.includes(sends) && page.$('detectHow').textContent.startsWith(keeps), lang + ': ' + page.$('detectNote').textContent);
      const usual = await fpSession({fp: BOARD, identify: true, page: {builds: BUILDS, lang}});
      check(!usual.$('detectNote').textContent.includes(sends), lang + ': an unticked box keeps the usual sentence');
    }
  });

  await scenario('a refused or lost first request is never sent again as a shared one, and Again asks in the same way (WEB-119)', async function refused() {
    const no = await fpSession(optedOut({svc: refusing('/v1/setups', () => ({status: 422, body: {code: 'setup-request-invalid'}}))}));
    check(shared(no).length === 0 && no.idb.rows.size === 0 && no.step().includes('fpLoopDown'), 'refused: nothing sent to share, nothing queued, and the card says no answer came: ' + shared(no));
    let down = true;
    const base = fpSession.service();
    const page = await fpSession(optedOut({agree: false, svc: async (url, init) => { if (down && url === API + '/v1/setups') throw new TypeError('Failed to fetch'); return base(url, init); }}));
    check(page.step().includes('fpLoopDown') && page.idb.rows.size === 0, 'lost: the card says so and nothing is queued');
    down = false;
    page.click('fpAgain');
    await page.clock.advance(3000);
    check(posts(page, '/candidates').length > 0 && shared(page).length === 0, 'Again goes on, still unshared: ' + posts(page, '/candidates').length + ' ' + shared(page));
  });

  await scenario('each candidates request of an unshared search repeats what the service does not keep (WEB-119)', async function repeats() {
    const page = await fpSession(optedOut({agree: false, svc: fpSession.service({candidates: [require('./test_page_fp').STRONG], steps: [{kind: 'scan', commands: ['i2cscan 4 15'], why: 'x'}]}), steps: require('./pageharness').probeSteps()}));
    const asked = posts(page, '/candidates').map(body);
    check(asked.length >= 2 && asked[0].probe.every((line, index) => JSON.stringify(line) === JSON.stringify(asked[1].probe[index])) && asked[1].probe.some(line => line.t === 'i2cscan'),
          'the second request holds the first one’s lines and the scan: ' + asked.map(request => (request.probe || []).length).join());
    const {STRONG} = require('./test_page_fp'), base = fpSession.service({candidates: [STRONG, Object.assign({}, STRONG, {board: 'second'})], steps: []});
    let round = 0;
    const declined = await fpSession(optedOut({agree: false, steps: require('./pageharness').probeSteps(), svc: async (url, init) => {
      const answer = await base(url, init);
      if (url.endsWith('/candidates') && ++round === 2) answer.body.step = {kind: 'scan', commands: ['i2cscan 4 15'], why: 'x'};
      return answer;
    }}));
    declined.click('fpNo');
    await declined.clock.advance(3000);
    const attempts = posts(declined, '/candidates').map(request => (body(request).attempts || []).length);
    check(attempts.join() === '0,1,0', 'a declined board is told once while another stands: ' + attempts.join());
    const cut = await fpSession(optedOut({agree: false, svc: fpSession.service({candidates: [require('./test_page_fp').STRONG], steps: [{kind: 'scan', commands: ['i2cscan 4 15'], why: 'x'}]}), steps: require('./pageharness').probeSteps(), page: {builds: BUILDS, mutate: [['REQUEST_LINES = 600', 'REQUEST_LINES = 2']]}}));
    const last = posts(cut, '/candidates').map(body).pop();
    check(last.probe.length === 2, 'a request holds the newest lines up to its limit: ' + last.probe.length);
  });

  await scenario('a search left standing is deleted on the next load, and a delete that fails is said (WEB-119)', async function left() {
    const page = await fpSession(optedOut());
    check(held(page).includes('t1') && deleted(page).length === 0, 'the search is still open');
    const next = await fpSession(seeded(page.store));
    check(deleted(next).join() === '/v1/identify/t1' && held(next).join() === EARLIER.id, 'the next load deletes it alone: ' + deleted(next));
    const failing = await fpSession.oneGo(optedOut({svc: fpSession.service({deleteFails: true})}));
    check(failing.$('banner').textContent.includes('could not be deleted; this page retries on each visit') && held(failing).includes('t1'), 'said, and kept to try again: ' + failing.$('banner').textContent);
  });

  await scenario('ticked in the middle of a search: no report from there on, and the record goes at the end (WEB-119)', async function midway() {
    const page = await fpSession(optedOut({before: undefined}));
    const before = page.requests.length;
    choose(page, true);
    page.click('fpUse');
    await page.clock.advance(10);
    page.sim.mode = 'panel';
    await page.install('new');
    page.sim.say({t: 'panel', mac: page.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: BOARD.id || 'x', wifi: false});
    await confirmOnGlass(page);
    check(shared({requests: page.requests.slice(before)}).length === 0, 'nothing more to keep: ' + shared({requests: page.requests.slice(before)}));
    check(deleted(page).join() === '/v1/identify/s1', 'the record that began as shared is deleted: ' + deleted(page));
  });

  await scenario('mutation: a first request without the choice is caught (WEB-119)', async function mutation() {
    const page = await fpSession.oneGo(optedOut({page: {builds: BUILDS, mutate: [['answers: body.answers, share: false}', 'answers: body.answers}']]}}));
    check(shared(page).length > 0, 'the check above fails on it: ' + shared(page).join('; '));
  });
};

if (require.main === module) {
  let fails = 0;
  const check = (ok, what) => { if (!ok) fails++; console.log((ok ? '  ok    ' : '  FAIL  ') + what); };
  const scenario = async (name, run) => { console.log(name); try { await run(); } catch (error) { fails++; console.log('  THREW ' + (error && error.stack || error)); } };
  module.exports({check, scenario}).then(() => { console.log(fails ? fails + ' failed' : 'all passed'); process.exit(fails ? 1 : 0); });
}
