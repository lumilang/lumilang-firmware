#!/usr/bin/env node
// @req WEB-16
// @req WEB-30
// @req WEB-33
// @req WEB-35
// @req WEB-32
// @req WEB-37
// @req WEB-82
//
// The owner install page (install.html) against a panel that is not there:
// an install link from Home Assistant, the typed flow without one, and every
// way either goes wrong.
//
//     node tools/test_install_page.js

'use strict';
const {loadPage, generatePage, fpSession, BOARDS_FIXTURE, API} = require('./pageharness');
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

// @req WEB-82
def('a wait on the identify step shows its name and time left on the card in view, and Stop waiting ends it as its time would', async () => {
  const html = generatePage(undefined, 'install.html'), card = html.indexOf('id="s_ha"');
  check(html.indexOf('id="waitBox"') > html.indexOf('</section>', card), 'the wait line sits outside the Home Assistant card, which is hidden on the earlier steps');
  const installing = await page({input: 'digits'}, {hash: link()});
  await installing.install('install');
  await installing.clock.advance(1000);
  check(!hidden(installing, 's_identify') && hidden(installing, 's_ha') && !hidden(installing, 'waitBox'), 'on the identify step the wait line is shown');
  check(installing.$('now').textContent === 'Otherwise it goes back to its last working setup, up to 35 s' && /^· 35 s left$/.test(installing.$('nowLeft').textContent),
        'it names the wait and counts down: ' + installing.$('now').textContent + ' ' + installing.$('nowLeft').textContent);
  await installing.clock.advance(10000);
  check(/^· 25 s left$/.test(installing.$('nowLeft').textContent), 'ten seconds later: ' + installing.$('nowLeft').textContent);
  check(!hidden(installing, 'waitStop') && !installing.$('banner').innerHTML.includes('did not answer'), 'with one way out, and nothing failed yet');
  installing.click('waitStop');
  await installing.clock.advance(50);
  check(/screen did not answer/.test(installing.$('banner').innerHTML) && hidden(installing, 'waitStop') && installing.$('nowLeft').textContent === '', 'Stop waiting gives what the end of the time gives, at once: ' + installing.$('banner').innerHTML);
  const quiet = await page({input: 'digits'}, {hash: link()});
  await quiet.install('install');
  await quiet.clock.advance(1000);
  quiet.$('digits').value = '42';
  quiet.click('digitsGo');
  await quiet.clock.advance(6000);
  check(hidden(quiet, 'waitStop') && quiet.$('nowLeft').textContent === '', 'a wait that ended with the answer leaves no countdown behind');
});

def('a board without touch or keys: the digits typed here keep it', async () => {
  const installing = await page({input: 'digits'}, {hash: link()});
  await installing.install('install');
  await installing.clock.advance(1000);
  check(!hidden(installing, 'confirmDigits') && /Type it/.test(installing.$('identifyText').textContent), 'asks for the code');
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
  check(P.sim.sent.some(l => l.startsWith('setup id=dlc35010r')), 'a fresh board gets its description, unaddressed since no firmware prints a MAC (SEC-24): ' + P.sim.sent.filter(l => l.startsWith('setup ')).join(' | '));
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
  check(!hidden(P, 's_done') && [...session.keys()].every(key => key === 'LumiLang:port-sig'), 'done, and the tab no longer holds it (the port ids stay)');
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
    ['a cn longer than mqtt-link holds', {mqtt: Object.assign({}, MQTT, {cn: 'c'.repeat(72)})}],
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

// @req WEB-35
def('Stop on a design made for another board sends nothing more and says so (WEB-35)', async () => {
  const panelPage = await page({cfg: 'stored', id: 'jc3248w535'}, {hash: link()});
  panelPage.$('skip').click();
  await panelPage.clock.advance(4000);
  const before = panelPage.sim.sent.length;
  panelPage.$('stop').click();
  await panelPage.clock.advance(20000);
  check(/^Stopped\. Nothing more was sent to the panel\./.test(panelPage.$('banner').textContent) && panelPage.sim.sent.length === before && hidden(panelPage, 's_wifi'),
        'nothing after Stop: ' + JSON.stringify(panelPage.sim.sent.slice(before)) + ' ' + panelPage.$('banner').textContent.slice(0, 120));
});

// @req WEB-16
def('a typed broker that is not mqtt:// or an account with a space is refused before anything is kept (WEB-16)', async () => {
  for (const [uri, account, said] of [['http://10.0.0.2:1883', 'kitchen', /^Fill in a plain broker address starting mqtt:\/\//], ['mqtt://10.0.0.2:1883', 'two words', /^Fill in the broker account, one word/]]) {
    const panelPage = await page({wpass: WIFI_PW});
    await panelPage.install('install');
    await panelPage.clock.advance(12000);
    panelPage.pickNet('Home Net');
    panelPage.$('wpass').value = WIFI_PW;
    panelPage.$('wifiGo').click();
    Object.assign(panelPage.$('uri'), {value: uri});
    panelPage.$('bid').value = account;
    panelPage.$('bpass').value = BROKER_PW;
    const before = panelPage.sim.sent.length;
    panelPage.$('go').click();
    await panelPage.clock.advance(15000);
    check(said.test(panelPage.$('banner').textContent) && !panelPage.sim.sent.slice(before).some(line => line.startsWith('keep ')) && hidden(panelPage, 's_done'),
          uri + ' / ' + account + ': refused, nothing kept: ' + panelPage.$('banner').textContent.slice(0, 100) + ' ' + JSON.stringify(panelPage.sim.sent.slice(before)));
  }
});

// @req WEB-35
def('pressing Install while the page holds the port lets go of it and says to press Install again (WEB-35)', async () => {
  const panelPage = await page({cfg: 'stored', id: 'dlc35010r'}, {hash: link()});
  panelPage.$('skip').click();
  await panelPage.clock.advance(4000);
  const held = panelPage.port.open_;
  panelPage.$('installBtn').querySelector('button[slot=activate]').fire('click');
  await panelPage.clock.advance(1000);
  check(held && panelPage.port.open_ === false && /The page let go of the port\. Press Install again\./.test(panelPage.$('banner').textContent),
        'the port is closed for the installer, and the page says so: ' + held + ' ' + panelPage.port.open_ + ' ' + panelPage.$('banner').textContent.slice(0, 120));
});

// @req WEB-35
def('a dismissed port chooser says No port and leaves both buttons free to press again (WEB-35)', async () => {
  const panelPage = await page({cfg: 'stored', id: 'dlc35010r'}, {hash: link()});
  panelPage.chooser.refuse = 'NotFoundError';
  panelPage.$('skip').click();
  await panelPage.clock.advance(2000);
  check(/^No port: /.test(panelPage.$('banner').textContent) && panelPage.$('skip').disabled === false && panelPage.$('go').disabled === false && panelPage.$('skip').getAttribute('aria-busy') === 'false',
        'said, and not left busy: ' + panelPage.$('banner').textContent.slice(0, 80) + ' ' + panelPage.$('skip').disabled + ' ' + panelPage.$('go').disabled);
  panelPage.chooser.refuse = null;
  panelPage.$('skip').click();
  await panelPage.clock.advance(4000);
  check(panelPage.port.open_ === true, 'the second press takes the port');
});

def('the buttons that take the port refuse a second press: one chooser, one open, disabled and busy from the first press (WEB-35)', async () => {
  const twice = async (id, mutate) => {
    const opened = await page({}, {mutate});
    opened.$(id).click();
    const locked = opened.$(id).disabled === true && opened.$(id).getAttribute('aria-busy') === 'true';
    opened.$(id).onclick();
    await opened.clock.advance(4000);
    return [opened.chooser.calls !== 1 && 'chooser ' + opened.chooser.calls, !locked && 'not locked in the first tick'].filter(Boolean);
  };
  for (const id of ['skip', 'go']) {
    const problems = await twice(id);
    check(problems.length === 0, id + ' pressed twice in one tick: ' + problems.join('; '));
  }
  const mutated = await twice('skip', [['if (acting) return null;', 'if (false) return null;']]);
  check(mutated.length > 0, 'without the guard the second press is found: ' + mutated.join('; '));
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

// The 4 MB class is what a board of unknown or 8 MB flash is offered (HW-54), as CI publishes it beside the chip's image.
const WITH_CLASS = {builds: ['probe-esp32.bin', 'probe-esp32s3.bin', 'panel-esp32s3.bin', 'panel-ota-esp32s3.bin', {name: 'panel-esp32s3-4mb'}]};
const WITH_ESP32P4_BUILD = {builds: ['probe-esp32.bin', 'probe-esp32s3.bin', 'panel-esp32s3.bin', 'panel-ota-esp32s3.bin', 'panel-esp32p4.bin']};
const picks = P => [...P.$('boardList').innerHTML.matchAll(/data-pick="([^"]+)"/g)].map(m => m[1]);

def('the page lists the service\'s boards: verified first, experimental flagged, the rest greyed, counted (WEB-29, WEB-33)', async () => {
  const loaded = await page({}, WITH_CLASS);
  const cards = BOARDS_FIXTURE.boards;
  check(loaded.boardRequests.length === 1 && loaded.boardRequests[0].method === 'GET' && loaded.boardRequests[0].url === API + '/v1/boards?fields=index',
        'the list is one GET of the whole index: ' + loaded.boardRequests.map(request => request.url));
  const list = loaded.$('boardList').innerHTML;
  check(list.indexOf('Verified') < list.indexOf('Experimental') && /class="badge">Experimental</.test(list), 'verified first, then the experimental ones, flagged');
  const imaged = loaded.win.INSTALL.installable, no = cards.filter(card => card.status === 'unsupported' || !imaged.includes(card.id));
  check(loaded.$('unsupportedCount').textContent === 'Show unsupported boards', 'the unsupported disclosure counts nothing: ' + loaded.$('unsupportedCount').textContent);
  check(no.every(card => loaded.$('unsupportedList').innerHTML.includes(card.id)), 'each of them, the service\'s and the ones this page has no image for');
  check(!['boardCount', ' verified, '].some(word => generatePage(undefined, 'install.html').includes(word)), 'no count of boards on the page');
  check(loaded.$('serviceNote').hidden === true, 'and the service is not complained about');
  loaded.$('boardFilter').value = 'esp32-s3 320';
  loaded.$('boardFilter').fire('input');
  await settle(loaded);
  const want = cards.filter(card => card.status !== 'unsupported' && /esp32-s3/.test(card.chip.toLowerCase()) && /320/.test(card.w + 'x' + card.h)).map(card => card.id);
  check(want.length > 0 && picks(loaded).sort().join() === want.sort().join(), 'a search runs here, every word matching: ' + picks(loaded) + ' / ' + want);
  check(loaded.boardRequests.length === 1, 'and asks the service nothing: ' + loaded.boardRequests.map(request => request.url));
});

def('the built page carries no setup line, no pin and no board (WEB-33)', async () => {
  const loaded = await page({}, WITH_ESP32P4_BUILD);
  const data = JSON.stringify(loaded.win.INSTALL), html = generatePage(null, 'install.html'), index = generatePage(null, 'index.html');
  check(!('lines' in loaded.win.INSTALL) && !/"setup"|pins|sck=|mosi=|dc=\d/.test(data), 'no setup line in the page data');
  const lineTexts = Object.values(BOARDS_FIXTURE.lines).map(record => record.setup);
  check(lineTexts.length > 5 && lineTexts.every(text => !html.includes(text) && !index.includes(text)), 'and none of the service\'s lines is anywhere in the page');
  check(!('boards' in loaded.win.INSTALL), 'no board is built into the panel, so the page carries none');
});

// @req WEB-94 @req WEB-96
const WITH_DEV = {builds: ['probe-esp32s3.bin', 'panel-ota-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-dev'}]};
const inClosedDisclosure = (html, id) => { const before = html.slice(0, html.indexOf('id="' + id + '"')); return (before.match(/<details\b/g) || []).length > (before.match(/<\/details>/g) || []).length; };
async function choosePanel(extra) {
  const loaded = await page({}, Object.assign({}, WITH_DEV, extra));
  loaded.$('boardList').querySelectorAll('[data-pick]').find(element => element.dataset.pick === 'esp32-4848s040c').click();
  return loaded;
}
const installOff = loaded => loaded.$('installBtn').querySelector('button[slot=activate]').disabled === true;
def('the install page shows the Firmware choice in view, and Development keeps Install off until its consent is ticked (WEB-94, WEB-96)', async () => {
  const loaded = await choosePanel();
  check(loaded.$('chan').hidden === false && !inClosedDisclosure(generatePage(WITH_DEV.builds, 'install.html'), 'chan'), 'the choice is in view, in no disclosure');
  check(loaded.$('chanConsent').hidden === true && !installOff(loaded) && loaded.$('installBtn').getAttribute('manifest') === 'install-esp32-4848s040c.json', 'Production is the default, asks nothing and installs');
  loaded.$('chanDev').click();
  check(loaded.$('chanConsent').hidden === false && /unreviewed and can restart this panel/.test(generatePage(WITH_DEV.builds, 'install.html')) && installOff(loaded), 'Development shows its consent and Install is off');
  loaded.$('chanAgree').checked = true; loaded.$('chanAgree').click();
  check(!installOff(loaded) && loaded.$('installBtn').getAttribute('manifest') === 'install-esp32-4848s040c-dev.json', 'ticked, Install is on and carries the dev image');
  loaded.$('chanProd').click();
  loaded.$('chanDev').click();
  check(installOff(loaded) && loaded.$('chanAgree').checked === false, 'a later Development starts unticked');
  const slipped = await choosePanel({mutate: [["disabled = S.dev && !S.devAgreed;", "disabled = false;"]]});
  slipped.$('chanDev').click();
  check(!installOff(slipped), 'mutation: an install page that does not hold Install off is caught by the check above');
  check(inClosedDisclosure(generatePage(WITH_DEV.builds, 'install.html').replace('<div id="chan" hidden>', '<details><div id="chan" hidden>'), 'chan'), 'mutation: the choice put back inside a disclosure is caught');
});

def('an experimental board is installable: its line is one request when the installer asks for it (WEB-33)', async () => {
  const loaded = await page({}, WITH_CLASS);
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
  check(loaded.sim.sent.some(line => line.startsWith('setup ') && line.endsWith(BOARDS_FIXTURE.lines[pick.id].setup)), 'and the panel gets exactly that line');
});

// @req HW-274 - a board that needs a driver no board of ours has run: marked so on its button and in its notice, in English and German.
const WITH_EXPERIMENTAL = {builds: WITH_CLASS.builds.concat([{name: 'panel-esp32s3-exp'}, {name: 'panel-esp32s3-4mb-exp'}])};
const SAYS_UNTRIED = {en: /not yet run on a real board by us/, de: /noch auf keiner echten Platine ausprobiert/};
def('a board that needs an untried driver says so where it is chosen, in English and German (HW-274)', async () => {
  const plain = await page({}, WITH_CLASS);
  check(Object.keys(plain.win.INSTALL.untried || {}).length === 0, 'without an experimental image no board is offered as untried: ' + JSON.stringify(plain.win.INSTALL.untried));
  const loaded = await page({}, WITH_EXPERIMENTAL), untried = loaded.win.INSTALL.untried || {};
  check(Object.values(untried).some(entry => entry.drivers.includes('SSD1677')), 'the SSD1677 boards are untried: ' + JSON.stringify(untried));
  check(Object.keys(untried).every(id => loaded.win.INSTALL.installable.includes(id)), 'and each has an image to install');
  const pick = BOARDS_FIXTURE.boards.find(card => card.status === 'ready' && loaded.win.INSTALL.installable.includes(card.id));
  for (const language of ['en', 'de']) {
    const shown = await page({}, Object.assign({lang: language, mutate: [["const untried = b => (D.untried || {})[b.id] || null;",
      "const untried = b => b.id === '" + pick.id + "' ? {drivers: ['SSD1677'], comparedWith: 3, lookFor: {en: 'the seam', de: 'die Naht'}} : null;"]]}, WITH_EXPERIMENTAL));
    check(SAYS_UNTRIED[language].test(shown.$('boardList').innerHTML), language + ': its button says untried: ' + shown.$('boardList').innerHTML.slice(0, 300));
    shown.$('boardList').querySelectorAll('[data-pick]').find(element => element.dataset.pick === pick.id).click();
    const notice = shown.$('boardChosen').innerHTML;
    check(shown.$('boardChosen').hidden === false && SAYS_UNTRIED[language].test(notice) && notice.includes('SSD1677') && notice.includes('3') && notice.includes(language === 'de' ? 'die Naht' : 'the seam'),
          language + ': its notice names the driver, the comparisons, what to look for and that no board of ours ran it: ' + notice);
  }
  const quiet = await page({}, Object.assign({mutate: [["esc(say('board.untried.badge'))", "''"]]}, WITH_EXPERIMENTAL));
  const mark = Object.keys(quiet.win.INSTALL.untried || {})[0];
  check(!mark || !SAYS_UNTRIED.en.test(quiet.$('boardList').innerHTML), 'mutation: a button without the words is caught by the check above');
});

def('a board offered an image built for less flash than it has, or for a flash nobody stated, says so (HW-54)', async () => {
  const loaded = await page({}, WITH_CLASS);
  const notes = loaded.win.INSTALL.flashNote || {};
  const pick = BOARDS_FIXTURE.boards.find(card => card.status === 'ready' && notes[card.id] && loaded.win.INSTALL.installable.includes(card.id));
  check(!!pick, 'the page carries a note for a board it offers: ' + Object.keys(notes));
  loaded.$('boardList').querySelectorAll('[data-pick]').find(element => element.dataset.pick === pick.id).click();
  check(loaded.$('boardChosen').hidden === false && loaded.$('boardChosen').innerHTML.includes(notes[pick.id].slice(0, 40)), 'it is shown: ' + loaded.$('boardChosen').innerHTML);
  const verified = BOARDS_FIXTURE.boards.find(card => card.tier === 'verified' && card.status === 'ready' && !notes[card.id]);
  loaded.$('boardList').querySelectorAll('[data-pick]').find(element => element.dataset.pick === verified.id).click();
  check(loaded.$('boardChosen').hidden === true, 'a verified board with a fitting image says nothing');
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

def('a line of the service that brings a network, a MAC or a second command stops the install and nothing of it is written (SEC-33)', async () => {
  const board = 'esp32-4848s040c';
  for (const added of [' ssid=theirs pass=secret', ' mac=AA:BB:CC:DD:EE:FF', ' devpy=60', '\nwifi theirs secret']) {
    const lines = Object.assign({}, BOARDS_FIXTURE.lines, {[board]: {setup: BOARDS_FIXTURE.lines[board].setup + added, source: 'verified'}});
    const loaded = await page({}, {boards: {lines}});
    loaded.$('boardList').querySelectorAll('[data-pick]').find(element => element.dataset.pick === board).click();
    await loaded.install('install');
    await loaded.clock.advance(12000);
    check(/could not be loaded.*no usable setup line/.test(loaded.$('banner').innerHTML), JSON.stringify(added) + ' is said: ' + loaded.$('banner').innerHTML);
    const smuggled = loaded.sim.sent.filter(line => /theirs|AA:BB|devpy/.test(line));
    check(smuggled.length === 0 && !loaded.sim.sent.some(line => line.startsWith('setup ')), JSON.stringify(added) + ' reached the panel: ' + smuggled);
  }
});

def('the service down: the page says so, counts it, lists no board, and retries (WEB-33)', async () => {
  const loaded = await page({}, Object.assign({boards: {state: {down: true}}}, WITH_ESP32P4_BUILD));
  check(loaded.$('serviceNote').hidden === false && /did not answer/.test(loaded.$('serviceNote').innerHTML) &&
        /1 failed request /.test(loaded.$('serviceNote').innerHTML), 'said and counted: ' + loaded.$('serviceNote').innerHTML);
  check(picks(loaded).length === 0, 'no board is offered: ' + picks(loaded));
  loaded.$('serviceRetry').click();
  await settle(loaded);
  check(/2 failed requests /.test(loaded.$('serviceNote').innerHTML), 'a second failure is counted, not hidden: ' + loaded.$('serviceNote').innerHTML);
  loaded.boards.state.down = false;
  loaded.$('serviceRetry').click();
  await settle(loaded);
  check(loaded.$('serviceNote').hidden === true && picks(loaded).length > 0, 'and the list returns when the service does');
});

def('the page remembers the board that was chosen between visits, and a later visit starts on it (WEB-33)', async () => {
  const first = await page();
  const saved = JSON.parse(first.store.get('LumiLang:install') || '{}');
  check(typeof saved.board === 'string' && saved.board.length > 0, 'the chosen board is saved: ' + JSON.stringify(saved));
  const later = await page({}, {seedStore: {'LumiLang:install': {board: 'esp32-4848s040c'}}});
  check(JSON.parse(later.store.get('LumiLang:install')).board === 'esp32-4848s040c', 'and a later visit keeps it');
});

def('"Can\u2019t find your board? Detect it" sits under the list, opens the detect flow, and says why when the service is down (WEB-35)', async () => {
  const loaded = await page();
  const html = generatePage(null, 'install.html');
  check(html.indexOf('id="detectBox"') > html.indexOf('id="unsupportedBox"'), 'under the list, never its first entry');
  check(loaded.$('detectBox').innerHTML === '<a id="detectGo" href="index.html#identify">Can\u2019t find your board? Detect it</a>', 'a link to the detect flow: ' + loaded.$('detectBox').innerHTML);
  check(loaded.win.INSTALL.detect === 'index.html#identify' && !JSON.stringify(loaded.win.INSTALL).includes('cvsfl'), 'the address is the build\'s own, no unlisted slug');
  loaded.$('boardFilter').value = 'no-such-board-anywhere';
  loaded.$('boardFilter').fire('input');
  check(/No board matches/.test(loaded.$('boardList').innerHTML) && /href="index.html#identify">Detect my board</.test(loaded.$('boardList').innerHTML),
        'an empty search leads there too: ' + loaded.$('boardList').innerHTML);
  const down = await page({}, Object.assign({boards: {state: {down: true}}}, WITH_ESP32P4_BUILD));
  const off = down.$('detectBox').innerHTML;
  check(/needs the board service: /.test(off) && !/href=/.test(off), 'down: said, with the reason, and no link: ' + off);
  down.boards.state.down = false;
  down.$('serviceRetry').click();
  await settle(down);
  check(/<a id="detectGo"/.test(down.$('detectBox').innerHTML), 'and a link again when the service returns');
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

// --- the setup session (WEB-32) ---------------------------------------------------------------------------------
const PHOTO = () => new File([Buffer.from([0xff, 0xd8, 0xff, 0xe0])], 'board.jpg', {type: 'image/jpeg'});
const setupRequests = P => P.requests.filter(r => r.url.includes('/v1/setups') || r.method === 'DELETE');
const evidenceRequests = P => setupRequests(P).filter(r => r.method === 'POST' && !r.url.endsWith('/candidates'));
async function openForm(extra = {}) {
  const loaded = await page({}, Object.assign({service: fpSession.service()}, extra));
  loaded.$('ssDetails').open = true;
  loaded.$('ssDetails').ontoggle();
  await settle(loaded);
  return loaded;
}

def('the session form: nothing is sent until asked, the consent text is the API\'s, photos go only when it is ticked and name its version (WEB-32)', async () => {
  const loaded = await page({}, {service: fpSession.service()});
  check(setupRequests(loaded).length === 0, 'closed, the form asks nothing');
  loaded.$('ssDetails').open = true;
  loaded.$('ssDetails').ontoggle();
  await settle(loaded);
  const form = loaded.$('ssEvidence').innerHTML;
  check(form.includes('I confirm the photo shows only the board.') && form.includes('Photos are kept and used to identify boards.') &&
        form.includes('id="ssConsent"') && !/ssConsent"[^>]*checked/.test(form), 'the API\'s consent text and notice, box unticked: ' + form.slice(form.indexOf('ssNotice') - 20, form.indexOf('ssNotice') + 300));
  check(setupRequests(loaded).map(r => r.method + ' ' + r.url.slice(API.length)).join() === 'GET /v1/setups/consent', 'only the consent text was fetched');
  loaded.$('ssPhotos').files = [PHOTO()];
  loaded.$('ssPhotos').onchange();
  check(loaded.$('ssUpload').disabled === true, 'a photo chosen, the box unticked: upload stays off');
  loaded.$('ssUpload').onclick();
  await settle(loaded);
  check(!setupRequests(loaded).some(r => r.method === 'POST'), 'and a forced click sends nothing');
  loaded.$('ssConsent').checked = true;
  loaded.$('ssConsent').onchange();
  check(loaded.$('ssUpload').disabled === false, 'ticked, upload turns on');
  loaded.$('ssUpload').onclick();
  await settle(loaded);
  const posts = setupRequests(loaded).filter(r => r.method === 'POST');
  check(posts.map(r => r.url.slice(API.length)).join() === '/v1/setups,/v1/setups/t1/evidence', 'a session opens, then the photos join it: ' + posts.map(r => r.url));
  const upload = posts[1] || {};
  check(upload.body instanceof FormData && upload.body.get('consent') === 'photo-consent-1' && upload.body.getAll('photo').length === 1 &&
        upload.headers.authorization === 'Bearer k-t1', 'multipart with the consent version and the session key');
  check((upload.headers || {})['content-type'] === undefined && posts.every(r => r.credentials === 'omit'), 'no cookies, and the browser sets the multipart type');
  check(loaded.$('ssMine').innerHTML.includes('1 photo') === false && loaded.$('ssMine').innerHTML.includes('data-forget="all:0"'), 'the session just opened is in My setups without a reload: ' + loaded.$('ssMine').innerHTML.slice(0, 160));
  const shown = loaded.$('ssLive').innerHTML;
  check(shown.includes('<svg') && shown.includes('https://api.test/u/u1') && shown.includes('1 photo(s) in this setup'), 'the phone QR and the received photo: ' + shown.slice(-300));
  const kept = JSON.parse(loaded.store.get('df.identify'));
  check(kept.length === 1 && kept[0].id === 't1' && kept[0].key === 'k-t1' && kept[0].token === 'd-t1' && kept[0].photos.length === 1,
        'id, key and the delete-only token are kept for My setups: ' + JSON.stringify(kept).slice(0, 160));
  loaded.$('ssLink').onclick();
  await settle(loaded);
  check(loaded.$('ssLive').innerHTML.includes('/u/u2'), 'a new link renews the QR');
});

def('the session form: a guess, a shop link and a pasted title open the session with them, and a blocked shop page asks for the title (WEB-32)', async () => {
  const loaded = await openForm({service: fpSession.service({urlStatus: 'blocked'})});
  loaded.$('ssGuess').value = 'Guition ESP32-4848S040';
  loaded.$('ssUrl').value = 'https://shop.example/item/1';
  loaded.$('ssListing').value = '  4.0 inch IPS 480x480  ';
  loaded.$('ssSend').onclick();
  await settle(loaded);
  const open = evidenceRequests(loaded);
  const body = JSON.parse((open[0] || {body: '{}'}).body);
  check(open.length === 1 && JSON.stringify(body.hints) === '{"text":"4.0 inch IPS 480x480","url":"https://shop.example/item/1"}' && body.claimed_board === 'Guition ESP32-4848S040' &&
        body.client.kind === 'page' && body.share === true, 'one request opens the session with all three: ' + (open[0] || {}).body);
  loaded.$('ssUrl').value = 'https://shop.example/item/2';
  loaded.$('ssSend').onclick();
  await settle(loaded);
  const more = evidenceRequests(loaded).slice(1);
  check(more.length === 1 && more[0].url === API + '/v1/setups/t1/evidence' && JSON.parse(more[0].body).url === 'https://shop.example/item/2', 'later ones are evidence of the same session');
  const shopOut = fpSession.service({urlStatus: 'blocked'});
  check(shopOut !== null, 'sanity');
  const blocked = await openForm({service: fpSession.service({urlStatus: 'blocked'})});
  blocked.$('ssUrl').value = 'https://shop.example/x';
  blocked.$('ssSend').onclick();
  await settle(blocked);
  blocked.$('ssUrl').value = 'https://shop.example/y';
  blocked.$('ssSend').onclick();
  await settle(blocked);
  check(blocked.$('ssTextOut').textContent.includes('paste its title'), 'blocked: ' + blocked.$('ssTextOut').textContent);
  const ticked = await openForm({service: fpSession.service({refuseSetups: 429})});
  ticked.$('ssGuess').value = 'x';
  ticked.$('ssSend').onclick();
  await settle(ticked);
  check(/busy/.test(ticked.$('ssSaid').textContent + ticked.$('ssTextOut').textContent) && !ticked.store.get('df.identify'), 'a busy service is said and nothing is kept');
  const shut = await openForm({service: null});
  shut.$('ssGuess').value = 'x';
  shut.$('ssSend').onclick();
  await settle(shut);
  check(/did not answer/.test(shut.$('ssSaid').textContent + shut.$('ssTextOut').textContent), 'no service: said, not silent');
});

def('without a fingerprint the words alone name boards, and no AI reason is shown (WEB-32, DEC-141)', async () => {
  const loaded = await openForm({service: fpSession.service({suggestions: [{id: 'esp32-4848s040c', name: 'Guition ESP32-4848S040'}, {id: 'm5dial', name: 'M5Stack Dial'}], aiReason: 'no-key'})});
  loaded.$('ssGuess').value = 'Guition 4848';
  loaded.$('ssSend').onclick();
  await settle(loaded);
  const asked = setupRequests(loaded).filter(request => request.url.endsWith('/candidates'));
  check(asked.length === 1 && asked[0].url === API + '/v1/setups/t1/candidates' && asked[0].headers.authorization === 'Bearer k-t1' && !asked[0].body.includes('probe'),
        'one candidates request of the session, with its key and no probe line: ' + asked.map(request => request.url + ' ' + request.body));
  const shown = loaded.$('ssLive').innerHTML;
  check(shown.includes('Probably: Guition ESP32-4848S040, M5Stack Dial.') && !shown.includes('AI help') && !shown.includes('ssAi'), 'suggestions, and no AI reason: ' + shown);
  const none = await openForm({service: fpSession.service({aiReason: 'unknown-reason'})});
  none.$('ssGuess').value = 'zzz';
  none.$('ssSend').onclick();
  await settle(none);
  check(none.$('ssLive').innerHTML.includes('match no board'), 'no match is said');
  const down = await openForm({service: fpSession.service()});
  down.$('ssGuess').value = 'x';
  down.$('ssSend').onclick();
  await settle(down);
  check(setupRequests(down).filter(request => request.url.endsWith('/candidates')).length === 1, 'the first words ask once');
  down.$('ssListing').value = 'a title';
  down.$('ssSend').onclick();
  await settle(down);
  check(setupRequests(down).filter(request => request.url.endsWith('/candidates')).length === 2, 'each piece of words asks again: ' + setupRequests(down).map(request => request.url));
});

def('the phone link is renewed by itself shortly before it expires, and a refusal stops the renewing (WEB-32)', async () => {
  const loaded = await openForm({service: fpSession.service({expires: '2026-01-01T00:05:00Z'})});
  loaded.$('ssGuess').value = 'x';
  loaded.$('ssSend').onclick();
  await settle(loaded);
  const links = () => setupRequests(loaded).filter(request => request.url.endsWith('/upload')).length;
  check(links() === 0 && loaded.$('ssLive').innerHTML.includes('/u/u1'), 'a fresh link is left alone');
  await loaded.clock.advance(60000);
  check(links() === 0, 'and not renewed a minute in');
  await loaded.clock.advance(240000);
  await settle(loaded);
  check(links() === 1 && loaded.$('ssLive').innerHTML.includes('/u/u2'), 'renewed before it ran out, the code on screen is the new one: ' + links());
  await loaded.clock.advance(3600000);
  check(links() === 1, 'the new link is good for a long time: no renewing again');
});

def('My setups lists what this browser holds and deletes photos or everything by key, else by the delete-only token, and keeps what was not confirmed (WEB-32)', async () => {
  const seed = {'df.identify': [{id: 'a1', key: 'k-a1', token: 'd-a1', at: '2026-10-13T10:00:00Z', guess: 'M5Dial', photos: [{sha256: 'aa'.repeat(32), thumb: null}]},
                                 {id: 'b2', token: 'd-b2', at: '2026-10-12T10:00:00Z', photos: []}]};
  const loaded = await page({}, {service: fpSession.service(), seedStore: seed});
  check(loaded.$('ssMine').innerHTML.includes('M5Dial') && loaded.$('ssMine').innerHTML.includes('2026-10-12') && loaded.$('ssMine').innerHTML.includes('Delete everything'), 'both listed');
  loaded.$('ssMine').querySelectorAll('[data-forget]')[0].onclick();
  await settle(loaded);
  let del = loaded.requests.filter(r => r.method === 'DELETE');
  check(del.length === 1 && del[0].url === API + '/v1/setups/a1/photos' && del[0].headers.authorization === 'Bearer k-a1', 'photos: by the session key: ' + del.map(r => r.url));
  check(JSON.parse(loaded.store.get('df.identify'))[0].photos.length === 0, 'and gone from the list');
  loaded.$('ssMine').querySelectorAll('[data-forget]')[3].onclick();
  await settle(loaded);
  del = loaded.requests.filter(r => r.method === 'DELETE');
  check(del[1].url === API + '/v1/setups/b2' && del[1].headers.authorization === 'Bearer d-b2', 'everything: with only the delete token, that is what is used');
  check(JSON.parse(loaded.store.get('df.identify')).map(e => e.id).join() === 'a1', 'the deleted setup leaves the list');
  const failing = await page({}, {service: fpSession.service({deleteFails: true}), seedStore: seed});
  failing.$('ssMine').querySelectorAll('[data-forget]')[1].onclick();
  await settle(failing);
  check(JSON.parse(failing.store.get('df.identify')).length === 2 && JSON.parse(failing.store.get('df.identify'))[0].del === true &&
        /did not confirm/.test(failing.$('ssMineOut').textContent), 'a deletion the service did not take is said and kept to retry');
  const again = await page({}, {service: fpSession.service(), seedStore: {'df.identify': JSON.parse(failing.store.get('df.identify'))}});
  await settle(again);
  check(again.requests.filter(r => r.method === 'DELETE').length >= 1 && JSON.parse(again.store.get('df.identify')).length === 1, 'and tried again when the page opens');
});

// --- Get help (WEB-37) ----------------------------------------------------------------------------------------------
const supportRequests = loaded => loaded.requests.filter(request => request.url.includes('/support'));

def('Get help at the end of setup is a button: nothing is opened or published until it is pressed (WEB-37)', async () => {
  const loaded = await page({wpass: WIFI_PW}, {hash: link(), service: fpSession.service()});
  await loaded.install('install');
  await loaded.clock.advance(12000);
  loaded.pickNet('Home Net');
  loaded.$('wpass').value = WIFI_PW;
  loaded.$('wifiGo').click();
  await loaded.clock.advance(15000);
  check(!hidden(loaded, 's_done') && !hidden(loaded, 'ssHelp') && loaded.$('ssHelp').innerHTML.includes('id="ssHelpStart"'), 'done, and Get help is offered: ' + loaded.$('ssHelp').innerHTML.slice(0, 200));
  check(!loaded.requests.some(request => request.method === 'POST' && request.url.includes('/v1/setups')), 'no session opened and nothing published before it is pressed');
  loaded.$('ssHelpStart').onclick();
  await settle(loaded);
  const open = loaded.requests.find(request => request.method === 'POST' && request.url === API + '/v1/setups');
  check(open && JSON.parse(open.body).claimed_board === 'dlc35010r', 'pressed, a session opens for the board installed');
  check(loaded.$('ssHelp').innerHTML.includes('Publish this support page for 14 days.') && !loaded.$('ssHelpConsent').checked && loaded.$('ssHelpMake').disabled,
        'the publication consent, unticked, and making the link is off');
  check(!supportRequests(loaded).some(request => request.method === 'POST'), 'still nothing published');
});

def('Get help from My setups: consent first, only ticked photos, the post copied with the forum linked, then notes and closing (WEB-37)', async () => {
  const photos = [{sha256: 'aa'.repeat(32), thumb: null}, {sha256: 'bb'.repeat(32), thumb: null}];
  const seed = {'df.identify': [{id: 'a1', key: 'k-a1', token: 'd-a1', at: '2026-10-13T10:00:00Z', guess: 'M5Dial', photos},
                                 {id: 'b2', token: 'd-b2', at: '2026-10-12T10:00:00Z', photos: []}]};
  const loaded = await page({}, {service: fpSession.service(), seedStore: seed});
  const buttons = loaded.$('ssMine').querySelectorAll('[data-help]');
  check(buttons.length === 2 && /data-help="1" disabled/.test(loaded.$('ssMine').innerHTML), 'a setup held only by its delete token cannot publish');
  buttons[0].onclick();
  await settle(loaded);
  const view = supportRequests(loaded)[0] || {};
  check(view.method === 'GET' && view.url === API + '/v1/setups/a1/support' && view.headers.authorization === 'Bearer k-a1', 'the link\'s state, by the session key');
  check(!loaded.$('ssHelpConsent').checked && loaded.$('ssHelpMake').disabled && loaded.$('ssHelp').querySelectorAll('[data-photo]').length === 2 &&
        [...loaded.$('ssHelp').querySelectorAll('[data-photo]')].every(box => !box.checked), 'consent and both photos start unticked');
  loaded.$('ssHelpMake').onclick();
  await settle(loaded);
  check(!supportRequests(loaded).some(request => request.method === 'POST'), 'a forced click without the consent publishes nothing');
  loaded.$('ssHelp').querySelectorAll('[data-photo]')[1].checked = true;
  loaded.$('ssHelpConsent').checked = true;
  loaded.$('ssHelpConsent').onchange();
  loaded.$('ssHelpMake').onclick();
  await settle(loaded);
  const made = supportRequests(loaded).find(request => request.method === 'POST');
  check(made && JSON.stringify(JSON.parse(made.body)) === JSON.stringify({consent: 'support-consent-1', photos: ['bb'.repeat(32)]}) && made.headers.authorization === 'Bearer k-a1',
        'the consent version and only the ticked photo: ' + (made && made.body));
  check(JSON.parse(loaded.store.get('df.identify'))[0].support.code === 'c1', 'the code is kept beside the key');
  const help = loaded.$('ssHelp').innerHTML;
  check(help.includes('id="ssHelpLink" href="https://api.test/s/c1"') && loaded.$('ssHelpPost').value.startsWith('LumiLang setup: Guition') &&
        help.includes('id="ssHelpForum" href="https://community.home-assistant.io/c/third-party/15"'), 'the link, the ready post and the forum category');
  loaded.$('ssHelpCopy').onclick();
  await settle(loaded);
  check(loaded.copied().length === 1 && loaded.copied()[0] === loaded.$('ssHelpPost').value && /Copied/.test(loaded.$('ssHelpCopied').textContent), 'one click copies the whole post');
  loaded.$('ssHelpNote').value = 'The backlight flickers.';
  loaded.$('ssHelpAddNote').onclick();
  await settle(loaded);
  const note = supportRequests(loaded).find(request => request.url.endsWith('/support/notes'));
  check(note && JSON.parse(note.body).note === 'The backlight flickers.', 'a note goes to the support page');
  loaded.$('ssHelpAddImages').onclick();
  await settle(loaded);
  check(!supportRequests(loaded).some(request => request.url.endsWith('/support/images')), 'no image without one chosen and the box ticked');
  loaded.$('ssHelpClose').onclick();
  await settle(loaded);
  check(supportRequests(loaded).some(request => request.method === 'DELETE' && request.url === API + '/v1/setups/a1/support') && !JSON.parse(loaded.store.get('df.identify'))[0].support,
        'closing deletes it at the service and forgets the code');
});

def('an expired support link reads as expired in My setups and offers a new one (WEB-37)', async () => {
  const seed = {'df.identify': [{id: 'a1', key: 'k-a1', at: '2025-12-01T10:00:00Z', photos: [], support: {code: 'old', url: 'https://api.test/s/old', expires: '2025-12-15T00:00:00Z'}}]};
  const loaded = await page({}, {service: fpSession.service(), seedStore: seed});
  check(/support link expired 2025-12-15/.test(loaded.$('ssMine').innerHTML) && /data-help="0">Get help</.test(loaded.$('ssMine').innerHTML), loaded.$('ssMine').innerHTML.slice(0, 300));
});

// --- support requests (WEB-70) ----------------------------------------------------------------------------------------
def('My setups asks each support request\'s state when the page opens: recorded, answered, or now supported with a link to set it up; deleting forgets it (WEB-70)', async () => {
  const request = over => Object.assign({created: '2026-10-16T10:00:00Z', answered: null, email: true, supported: null}, over);
  const held = id => ({id, key: 'k-' + id, token: 'd-' + id, at: '2026-10-16T10:00:00Z', photos: [], request: request()});
  const seed = {'df.identify': [held('a1'), held('b2'), held('c3'), {id: 'd4', key: 'k-d4', at: '2026-10-16T10:00:00Z', photos: []}]};
  const requests = {a1: request(), b2: request({answered: '2026-10-20T09:00:00Z', email: false}), c3: request({supported: {board: 'dlc35010r', name: 'DLC35010R', how: 'catalogue'}})};
  const loaded = await page({}, {service: fpSession.service({requests}), seedStore: seed});
  await settle(loaded);
  const asks = loaded.requests.filter(sentRequest => sentRequest.url.endsWith('/support-request'));
  check(asks.length === 3 && asks.every(sentRequest => sentRequest.method === 'GET' && sentRequest.headers.authorization === 'Bearer k-' + sentRequest.url.split('/')[5]),
        'one keyed read per held request, none for a setup without one: ' + asks.map(sentRequest => sentRequest.url));
  const mine = loaded.$('ssMine').innerHTML;
  check(mine.includes('data-request="open"') && mine.includes('data-request="answered"') && mine.includes('now supported: DLC35010R') && mine.includes('href="?board=dlc35010r"'),
        'the three states: ' + mine);
  [...loaded.$('ssMine').querySelectorAll('[data-forget]')].find(button => button.dataset.forget === 'all:2').onclick();
  await settle(loaded);
  check(loaded.requests.some(sentRequest => sentRequest.method === 'DELETE' && sentRequest.url === API + '/v1/setups/c3') && !JSON.parse(loaded.store.get('df.identify')).some(entry => entry.id === 'c3'),
        'deleting the setup forgets the request and its address with it');
});

(async () => {
  for (const [name, body] of SCENARIOS) await scenario(name, body);
  console.log(`\n${checks} checks, ${fails} failure(s)`);
  process.exit(fails ? 1 : 0);
})();
