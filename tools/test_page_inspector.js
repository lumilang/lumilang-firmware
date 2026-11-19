// @req WEB-56
// The debug build's inspector: one timeline in order, secrets masked everywhere they could show, filters, a capped ring buffer, and none of it in the
// published page. The 400 px layout is checked in a browser by tools/inspector_layout.js, which CI cannot run (its image has no browser).

'use strict';
const {loadSettled, generatePage} = require('./pageharness');
const {makeInspector, inspectorMask, INSPECTOR_LIMIT} = require('./inspector');

const DEBUG = {debug: true};
const PLANTED = ['PW-PLANTED', 'TOKEN-PLANTED', 'BEARER-PLANTED', 'RESP-TOKEN-PLANTED', '7C:DF:A1:00:48:48', 'AA:BB:CC:DD:EE:01', '10.20.30.40', '192.168.7.9', '10.0.0.7'];
const MARKERS = ['makeInspector', 'dbg.event', 'dbgDock', '@dbg', 'inspectorMask', 'INSPECTOR_'];
const decode = text => text.replaceAll('&quot;', '"').replaceAll('&lt;', '<').replaceAll('&gt;', '>').replaceAll('&amp;', '&');
const ROW = new RegExp('<div class="dbgRow" data-id="(\\d+)" data-source="(\\w+)" data-level="(\\w+)"><span class="dbgT">\\+(\\d+)</span><span class="dbgD">\\+(\\d+)</span><span class="dbgS">\\w+</span><span class="dbgK">([^<]*)</span><span class="dbgX">([^<]*)</span>', 'g');
const rowsOf = page => [...page.$('dbgRows').innerHTML.matchAll(ROW)].map(match => ({id: Number(match[1]), source: match[2], level: match[3], at: Number(match[4]), delta: Number(match[5]), kind: decode(match[6]), text: decode(match[7])}));
const leaks = text => PLANTED.filter(secret => text.includes(secret));
const leakedMarkers = html => MARKERS.filter(marker => html.includes(marker));
const downloaded = (page, button) => {
  const before = new Set(page.blobs.keys());
  page.$(button).click();
  return [...page.blobs].filter(([url]) => !before.has(url)).map(([, blob]) => blob.parts.join('')).join('');
};

async function timelineScenario({check}) {
  const page = await loadSettled({probe: {mode: 'boot-report'}, env: DEBUG});
  page.$('dbgToggle').click();
  await page.clock.advance(2000);
  await page.attach();
  await page.clock.advance(200);
  page.sim.say({t: 'stage', name: 'silicon', doing: 'reading'});
  page.sim.say({t: 'hello', fwk: 'probe', build: 'abcd1234'});
  await page.clock.advance(200);
  const rows = rowsOf(page), sources = new Set(rows.map(row => row.source));
  check(['rx', 'tx', 'state', 'api'].every(source => sources.has(source)), 'rx, tx, state and api all appear: ' + [...sources]);
  const heard = rows.filter(row => row.source === 'rx').map(row => row.text);
  const said = page.sim.emitted.map(line => inspectorMask(line).slice(0, 600));
  let from = 0;
  const inOrder = heard.every(line => (from = said.indexOf(line, from) + 1) > 0);
  check(heard.length >= 3 && inOrder, 'the lines the probe said are there in its order: ' + heard.length + ' of ' + said.length);
  check(rows.every((row, index) => index === 0 || (row.at >= rows[index - 1].at && row.id > rows[index - 1].id)), 'times and ids only rise');
  check(rows.every((row, index) => index === 0 || row.delta === row.at - rows[index - 1].at), 'each delta is the gap to the row before');
  check(rows.some(row => row.source === 'tx' && row.text.startsWith('!sync') ), 'the handshake the page sent is a tx row');
  check(rows.some(row => row.source === 'api' && row.text.includes('"path":"/v1/boards') && row.text.includes('"status":200') && new RegExp('"ms":\\d+').test(row.text)), 'a service call shows method, path, status and duration');
  check(['page: ', 'link: live', 'probe: probe abcd1234'].every(part => page.$('dbgState').textContent.includes(part)),
    'the header names the page, link and probe build: ' + page.$('dbgState').textContent);
  const hello = rows.find(row => row.source === 'rx' && row.text.includes('"t":"hello"'));
  page.$('dbgRows').onclick({target: {dataset: {id: String(hello.id)}}});
  check(page.$('dbgDetail').textContent.includes('"t": "hello"') && page.$('dbgDetail').textContent.includes('bytes (first 256'), 'a click shows the pretty JSON and the bytes');
}

// @req WEB-93 - text selected in the timeline stays where it is while rows arrive, and the rows are drawn once the selection ends.
async function selectionScenario({check}) {
  const run = async mutate => {
    const page = await loadSettled({probe: {mode: 'boot-report'}, env: DEBUG, mutate});
    page.$('dbgToggle').click();
    await page.attach();
    await page.clock.advance(300);
    const before = page.$('dbgRows').innerHTML;
    page.win.getSelection().selectAllChildren(page.$('dbgRows'));
    page.sim.say({t: 'stage', name: 'silicon', doing: 'a later row'});
    await page.clock.advance(300);
    const held = page.$('dbgRows').innerHTML === before;
    page.win.getSelection().isCollapsed = true;
    page.win.getSelection().anchorNode = null;
    page.document.fire('selectionchange');
    return {held, drawn: page.$('dbgRows').innerHTML.includes('a later row')};
  };
  const kept = await run();
  check(kept.held && kept.drawn, 'a selection held in the timeline keeps its rows, and the new ones are drawn when it ends: ' + JSON.stringify(kept));
  check(!(await run([['    if (holding()) { late = true; return; }\n', '']])).held, 'mutation: a timeline redrawn over a selection is caught');
}

async function secretsScenario({check}) {
  const page = await loadSettled({probe: {mode: 'boot-report'}, env: DEBUG});
  page.$('dbgToggle').click();
  await page.attach();
  await page.clock.advance(300);
  page.$('typed').value = 'login token=TOKEN-PLANTED pass=PW-PLANTED on 7C:DF:A1:00:48:48 at 10.20.30.40 Authorization: Bearer BEARER-PLANTED';
  page.$('send').click();
  page.sim.say({t: 'wifi', pass: 'PW-PLANTED', ip: '192.168.7.9', mac: 'AA:BB:CC:DD:EE:01', token: 'TOKEN-PLANTED'});
  await page.clock.advance(300);
  const shown = rowsOf(page);
  for (const row of shown) page.$('dbgRows').onclick({target: {dataset: {id: String(row.id)}}}), shown.details = (shown.details || '') + page.$('dbgDetail').textContent;
  page.$('dbgCopy').click();
  const everything = [page.$('dbgDock').innerHTML, page.$('dbgRows').innerHTML, page.$('dbgState').textContent, shown.details, downloaded(page, 'dbgLog'), downloaded(page, 'dbgJsonl'), page.copied().join('')].join('\n');
  check(leaks(everything).length === 0, 'nothing planted shows: ' + leaks(everything));
  check(everything.includes('[mac]') && everything.includes('[ip]') && everything.includes('***'), 'the masks are there, so the scan could have failed');
}

async function downloadsScenario({check}) {
  const page = await loadSettled({probe: {mode: 'boot-report'}, env: DEBUG});
  page.$('dbgToggle').click();
  await page.attach();
  await page.clock.advance(300);
  const log = downloaded(page, 'dbgLog').trim().split('\n'), jsonl = downloaded(page, 'dbgJsonl').trim().split('\n').map(line => JSON.parse(line));
  check(log.length === jsonl.length && log.length > 3, 'one line per row in both: ' + log.length + ' ' + jsonl.length);
  check(log.every(line => /^\+\d+ /.test(line)) && log.some(line => /^\+\d+ > /.test(line)), 'lines are "+ms text", a sent line behind "> "');
  check(jsonl.every((entry, index) => index === 0 || entry.t >= jsonl[index - 1].t) && jsonl.every(entry => entry.src && entry.kind && entry.level), 'jsonl entries carry time, source, kind and level');
}

async function filtersScenario({check}) {
  const session = new Map();
  let page = await loadSettled({probe: {mode: 'boot-report'}, env: DEBUG, session});
  check(page.$('dbgDock').dataset.open === '0', 'closed on first load');
  page.$('dbgToggle').click();
  await page.attach();
  page.sim.say({t: 'err', msg: 'planted refusal', cmd: 'x'});
  await page.clock.advance(300);
  const all = rowsOf(page);
  page.$('dbgSource_tx').checked = false; page.$('dbgSource_tx').onchange();
  check(rowsOf(page).length < all.length && rowsOf(page).every(row => row.source !== 'tx'), 'unticking tx hides the sent lines');
  page.$('dbgSource_tx').checked = true; page.$('dbgSource_tx').onchange();
  page.$('dbgLevel').value = 'warn'; page.$('dbgLevel').onchange();
  check(rowsOf(page).length > 0 && rowsOf(page).every(row => row.level !== 'info') && rowsOf(page).some(row => /planted refusal/.test(row.text)), 'warn and above keeps the board refusal');
  page.$('dbgLevel').value = 'info'; page.$('dbgLevel').onchange();
  page.$('dbgSearch').value = 'PLANTED REFUSAL'; page.$('dbgSearch').oninput();
  check(rowsOf(page).length === 1, 'search is case-insensitive: ' + rowsOf(page).length);
  page = await loadSettled({probe: {mode: 'boot-report'}, env: DEBUG, session});
  check(page.$('dbgDock').dataset.open === '1', 'a reload in the same tab keeps it open');
}

async function ringBufferScenario({check}) {
  let time = 1000;
  const inspector = makeInspector({now: () => time, store: {getItem() { throw new Error('blocked'); }, setItem() { throw new Error('blocked'); }}, setTimeout: run => run(), doc: null});
  for (let count = 0; count < INSPECTOR_LIMIT + 100; count++) { time += 2; inspector.event('rx', 'line', 'line ' + count); }
  const kept = inspector.entries();
  check(INSPECTOR_LIMIT === 5000 && kept.length === 5000 && kept[0].text === 'line 100' && kept[4999].text === 'line 5099', 'the newest 5000 stay: ' + kept.length + ' ' + kept[0].text);
  check(kept[4999].at === 2 * 5100 && kept[4999].delta === 2, 'times count from load');
  inspector.setOpen(true);
  check(inspector.isOpen(), 'blocked storage does not stop the dock');
}

async function serviceCallsScenario({check}) {
  let time = 0;
  const inspector = makeInspector({now: () => time, store: new Map(), setTimeout: run => run(), doc: null});
  const reply = {status: 401, headers: {get: () => 'application/json'}, clone: () => ({text: async () => '{"token":"RESP-TOKEN-PLANTED","ip":"10.0.0.7"}'})};
  const fetched = inspector.wrapFetch(async () => { time += 250; return reply; });
  await fetched('https://api.example.test/v1/identify?token=TOKEN-PLANTED', {method: 'POST', headers: {Authorization: 'Bearer BEARER-PLANTED'}, body: JSON.stringify({password: 'PW-PLANTED', mac: '7C:DF:A1:00:48:48'})});
  await new Promise(resolve => setImmediate(resolve));
  const [entry] = inspector.entries();
  const call = JSON.parse(entry.text);
  check(call.method === 'POST' && call.path.startsWith('/v1/identify') && call.status === 401 && call.ms === 250 && entry.level === 'warn', 'the call line: ' + entry.text);
  check(leaks(entry.text + inspector.logText() + inspector.jsonLinesText()).length === 0 && entry.text.includes('"response"'), 'masked in the request and the reply: ' + leaks(entry.text));
  const firmware = {status: 200, headers: {get: () => 'application/octet-stream'}, clone: () => { throw new Error('a firmware part was copied'); }};
  await inspector.wrapFetch(async () => firmware)('firmware/part.bin');
  check(inspector.entries().length === 2, 'a firmware part is logged and not copied');
  const failing = makeInspector({now: () => time, store: new Map(), setTimeout: run => run(), doc: null});
  await failing.wrapFetch(async () => { throw new TypeError('Failed to fetch'); })('https://api.example.test/v1/x').catch(() => {});
  check(failing.entries()[0].level === 'error' && failing.entries()[0].kind === 'error', 'a refused fetch is an error row');
}

async function publishedScenario({check}) {
  const debugBuild = generatePage(undefined, 'index.html', null, DEBUG);
  check(leakedMarkers(debugBuild).length === MARKERS.length, 'the debug build holds every marker, so the scan can see them: ' + leakedMarkers(debugBuild));
  for (const name of ['index.html', 'install.html']) {
    const published = generatePage(undefined, name);
    check(leakedMarkers(published).length === 0 && !published.includes('Inspector'), name + ' is clean: ' + leakedMarkers(published));
    check(leakedMarkers(published + '\n// dbg.event(1)').join() === 'dbg.event' , 'a leaked call in ' + name + ' is caught');
  }
}

module.exports = async function inspectorScenarios({check, scenario}) {
  await scenario('the timeline lists serial lines, sent lines, states and service calls in order with their times (WEB-56)', () => timelineScenario({check}));
  await scenario('text selected in the timeline is not redrawn away (WEB-93)', () => selectionScenario({check}));
  await scenario('a password, token, Authorization value, MAC and IP never show in the dock, a copy or a download (WEB-56)', () => secretsScenario({check}));
  await scenario('the log and jsonl downloads keep the order and the debug log format (WEB-56)', () => downloadsScenario({check}));
  await scenario('filters by source, level and text, and the open state survives a reload (WEB-56)', () => filtersScenario({check}));
  await scenario('the ring buffer holds 5000 entries, drops the oldest and survives blocked storage (WEB-56)', () => ringBufferScenario({check}));
  await scenario('service calls log method, path, status and duration with every secret masked, also in the reply (WEB-56)', () => serviceCallsScenario({check}));
  await scenario('the published pages hold none of the inspector, and the scan fails on a planted marker (WEB-56)', () => publishedScenario({check}));
};
