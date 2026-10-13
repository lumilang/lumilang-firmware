#!/usr/bin/env node
// @req WEB-16
// @req WEB-30
// @req WEB-33
// @req WEB-35
//
// The owner install page (install.html) against a panel that is not there:
// an install link from Home Assistant, the typed flow without one, and every
// way either goes wrong.
//
//     node tools/test_install_page.js

'use strict';
const {loadPage, generatePage, BOARDS_FIXTURE, API} = require('./pageharness');
const {PanelSim} = require('./panelsim');

let fails = 0, checks = 0;
function check(ok, what) {
  checks++;
  if (!ok) { console.log('  FAIL  ' + what); fails++; }
}
async function scenario(name, fn) {
  process.stdout.write(name + '\n');
  try { await fn(); } catch (e) { fails++; console.log('  THREW ' + (e && e.stack || e)); }
}

const WIFI_PW = 'wifi pw 1', BROKER_PW = 'broker pw 2', LINK_PW = 'minted-by-ha-3', CLAIM = 'q8Jd0-4a_Xw2mLp7VbN3sQ';
const SECRETS = [WIFI_PW, BROKER_PW, LINK_PW, CLAIM];

// An install link as lumilang-ha makes one (its docs/api.md section 2):
// base64url JSON in the fragment.
const MQTT = {uri: 'mqtt://192.168.1.10:1883', id: 'df-3fa9c1d2', pass: LINK_PW, cn: null};
function link(over = {}) {
  const t = Object.assign({v: 1, exp: 4102444800, id: 'df-3fa9c1d2', name: 'Kitchen panel',
                           board: 'dlc35010r', design: 'Kitchen', claim: CLAIM, mqtt: MQTT}, over);
  return '#t=' + Buffer.from(JSON.stringify(t)).toString('base64url');
}

// Real turns for the fetches' promises, then the virtual clock past the search's pause.
const settle = async P => { for (let turn = 0; turn < 3; turn++) { await new Promise(resolve => setImmediate(resolve)); await P.clock.advance(300); } };

async function page(panel = {}, extra = {}) {
  const P = loadPage(Object.assign({page: 'install.html', makeSim: c => new PanelSim(c, panel)}, extra));
  P.said = [];
  const el = P.$('now'), d = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(el), 'textContent');
  Object.defineProperty(el, 'textContent', {get: () => d.get.call(el),
                                            set: v => { P.said.push(v); d.set.call(el, v); }});
  // Press the listed network a person would read as `name`.
  P.pickNet = name => {
    const rows = [...P.$('aps').innerHTML.matchAll(/id="ap_(\d+)"[^>]*>(?:<span class="bars"[\s\S]*?<\/span>)?<span class="name">([^<]*)<\/span>/g)];
    const hit = rows.find(r => r[2] === name);
    if (hit) P.$('ap_' + hit[1]).click();
    return !!hit;
  };
  await P.ready;
  await settle(P);   // the board list arrives from the service
  return P;
}
const shown = P => ['banner', 'fromText', 'expectName', 'identifyText', 'mismatchText', 'aps', 'wifiErr',
  'haLinkText', 'kept', 'now', 'glassTitle', 'glassSub', 'doneHint', 'log']
  .map(id => P.$(id).textContent + ' ' + P.$(id).innerHTML).join('\n');
const leaks = (P, secrets = SECRETS) => secrets.filter(x =>
  shown(P).includes(x) || [...P.store.values()].some(v => v.includes(x)) || String(P.win.url || '').includes(x));
const hidden = (P, id) => P.$(id).hidden === true;

// Scenarios run in the order they are declared.
const SCENARIOS = [];
const def = (name, fn) => SCENARIOS.push([name, fn]);

// @req WEB-30 @req HW-73: the owner's opt-out verbatim, the glass's verdict, and the report it leaves.
const SHARE = 'During screen setup working configurations are shared so other can benefit from them, by checking this box I ' +
  'declare that I do not want to assist by automatically sharing my screen configuration (no personal data is attached)';
function served() {
  const posts = [];
  const service = async (url, init) => {
    posts.push({url, body: init.body});
    return url === API + '/v1/screen-reports' ? {status: 201, body: {experimental: true}} : {status: 404, body: {}};
  };
  return {posts, extra: {env: {DF_SETUP_API: API}, service}};
}

def('the opt-out box carries the owner’s words verbatim and starts unticked (WEB-30)', async () => {
  const installing = await page({}, {hash: link()}), html = generatePage(undefined, 'install.html');
  check(html.includes('<input type="checkbox" id="shareOff" style="width:auto"> ' + SHARE + '</label>'), 'the label, word for word');
  check(installing.$('shareOff').checked !== true, 'unticked: sharing is on by default');
});

def('a fresh board restarts into its screen’s question, goes on once kept, and its report is posted and acknowledged', async () => {
  const service = served(), installing = await page({wpass: WIFI_PW}, Object.assign({hash: link()}, service.extra));
  await installing.install('install');
  await installing.clock.advance(1000);
  check(/Touch each square/.test(installing.$('identifyText').textContent) && !hidden(installing, 's_identify'),
        'the page says what the glass asks: ' + installing.$('identifyText').textContent);
  await installing.clock.advance(8000);
  check(!hidden(installing, 's_wifi'), 'kept: on to Wi-Fi');
  const posted = service.posts.filter(request => request.url === API + '/v1/screen-reports');
  check(posted.length === 1 && JSON.parse(posted[0].body).client.kind === 'page', 'one report posted, as the page');
  check(installing.sim.sent.includes('screen ack ' + '5c'.repeat(16)), 'and acknowledged to the panel');
});

def('reverted on the glass: the page says so, names the corners, and goes no further', async () => {
  const installing = await page({glass: 'reverted'}, {hash: link()});
  await installing.install('install');
  await installing.clock.advance(6000);
  check(/did not confirm this setup \(corners not reached: bottom-left\)/.test(installing.$('banner').innerHTML), 'said: ' + installing.$('banner').innerHTML);
  check(hidden(installing, 's_wifi'), 'and no Wi-Fi step');
});

def('a test the glass did not conclude is reported after the revert, unless the box was ticked before it', async () => {
  for (const tick of [false, true]) {
    const service = served(), installing = await page({glass: 'reverted'}, Object.assign({hash: link()}, service.extra));
    installing.$('shareOff').checked = tick;
    await installing.install('install');
    await installing.clock.advance(9000);
    check(installing.sim.sent.includes('screen'), 'the page asks the reverted panel for its report');
    installing.sim.say({t: 'screen', report: {schema: 'screen/1', id: 'cd'.repeat(16), config: 'id=dlc35010r w=480 h=320',
      result: {ok: false, input: 'touch', reason: 'timeout', unreached: ['bottom-left'], seconds: 30}, source: 'serial', dropped: 0,
      record: null, client: {kind: 'page'}}});
    await installing.clock.advance(100);
    const posted = service.posts.filter(request => request.url === API + '/v1/screen-reports').length;
    check(posted === (tick ? 0 : 1), (tick ? 'ticked: nothing posted' : 'default: the failure is posted') + ' (' + posted + ')');
  }
});

def('a board without touch or keys: the digits typed here keep it', async () => {
  const installing = await page({input: 'digits'}, {hash: link()});
  await installing.install('install');
  await installing.clock.advance(1000);
  check(!hidden(installing, 'confirmDigits') && /Type the two digits/.test(installing.$('identifyText').textContent), 'asks for the digits');
  installing.$('digits').value = '42';
  installing.click('digitsGo');
  await installing.clock.advance(6000);
  check(installing.sim.sent.includes('screen confirm 42') && !hidden(installing, 's_wifi'), 'sent, kept, on to Wi-Fi');
});

def('ticked: share=0 rides on the setup line, a set-up board is told, and nothing is posted', async () => {
  const service = served(), installing = await page({}, Object.assign({hash: link()}, service.extra));
  installing.$('shareOff').checked = true;
  await installing.install('install');
  await installing.clock.advance(12000);
  check(installing.sim.sent.some(line => line.startsWith('setup ') && line.split(' ').includes('share=0')), 'the setup line says share=0');
  check(!service.posts.some(request => request.url.endsWith('/v1/screen-reports')) && !installing.sim.sent.some(line => line.startsWith('screen ack')), 'no report posted');
  const configured = await page({cfg: 'stored'}, {hash: link()});
  configured.$('shareOff').checked = true;
  await configured.install('install');
  await configured.clock.advance(6000);
  check(configured.sim.sent.includes('screen share 0'), 'a panel already set up is told by `screen share 0`');
});

def('an install link: only the Wi-Fi password is typed', async () => {
  const P = await page({wpass: WIFI_PW}, {hash: link()});
  check(P.win.url === '/cvsfl/install.html', 'the link is taken out of the address bar at once: ' + P.win.url);
  check(!hidden(P, 'from') && /installing “Kitchen panel” with your design “Kitchen”/.test(P.$('fromText').textContent),
        'the page says where it came from: ' + P.$('fromText').textContent);
  check(/Expecting: .*CrowPanel/.test(P.$('expectName').textContent) && hidden(P, 'pick'),
        'the design\'s board is expected, no picker: ' + P.$('expectName').textContent);
  check(P.$('installBtn').getAttribute('manifest') === 'install-dlc35010r.json', 'and its manifest is the one installed');
  await P.install('install');
  await P.clock.advance(12000);
  check(P.sim.sent.some(l => l.startsWith('setup mac=C0:4E:30:00:8B:00 id=dlc35010r')), 'a fresh board gets its description');
  check(P.sim.sent.includes('wifi scan'), 'the panel is asked which networks it hears');
  check(!hidden(P, 's_wifi') && hidden(P, 's_install'), 'one step at a time: Wi-Fi now');
  const list = P.$('aps').innerHTML;
  check(list.indexOf('Home Net') < list.indexOf('Café') && list.indexOf('Café') < list.indexOf('Cellar'),
        'strongest first, names decoded: ' + list.replace(/<[^>]+>/g, ' ').replace(/\s+/g, ' '));
  check(P.pickNet('Home Net'), 'a network is picked from the list');
  check(!hidden(P, 'pw') && hidden(P, 'other'), 'a secured network asks for its password, nothing else');
  P.$('wpass').value = WIFI_PW;
  P.$('wifiGo').click();
  await P.clock.advance(15000);
  check(P.sim.keep.uri === 'mqtt://192.168.1.10:1883' && P.sim.keep.id === 'df-3fa9c1d2' &&
        P.sim.keep.pass === LINK_PW && P.sim.secrets.has('pass'),
        'the link\'s settings reach mqtt-link\'s keep, the password as a secret: ' + JSON.stringify(P.sim.keep));
  check(P.sim.sent.some(l => l === 'wifi Home%20Net ' + WIFI_PW), 'the listed word joins as it is');
  check(P.sim.keep.claim === CLAIM && P.sim.secrets.has('claim'), 'the link\'s claim is kept as a secret');
  const order = P.sim.sent.filter(l => /^keep (set|secret) /.test(l)).map(l => l.split(' ')[3]);
  check(order.indexOf('claim') >= 0 && order.indexOf('claim') < order.indexOf('uri') && order[order.length - 1] === 'uri',
        'before the uri, which stays last: ' + JSON.stringify(order));
  for (const w of ['Waiting for the panel to say who it is, up to 20 s', 'Storing the settings, up to 5 s',
                   'Joining Home Net, up to 60 s', 'Connecting to Home Assistant, up to 30 s']) {
    check(P.said.includes(w), 'the wait is named with its bound: ' + w);
  }
  check(!hidden(P, 's_done') && P.$('glassTitle').textContent === 'Kitchen', 'done, showing the design\'s name');
  check(/Home Assistant adds “Kitchen panel” by itself and shows “Kitchen”/.test(P.$('doneHint').innerHTML),
        P.$('doneHint').innerHTML);
  check(leaks(P).length === 0, 'no password in the page, the log, the saved state or the URL: ' + leaks(P));
  const saved = P.store.get('LumiLang:install') || '';
  check(!/df-3fa9c1d2|192\.168\.1\.10/.test(saved), 'nothing from the link is remembered: ' + saved);
  check(!/192\.168\.1\.10|df-3fa9c1d2/.test(['fromText', 'haLinkText', 'doneHint', 'banner', 'glassSub']
        .map(id => P.$(id).textContent + P.$(id).innerHTML).join(' ')),
        'the link\'s broker and id are not on the page');
});

def('a reload of the tab keeps the link until the panel is on Home Assistant', async () => {
  const session = new Map();
  await page({}, {hash: link(), session});
  const P = await page({wpass: WIFI_PW}, {session});
  check(!hidden(P, 'from') && /Kitchen panel/.test(P.$('fromText').textContent), 'reloaded without #t=, the link is back');
  await P.install('install');
  await P.clock.advance(12000);
  P.pickNet('Home Net');
  P.$('wpass').value = WIFI_PW;
  P.$('wifiGo').click();
  await P.clock.advance(15000);
  check(!hidden(P, 's_done') && session.size === 0, 'done, and the tab no longer holds it');
});

def('a failed step always offers a retry', async () => {
  const P = await page({wpass: WIFI_PW, refuse: 'not authorized'}, {hash: link()});
  await P.install('install');
  await P.clock.advance(12000);
  P.pickNet('Home Net');
  P.$('wpass').value = WIFI_PW;
  P.$('wifiGo').click();
  await P.clock.advance(15000);
  check(!hidden(P, 'go') && P.$('go').textContent === 'Try again', 'Try again is shown on the link flow too');
});

def('an expired link says so and leaves the typed flow', async () => {
  const P = await page({}, {hash: link({exp: 1000})});
  check(/This install link has expired\. Make a new one in Home Assistant: Displays, then Install a panel/
        .test(P.$('banner').innerHTML), P.$('banner').innerHTML);
  check(hidden(P, 'from') && !hidden(P, 'pick'), 'no link: the board is picked');
  check(P.win.url === '/cvsfl/install.html', 'and the dead link is out of the address bar');
});

def('a link from a newer Home Assistant', async () => {
  const P = await page({}, {hash: link({v: 2})});
  check(/from a newer Home Assistant/.test(P.$('banner').innerHTML) && hidden(P, 'from'), P.$('banner').innerHTML);
});

def('a link without a login: the broker is typed, the reserved id kept', async () => {
  const P = await page({wpass: WIFI_PW}, {hash: link({mqtt: null})});
  check(/your broker\u2019s address and password/.test(P.$('fromText').textContent), P.$('fromText').textContent);
  check(P.$('bid').value === 'df-3fa9c1d2' && P.$('bid').readOnly === true, 'the id Home Assistant reserved is kept');
  await P.install('install');
  await P.clock.advance(12000);
  P.pickNet('Home Net');
  P.$('wpass').value = WIFI_PW;
  P.$('wifiGo').click();
  check(!hidden(P, 'haOwn'), 'the broker fields are asked for');
  P.$('uri').value = 'mqtt://10.0.0.2:1883';
  P.$('bpass').value = BROKER_PW;
  P.$('go').click();
  await P.clock.advance(15000);
  check(P.sim.keep.id === 'df-3fa9c1d2' && P.sim.keep.uri === 'mqtt://10.0.0.2:1883' && P.sim.keep.pass === BROKER_PW,
        'the typed broker with the reserved id: ' + JSON.stringify(P.sim.keep));
  check(!hidden(P, 's_done') && /Home Assistant adds/.test(P.$('doneHint').innerHTML), 'and Home Assistant adopts it');
  const saved = P.store.get('LumiLang:install') || '';
  check(!/df-3fa9c1d2/.test(saved), 'the reserved id is not remembered: ' + saved);
});

def('a link whose values would break the serial line is refused', async () => {
  for (const [what, over] of [
    ['a newline in the password', {mqtt: Object.assign({}, MQTT, {pass: 'x\nkeep erase mqtt-link uri'})}],
    ['a cn longer than mqtt-link holds', {mqtt: Object.assign({}, MQTT, {cn: 'c'.repeat(64)})}],
    ['a password over the limit in bytes', {mqtt: Object.assign({}, MQTT, {pass: 'é'.repeat(48)})}]]) {
    const P = await page({}, {hash: link(over)});
    check(/can’t be read/.test(P.$('banner').innerHTML), what + ': ' + P.$('banner').innerHTML);
  }
});

def('a password with a trailing space and accents reaches the panel whole', async () => {
  const pw = 'mötörhead ', wifi = 'café au lait ';
  const P = await page({wpass: wifi}, {hash: link({mqtt: Object.assign({}, MQTT, {pass: pw})})});
  await P.install('install');
  await P.clock.advance(12000);
  P.pickNet('Home Net');
  P.$('wpass').value = wifi;
  P.$('wifiGo').click();
  await P.clock.advance(15000);
  check(P.sim.keep.pass === pw, 'the broker password is kept exactly: ' + JSON.stringify(P.sim.keep.pass));
  check(P.sim.kept.wpass === wifi, 'and the Wi-Fi password: ' + JSON.stringify(P.sim.kept.wpass));
  const Q = await page({}, {hash: link()});
  await Q.install('install');
  await Q.clock.advance(12000);
  Q.pickNet('Home Net');
  Q.$('wpass').value = 'two\nlines';
  Q.$('wifiGo').click();
  check(/no line breaks/.test(Q.$('wifiErr').textContent) && !Q.sim.sent.some(l => /^wifi (?!scan)/.test(l)),
        'a typed line break is refused before anything is sent: ' + Q.$('wifiErr').textContent);
});

def('a link without a login onto a panel that keeps its broker still writes the id and the claim', async () => {
  const P = await page({cfg: 'stored', wifi: true, broker: 'old-id'}, {hash: link({mqtt: null})});
  await P.install('install');
  await P.clock.advance(12000);
  P.pickNet('Keep the network it already has');
  P.$('wifiGo').click();
  P.$('uri').value = '';
  P.$('go').click();
  await P.clock.advance(15000);
  check(P.sim.keep.id === 'df-3fa9c1d2' && P.sim.keep.claim === CLAIM && P.sim.keep.uri === 'mqtt://10.0.0.9',
        'the reserved id and the claim are kept, the broker left alone: ' + JSON.stringify(P.sim.keep));
});

def('a link that cannot be read', async () => {
  const P = await page({}, {hash: '#t=not*base64'});
  check(/can’t be read/.test(P.$('banner').innerHTML), P.$('banner').innerHTML);
  const Q = await page({}, {hash: link({mqtt: Object.assign({}, MQTT, {uri: 'http://x'})})});
  check(/can’t be read/.test(Q.$('banner').innerHTML), 'a login that is not mqtt:// is refused: ' + Q.$('banner').innerHTML);
  const R = await page({}, {hash: link({id: 'two words'})});
  check(/can’t be read/.test(R.$('banner').innerHTML), 'a malformed id is refused');
});

def('without a link: the owner types their broker', async () => {
  const P = await page({wpass: WIFI_PW});
  await P.install('install');
  await P.clock.advance(12000);
  P.pickNet('Home Net');
  P.$('wpass').value = WIFI_PW;
  P.$('wifiGo').click();
  check(!hidden(P, 's_ha') && !hidden(P, 'haOwn') && hidden(P, 'haLink'), 'the broker fields are asked for');
  check(P.$('wifiGo').textContent === 'Next', 'Wi-Fi leads on to them');
  Object.assign(P.$('uri'), {value: 'mqtt://10.0.0.2:1883'});
  P.$('bid').value = 'kitchen';
  P.$('bpass').value = BROKER_PW;
  P.$('go').click();
  await P.clock.advance(15000);
  check(P.sim.keep.uri === 'mqtt://10.0.0.2:1883' && P.sim.keep.id === 'kitchen' && P.sim.keep.pass === BROKER_PW,
        'the typed broker is kept: ' + JSON.stringify(P.sim.keep));
  const keepLines = P.sim.sent.filter(l => l.startsWith('keep ') && !l.startsWith('keep get'));
  check(/ uri$/.test(keepLines[0]) && / uri mqtt:/.test(keepLines[keepLines.length - 1]),
        'the uri goes out first and comes back last: ' + JSON.stringify(keepLines));
  check(!hidden(P, 's_done') && P.$('doneHint').innerHTML.includes('<code>disp/kitchen/up/announce</code>'),
        'done, naming the retained announce Home Assistant discovers: ' + P.$('doneHint').innerHTML);
  const saved = JSON.parse(P.store.get('LumiLang:install') || '{}');
  check(saved.uri === 'mqtt://10.0.0.2:1883' && saved.bid === 'kitchen', 'the broker address is remembered');
  check(P.sim.sent.includes('keep erase mqtt-link claim') && !('claim' in P.sim.keep),
        'with no link, any claim left from before is erased');
  check(leaks(P).length === 0, 'no password anywhere: ' + leaks(P));
});

def('a wrong Wi-Fi password is the panel\'s reason, retried in place', async () => {
  const P = await page({wpass: WIFI_PW}, {hash: link()});
  await P.install('install');
  await P.clock.advance(12000);
  P.pickNet('Home Net');
  P.$('wpass').value = 'nope';
  P.$('wifiGo').click();
  await P.clock.advance(15000);
  check(!hidden(P, 's_wifi') && /couldn’t join “Home Net”: wrong password\. Try again/
        .test(P.$('wifiErr').textContent), 'back on Wi-Fi with the reason: ' + P.$('wifiErr').textContent);
  P.$('wpass').value = WIFI_PW;
  P.$('wifiGo').click();
  await P.clock.advance(15000);
  check(!hidden(P, 's_done'), 'the right password gets there');
});

def('a link Home Assistant no longer accepts', async () => {
  const P = await page({wpass: WIFI_PW, refuse: 'not authorized'}, {hash: link()});
  await P.install('install');
  await P.clock.advance(12000);
  P.pickNet('Home Net');
  P.$('wpass').value = WIFI_PW;
  P.$('wifiGo').click();
  await P.clock.advance(15000);
  check(/Home Assistant refused this panel: not authorized\. The install link may have been used already/
        .test(P.$('banner').innerHTML), P.$('banner').innerHTML);
});

def('a board that is not the one the design was made for', async () => {
  const P = await page({cfg: 'stored', id: 'jc3248w535'}, {hash: link()});
  P.$('skip').click();
  await P.clock.advance(4000);
  check(!hidden(P, 'mismatch') && /your design was made for a .*CrowPanel/.test(P.$('mismatchText').textContent),
        'the difference is said before anything is written: ' + P.$('mismatchText').textContent);
  check(!P.sim.sent.some(l => l.startsWith('keep ')), 'and nothing is: ' + JSON.stringify(P.sim.sent));
  P.$('goOn').click();
  await P.clock.advance(3000);
  check(!hidden(P, 's_wifi'), 'Continue carries on to Wi-Fi');
});

def('the wrong chip is refused before anything is written', async () => {
  const P = await page();
  const dlg = P.document.createElement('ewt-install-dialog');
  dlg._installState = {state: 'error', message: 'Your ESP32 board is not supported.',
                       details: {error: 'not_supported', details: 'ESP32'}};
  dlg._closeDialog = () => { P.document._dialog = null; };
  P.document._dialog = dlg;
  await P.clock.advance(400);
  check(/an ESP32, not the ESP32-S3/.test(P.$('banner').innerHTML), P.$('banner').innerHTML);
  const Q = await page({chip: 'ESP32'});
  await Q.install('install');
  await Q.clock.advance(5000);
  check(Q.sim.sent.every(l => l === 'id'), 'a panel that announces another chip is sent nothing: ' +
        JSON.stringify(Q.sim.sent));
});

def('a re-install keeps the network the panel already has', async () => {
  const P = await page({cfg: 'stored', wifi: true, broker: 'kitchen'}, {hash: link()});
  await P.install('install');
  await P.clock.advance(12000);
  check(P.pickNet('Keep the network it already has'), 'keeping the network is offered first');
  check(hidden(P, 'pw'), 'with no password to type');
  P.$('wifiGo').click();
  await P.clock.advance(15000);
  check(P.sim.sent.includes('restart') && !P.sim.sent.some(l => /^wifi (?!scan)/.test(l)),
        'the panel restarts into it, no Wi-Fi line: ' + JSON.stringify(P.sim.sent));
  check(!hidden(P, 's_done'), 'and gets there');
});

def('a panel that hears no networks', async () => {
  const P = await page({aps: [], wpass: WIFI_PW}, {hash: link()});
  await P.install('install');
  await P.clock.advance(12000);
  check(/heard no networks/.test(P.$('wifiText').textContent), P.$('wifiText').textContent);
  check(P.pickNet('Other network…') && !hidden(P, 'other'), 'the name can be typed');
  P.$('ssid').value = 'Hidden Net';
  P.$('wpass').value = WIFI_PW;
  P.$('wifiGo').click();
  await P.clock.advance(15000);
  check(P.sim.sent.some(l => l === 'wifi Hidden%20Net ' + WIFI_PW), 'a typed name goes as one escaped word');
});

const WITH_BUILTIN = {builds: ['probe-esp32.bin', 'probe-esp32s3.bin', 'panel-esp32s3.bin', 'panel-ota-esp32s3.bin', 'panel-esp32p4.bin']};
const picks = P => [...P.$('boardList').innerHTML.matchAll(/data-pick="([^"]+)"/g)].map(m => m[1]);

def('the page lists the service\'s boards: verified first, experimental flagged, the rest greyed, counted (WEB-29, WEB-33)', async () => {
  const loaded = await page();
  const cards = BOARDS_FIXTURE.boards;
  check(loaded.boardRequests.length > 0 && loaded.boardRequests.every(r => r.method === 'GET' && r.url.startsWith(API + '/v1/boards?')),
        'the list is GET /v1/boards: ' + loaded.boardRequests.map(r => r.url));
  const list = loaded.$('boardList').innerHTML;
  check(list.indexOf('Verified') < list.indexOf('Experimental') && /class="badge">Experimental</.test(list), 'verified first, then the experimental ones, flagged');
  const imaged = loaded.win.INSTALL.installable, no = cards.filter(card => card.status === 'unsupported' || !imaged.includes(card.id));
  check(loaded.$('unsupportedCount').textContent === 'Show unsupported boards (' + no.length + ')', 'the unsupported are counted: ' + loaded.$('unsupportedCount').textContent);
  check(no.every(card => loaded.$('unsupportedList').innerHTML.includes(card.id)), 'each of them, the service\'s and the ones this page has no image for');
  check(/^\d+ verified, \d+ experimental, \d+ this software cannot drive yet$/.test(loaded.$('boardCount').textContent), loaded.$('boardCount').textContent);
  check(loaded.$('serviceNote').hidden === true, 'and the service is not complained about');
  loaded.$('boardFilter').value = 'esp32-s3 320';
  loaded.$('boardFilter').fire('input');
  await settle(loaded);
  const want = cards.filter(card => card.status !== 'unsupported' && /esp32-s3/.test(card.chip.toLowerCase()) && /320/.test(card.w + 'x' + card.h)).map(card => card.id);
  check(want.length > 0 && picks(loaded).sort().join() === want.sort().join(), 'a search is GET /v1/boards?q=: ' + picks(loaded) + ' / ' + want);
  check(/[?&]q=esp32-s3%20320/.test(loaded.boardRequests[loaded.boardRequests.length - 1].url), loaded.boardRequests[loaded.boardRequests.length - 1].url);
});

def('the built page carries no setup line and no pin, and lists only the builtin boards (WEB-33)', async () => {
  const loaded = await page({}, WITH_BUILTIN);
  const data = JSON.stringify(loaded.win.INSTALL), html = generatePage(null, 'install.html'), index = generatePage(null, 'index.html');
  check(!('lines' in loaded.win.INSTALL) && !/"setup"|pins|sck=|mosi=|dc=\d/.test(data), 'no setup line in the page data');
  const lineTexts = Object.values(BOARDS_FIXTURE.lines).map(record => record.setup);
  check(lineTexts.length > 5 && lineTexts.every(text => !html.includes(text) && !index.includes(text)), 'and none of the service\'s lines is anywhere in the page');
  check(loaded.win.INSTALL.boards.length > 0 && loaded.win.INSTALL.boards.every(board => board.status === 'builtin'), 'the boards it carries are the builtin ones: ' + loaded.win.INSTALL.boards.map(board => board.id));
});

def('an experimental board is installable: its line is one request when the installer asks for it (WEB-33)', async () => {
  const loaded = await page();
  const pick = BOARDS_FIXTURE.boards.find(card => card.status === 'ready' && card.tier === 'experimental' && card.chip === 'ESP32-S3' && card.attribution.source && loaded.win.INSTALL.installable.includes(card.id));
  loaded.$('boardList').querySelectorAll('[data-pick]').find(element => element.dataset.pick === pick.id).click();
  check(/Experimental/.test(loaded.$('boardChosen').innerHTML) && /not been confirmed on a real screen/.test(loaded.$('boardChosen').innerHTML) &&
        /href="https:\/\//.test(loaded.$('boardChosen').innerHTML), 'untried, and where the pins come from: ' + loaded.$('boardChosen').innerHTML);
  check(loaded.$('installBtn').hidden === false && loaded.$('installBtn').getAttribute('manifest') === 'install-' + pick.id + '.json', 'and it installs');
  check(!loaded.boardRequests.some(r => r.method === 'POST'), 'no line was asked for by choosing it');
  await loaded.install('install');
  await loaded.clock.advance(12000);
  const posts = loaded.boardRequests.filter(r => r.method === 'POST');
  check(posts.length === 1 && posts[0].url === API + '/v1/boards/' + pick.id + '/setup', 'one POST for its line: ' + posts.map(r => r.url));
  check(loaded.sim.sent.some(line => line.startsWith('setup mac=') && line.endsWith(BOARDS_FIXTURE.lines[pick.id].setup)), 'and the panel gets exactly that line');
});

def('a board the service lists as unsupported shows its reason and cannot be chosen (WEB-33)', async () => {
  const loaded = await page();
  const card = BOARDS_FIXTURE.boards.find(entry => entry.status === 'unsupported');
  const button = loaded.$('unsupportedList').querySelectorAll('[data-pick]').find(element => element.dataset.pick === card.id);
  check(!!button && new RegExp('data-pick="' + card.id + '"[^>]*disabled').test(loaded.$('unsupportedList').innerHTML), 'the button is disabled');
});

def('a line the service does not give stops the install and says so (WEB-33)', async () => {
  const loaded = await page({}, {boards: {lines: {}}});
  await loaded.install('install');
  await loaded.clock.advance(12000);
  check(/could not be loaded/.test(loaded.$('banner').innerHTML) && !loaded.sim.sent.some(line => line.startsWith('setup ')), loaded.$('banner').innerHTML);
});

def('the service down: the page says so, counts it, offers the builtin boards only, and retries (WEB-33)', async () => {
  const loaded = await page({}, Object.assign({boards: {state: {down: true}}}, WITH_BUILTIN));
  check(loaded.$('serviceNote').hidden === false && /did not answer/.test(loaded.$('serviceNote').innerHTML) &&
        /1 failed request /.test(loaded.$('serviceNote').innerHTML), 'said and counted: ' + loaded.$('serviceNote').innerHTML);
  const builtin = loaded.win.INSTALL.boards.map(board => board.id);
  check(picks(loaded).sort().join() === builtin.sort().join() && builtin.length > 0, 'only the builtin boards: ' + picks(loaded));
  check(/0 experimental, 0 this software cannot drive yet/.test(loaded.$('boardCount').textContent), loaded.$('boardCount').textContent);
  loaded.$('serviceRetry').click();
  await settle(loaded);
  check(/2 failed requests /.test(loaded.$('serviceNote').innerHTML), 'a second failure is counted, not hidden: ' + loaded.$('serviceNote').innerHTML);
  loaded.boards.state.down = false;
  loaded.$('serviceRetry').click();
  await settle(loaded);
  check(loaded.$('serviceNote').hidden === true && picks(loaded).length > builtin.length, 'and the list returns when the service does');
});

def('Detect my board is the first entry of the list, opens the detect flow, and says why when the service is down (WEB-35)', async () => {
  const loaded = await page();
  const box = loaded.$('detectBox').innerHTML;
  check(/<a class="bpick detect" id="detectGo" href="index.html#identify"><b>Detect my board<\/b>/.test(box), 'a link to the detect flow: ' + box);
  check(loaded.win.INSTALL.detect === 'index.html#identify' && !JSON.stringify(loaded.win.INSTALL).includes('cvsfl'), 'the address is the build\'s own, no unlisted slug');
  const down = await page({}, Object.assign({boards: {state: {down: true}}}, WITH_BUILTIN));
  const off = down.$('detectBox').innerHTML;
  check(/<button class="bpick detect" id="detectGo" disabled>/.test(off) && /Needs the board service: /.test(off) && !/href=/.test(off), 'down: shown, disabled, with the reason: ' + off);
  down.boards.state.down = false;
  down.$('serviceRetry').click();
  await settle(down);
  check(/<a class="bpick detect"/.test(down.$('detectBox').innerHTML), 'and a link again when the service returns');
});

def('the service refusing a line (daily limit) is said and counted (WEB-33)', async () => {
  const loaded = await page();
  loaded.boards.state.status = 429;
  await loaded.install('install');
  await loaded.clock.advance(12000);
  check(/could not be loaded \(the board service: the daily limit was reached\)/.test(loaded.$('banner').innerHTML) && !loaded.sim.sent.some(line => line.startsWith('setup ')), loaded.$('banner').innerHTML);
});

def('a link that asks to detect the board says detection is on the flashing page and offers the list', async () => {
  const loaded = await page({}, {hash: link({board: '', detect: true})});
  check(/asked to detect your board/.test(loaded.$('banner').innerHTML) && !hidden(loaded, 'pick') && !hidden(loaded, 'from'), loaded.$('banner').innerHTML);
});

(async () => {
  for (const [name, body] of SCENARIOS) await scenario(name, body);
  console.log(`\n${checks} checks, ${fails} failure(s)`);
  process.exit(fails ? 1 : 0);
})();
