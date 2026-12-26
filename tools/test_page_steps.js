// @req WEB-82
// @req HW-162
// One step, one decision: every state the install page can be in is driven on the harness and audited against four rules (tools/PAGE-SPEC.md §17):
// R1 one step and no content of another, R2 at most one callout, R3 at most two buttons (a choice's inputs and links apart), R4 no action the state cannot perform and no
// waiting without the question. `node tools/test_page_steps.js --print` lists what each state shows; a state the page may break on purpose is in page-steps-baseline.json.

'use strict';
const fs = require('fs');
const path = require('path');
const {detectPage, loadSettled, fpSession, confirmOnGlass, openDetect, probeSteps, BOARDS_FIXTURE, FakePort, HELLO} = require('./pageharness');   // namecheck: ok the harness's own export
const {pickedAndStored, BOARD: PROBED, consentPage, STRONG} = require('./test_page_fp');

const BASELINE = path.join(__dirname, 'page-steps-baseline.json');
const BUILDS = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32p4'}, 'panel-ota-esp32s3.bin'];
const TAB5_LINE = 'id=m5stack-tab5 ctrl=ST7123 bus=dsi w=720 h=1280 sig=-1,22 rgb=70000000,2,40,40,2,8,220,0 dsi=2,1000,3,2500 exp=PI4IOE5V6408 expa=67 expbus=31,32 expio=-1,4,-1,5,-1,-1,-1 expup=2 exhold=0x44:0:1 sdio=12,13,11,10,9,8,15';
const TAB5 = {id: 'm5stack-tab5', name: 'M5Stack Tab5', maker: 'M5Stack', chip: 'ESP32-P4', controller: 'ST7123', bus: 'dsi', w: 720, h: 1280, inch: 5.0, touch: true, tier: 'experimental', shape: 'rect', status: 'ready',
  reason: null, confirmations: 0, attribution: {source: 'https://docs.m5stack.com/en/core/Tab5', sources: ['https://docs.m5stack.com/en/core/Tab5']}};
const BOARDS = {cards: BOARDS_FIXTURE.boards.concat([TAB5]), lines: Object.assign({}, BOARDS_FIXTURE.lines, {'m5stack-tab5': {setup: TAB5_LINE, source: 'x'}})};
// The same card as the service would send it for a board whose controller borrows the ILI9341 init (HW-162).
const BORROWED = Object.assign({}, BOARDS, {cards: BOARDS_FIXTURE.boards.concat([Object.assign({}, TAB5, {borrowed: true})])});
const NATIVE = {usbVendorId: 0x303a, usbProductId: 0x1001};

// --- what is on screen: the page's own markup as a tree, each element's state read from the harness ---------------------------------------
const VOID = new Set(['input', 'br', 'img', 'meta', 'link', 'hr']);
const hasAttr = (attrs, name) => new RegExp('\\s' + name + '(?=\\s|$)').test(attrs);
function skeleton(html) {
  const text = html.replace(new RegExp('<script[^]*?</script>', 'g'), '').replace(new RegExp('<style[^]*?</style>', 'g'), '').replace(new RegExp('<!--[^]*?-->', 'g'), '');
  const nodes = [], stack = [];
  for (const m of text.matchAll(new RegExp('<(/)?([a-zA-Z][\\w-]*)((?:\\s+[\\w:-]+(?:="[^"]*")?)*)\\s*/?>', 'g'))) {
    const tag = m[2].toLowerCase();
    if (m[1]) { const at = stack.map(node => node.tag).lastIndexOf(tag); if (at >= 0) stack.length = at; continue; }
    const attr = name => (new RegExp('\\s' + name + '="([^"]*)"').exec(m[3]) || [])[1];
    const node = {tag, id: attr('id'), cls: attr('class') || '', steps: (attr('data-view') || '').split(' ').filter(Boolean), parent: stack[stack.length - 1] || null, hidden: hasAttr(m[3], 'hidden'), open: hasAttr(m[3], 'open')};
    nodes.push(node);
    if (!VOID.has(tag)) stack.push(node);
  }
  return nodes;
}
const HOSTS = ['banner', 'unplug', 'boardPick', 'boardNote', 'sendNote', 'sendBox', 'wifiStepHost', 'fpConfirm', 'fpProof', 'fpContribute', 'fpBox', 'probeWarn', 'fpChoice', 'slotPrimary', 'slotSecondary', 'slotLink'];
const CHOICE = new RegExp('data-(v|ask|pick|preview)=|id="fpAnswer\\d+"|id="fpAskSize\\d+"');
const CHOICE_IDS = ['roundChip', 'touchChip', 'chanProd', 'chanDev'];
const CLOSED = new RegExp('<details(?![^>]*\\sopen)[^>]*>(<summary>[^]*?</summary>)?[^]*?</details>', 'g');   // a closed disclosure shows its summary only

// What hides a node: its own flag, the view's, a closed disclosure above it, the card the CSS shows, and the parts of the detect card.
const activeCard = page => (page.$('cards').dataset.card === 'select' ? 'picker' : 'side');
const HIDERS = [
  (page, at) => (at.id ? page.$(at.id).hidden === true || !!page.$(at.id).dataset.vh || page.$(at.id).style.visibility === 'hidden' : at.hidden),
  (page, at, node) => at.tag === 'details' && at !== node && !(at.id ? page.$(at.id).open === true : at.open),
  (page, at) => (at.id === 'picker' || at.id === 'side') && at.id !== activeCard(page),
  (page, at) => at.id === 'fpCheck' && (page.$('fpCheck').dataset.state === 'todo' || !!page.$('cards').dataset.run),
  (page, at) => ['probeWarn', 'detectMore', 'fpChoice'].includes(at.id) && page.$('cards').dataset.card !== 'detect',
  (page, at) => at.id === 'fpBox' && page.$('cards').dataset.card === 'detect',
];
const drawn = (page, node) => { for (let at = node; at; at = at.parent) if (HIDERS.some(hides => hides(page, at, node))) return false; return true; };
const within = (node, id) => { for (let at = node; at; at = at.parent) if (at.id === id) return true; return false; };
const offered = (page, id) => !!id && !page.$(id).disabled && page.$(id).attrs['aria-disabled'] !== 'true';

// The buttons a host draws into itself, from its markup; a hidden one and the ones in a closed disclosure are not there.
function hostButtons(page, html) {
  const out = [];
  for (const tag of html.replace(CLOSED, '$1').matchAll(new RegExp('<button([^>]*)>', 'g'))) {
    const id = (new RegExp('\\sid="([^"]+)"').exec(tag[1]) || [])[1], el = id && page.$(id), cls = (new RegExp('class="([^"]*)"').exec(tag[1]) || [])[1] || '';
    if ((el && el.hidden === true) || (!el && hasAttr(tag[1], 'hidden'))) continue;
    out.push({id: id || '?', link: /\blink\b/.test(cls), choice: CHOICE.test(tag[0]), off: !!(el && el.disabled) || /aria-disabled="true"/.test(tag[1])});
  }
  return out;
}
// The buttons the page's own markup holds in the active card outside every host.
function markupButtons(page, tree, active) {
  const free = node => node.tag === 'button' && node.id && node.id !== 'cardBack' && within(node, active) && !HOSTS.some(id => within(node.parent, id)) && drawn(page, node) && !node.cls.split(' ').includes('chip');
  return tree.filter(free).map(node => ({id: node.id, link: /\blink\b/.test(node.cls), choice: CHOICE_IDS.includes(node.id), off: !offered(page, node.id)}));
}

// Everything a person can see and press on the active card.
function seen(page, tree) {
  const byId = new Map(tree.filter(node => node.id).map(node => [node.id, node])), active = activeCard(page);
  const hosts = HOSTS.filter(id => byId.has(id) && drawn(page, byId.get(id)));
  const callouts = [];
  if (hosts.includes('banner') && (page.$('banner').innerHTML || page.$('banner').textContent)) callouts.push('banner');
  if (byId.has('pickNote') && drawn(page, byId.get('pickNote')) && page.$('pickNote').textContent) callouts.push('pickNote');
  const buttons = markupButtons(page, tree, active);
  if (hosts.includes('unplug') && page.$('unplug').textContent) callouts.push('unplug');
  for (const id of hosts) {
    const html = page.$(id).innerHTML || '';
    for (const notice of html.replace(CLOSED, '$1').matchAll(new RegExp('class="notice', 'g'))) callouts.push(id + ' notice' + notice.index);
    buttons.push(...hostButtons(page, html));
  }
  return {callouts, buttons: buttons.filter(button => !button.link && !button.choice), links: buttons.filter(button => button.link), byId,
    choices: hosts.filter(id => new RegExp('data-v=|data-ask=|fpAnswer\\d').test(page.$(id).innerHTML || '')).length,
    stepBlocks: tree.filter(node => node.steps.length && drawn(page, node)),
    progress: drawn(page, byId.get('progress')) && !page.$('progress').hidden ? page.$('progress').dataset.state : null};
}

// The rules; `spec` names the step the state belongs to and the actions it cannot perform.
function stepRules(view, spec) {
  const foreign = view.stepBlocks.filter(node => !node.steps.includes(spec.step) && !(spec.also || []).includes(node.id));
  const broken = ['select', 'run'].includes(spec.step) ? [] : foreign.map(node => 'R1 ' + node.id + ' (step ' + node.steps.join('/') + ') is visible in the ' + spec.step + ' step');
  if (view.callouts.length > 1) broken.push('R2 ' + view.callouts.length + ' callouts: ' + view.callouts.join(', '));
  if (view.buttons.length > 2) broken.push('R3 ' + view.buttons.length + ' buttons: ' + view.buttons.map(button => button.id).join(', '));
  return broken;
}
function actionRules(page, view, spec) {
  const live = view.buttons.filter(button => !button.off), broken = [];
  for (const id of spec.impossible || []) if (view.byId.has(id) && drawn(page, view.byId.get(id)) && offered(page, id)) broken.push('R4 ' + id + ' is offered, and this state cannot perform it');
  if (view.progress === 'waiting' && !live.length && !view.choices) broken.push('R4 "waiting for your answer" is shown and nothing asks');
  if (!live.length && !view.links.length && !spec.working && !spec.still) broken.push('R4 no next action: no enabled button and no link');
  return broken;
}
function audit(page, tree, spec) {
  const view = seen(page, tree);
  return {broken: stepRules(view, spec).concat(actionRules(page, view, spec)), view};
}

// --- the states --------------------------------------------------------------------------------------------------------------------------
const picker = page => [...page.$('boardList').querySelectorAll('[data-pick]'), ...page.$('pickUnsupported').querySelectorAll('[data-pick]')];
function pick(page, id) { const button = picker(page).find(item => item.dataset.pick === id); if (!button) throw new Error('no board ' + id); button.click(); }
const tab5 = async (options = {}) => {
  const page = await detectPage(Object.assign({probe: {mode: 'silent'}, builds: BUILDS, boards: BOARDS, port: {info: NATIVE}, rom: {chip: 'ESP32-P4', flashId: 0x1840ef}, lang: 'de-DE'}, options));
  await page.clock.advance(100);
  return page;
};
const english = (options = {}) => detectPage(Object.assign({probe: {mode: 'silent'}, builds: BUILDS, boards: BOARDS, lang: 'en-US'}, options));
const PANEL = (page, extra = {}) => page.sim.say(Object.assign({t: 'panel', chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '0x0'}, extra));
// The silicon drops the port once and lists a new one `ms` later: a panel that restarts on its own USB.
async function reenumerate(page, ms) {
  const old = page.port;
  old.unplug(); page.ports.splice(page.ports.indexOf(old), 1);
  page.clock.setTimeout(() => { const fresh = new FakePort(page.sim, {info: old.info}); page.ports.push(fresh); page.fireSerial('connect', fresh); }, ms);
}

const installTab5 = async (options = {}, wait = 12000) => {
  const page = await tab5(options); pick(page, 'm5stack-tab5'); await page.clock.advance(300);
  await page.install('new', {chip: options.chip || 'ESP32-P4'}); await page.clock.advance(wait);
  return page;
};
const pressed = async (page, id, wait = 1500) => { page.$(id).click(); await page.clock.advance(wait); return page; };
const GOAL = ['installGo', 'updateGo'];
// A 4 MB flash under a board whose file names the 16 MB class: the page asks before it writes the smaller image.
const smaller = async () => {
  const page = await tab5({builds: [...BUILDS, {name: 'panel-esp32s3-4mb', chain: true}], rom: {chip: 'ESP32-S3', flashId: 0x1640ef, manualGate: true}});
  pick(page, 'esp32-4848s040c'); return pressed(page, 'installGo', 3000);
};

const STATES = [
  // before and around a run
  {name: 'list: no board chosen', spec: {step: 'select', still: true}, make: async () => english()},
  {name: 'board card: verified board', spec: {step: 'plan'}, make: async () => { const page = await english(); pick(page, 'waveshare-p4-7b'); return page; }},
  {name: 'board card: unverified board (Tab5)', spec: {step: 'plan'}, make: async () => { const page = await tab5(); pick(page, 'm5stack-tab5'); return page; }},
  {name: 'board card: a borrowed init (HW-162)', spec: {step: 'plan'}, make: async () => { const page = await english({boards: BORROWED}); pick(page, 'm5stack-tab5'); return page; }},
  {name: 'board card: a board the page cannot install', spec: {step: 'plan', impossible: GOAL}, make: async () => { const page = await english(); pick(page, 'adafruit_35_featherwing'); return page; }},
  {name: 'no Web Serial in this browser', spec: {step: 'banner', impossible: GOAL}, make: async () => { const page = await english({noSerial: true}); pick(page, 'waveshare-p4-7b'); return page; }},
  {name: 'port chooser dismissed', spec: {step: 'banner', impossible: GOAL}, make: async () => { const page = await tab5({port: {info: NATIVE}}); page.chooser.refuse = 'NotFoundError'; pick(page, 'm5stack-tab5'); return pressed(page, 'installGo', 500); }},
  {name: 'port chooser blocked by the browser', spec: {step: 'plan'}, make: async () => { const page = await tab5(); page.chooser.refuse = 'SecurityError'; pick(page, 'm5stack-tab5'); return pressed(page, 'installGo', 500); }},
  {name: 'the port will not open: another program holds it', spec: {step: 'banner', impossible: GOAL}, make: async () => {
    const page = await tab5(); pick(page, 'm5stack-tab5');
    page.port.open = async () => { throw Object.assign(new Error('Failed to open serial port.'), {name: 'NetworkError'}); };
    return pressed(page, 'installGo', 25000);
  }},
  // the write
  {name: 'preparing the write', spec: {step: 'work', working: true}, make: async () => { const page = await tab5(); pick(page, 'm5stack-tab5'); page.$('installGo').click(); await page.clock.advance(150); return page; }},
  {name: 'the flasher asks "Use this board" (a smaller flash than the board file names)', spec: {step: 'banner', also: ['progress']}, make: async () => smaller(false)},
  {name: 'the person declined the board', spec: {step: 'banner', also: ['progress']}, make: async () => { const page = await smaller(false); return pressed(page, 'flashNot', 2000); }},
  {name: 'no image of the chip fits the flash', spec: {step: 'plan'}, make: async () => installTab5({rom: {chip: 'ESP32-P4', flashId: 0x1640ef}}, 9000)},
  {name: 'the write stops part-way', spec: {step: 'banner', impossible: GOAL}, make: async () => installTab5({rom: {chip: 'ESP32-P4', flashId: 0x1840ef, failAt: 2}}, 9000)},
  {name: 'another program holds the port the flasher needs', spec: {step: 'banner', impossible: GOAL}, make: async () => installTab5({rom: {chip: 'ESP32-P4', flashId: 0x1840ef, busy: true}}, 9000)},
  {name: 'the chip stays silent: hold BOOT', spec: {step: 'banner', also: ['progress']}, make: async () => installTab5({rom: {chip: 'ESP32-P4', flashId: 0x1840ef, unreachable: true}}, 9000)},
  {name: 'the chip answers but is not identified', spec: {step: 'banner', impossible: GOAL}, make: async () => installTab5({rom: {chip: 'ESP32-P4', flashId: 0x1840ef, unidentified: true}}, 9000)},
  {name: 'a part of the image does not download', spec: {step: 'banner', impossible: GOAL}, make: async () => installTab5({missingParts: ['firmware/panel-esp32p4/panel.bin']}, 40000)},
  {name: 'the board is another chip than the card says', spec: {step: 'banner', impossible: GOAL}, make: async () => installTab5({rom: {chip: 'ESP32-S3', flashId: 0x1840ef}, chip: 'ESP32-S3'}, 9000)},
  {name: 'the setup service is down when Install is pressed', spec: {step: 'banner', impossible: GOAL}, make: async () => {
    const page = await tab5(); pick(page, 'm5stack-tab5'); page.boards.state.down = true; return pressed(page, 'installGo', 3000);
  }},
  // after the write: the board must say who it is
  {name: 'written, waiting for the panel to announce itself', spec: {step: 'work', working: true}, make: async () => installTab5({}, 2500)},
  {name: 'written, the panel stays silent for 9 s: Send is offered on the owner say-so', spec: {step: 'send'}, make: async (options = {}) => installTab5(options)},
  {name: 'the owner screenshot: written, the panel drops the port and never answers', spec: {step: 'banner', impossible: ['sendCfg', ...GOAL]}, make: async (options = {}) => {
    const page = await installTab5(options, 3000); await reenumerate(page, 2000); await page.clock.advance(30000); return page;
  }},
  {name: 'Send is offered while the port is gone', spec: {step: 'send', impossible: ['sendCfg'], working: true}, make: async (options = {}) => {
    const page = await installTab5(options); await reenumerate(page, 20000); await page.clock.advance(3000); return page;
  }},
  {name: 'the panel announces itself without settings: they are on their way (WEB-115)', spec: {step: 'work', working: true}, make: async () => { const page = await installTab5({}, 3000); PANEL(page, {chip: 'ESP32-P4', mac: '30:ED:A0:00:00:01'}); await page.clock.advance(500); return page; }},
  {name: 'an update finds settings on the board it did not write', spec: {step: 'send'}, make: async () => { const page = await tab5(); pick(page, 'm5stack-tab5'); await page.clock.advance(300); await page.install('panel', {chip: 'ESP32-P4'}); await page.clock.advance(3000); PANEL(page, {chip: 'ESP32-P4', cfg: 'stored', id: 'someone-else'}); await page.clock.advance(500); return page; }},
  {name: 'the panel announces itself with the settings written: done', spec: {step: 'check', still: true}, make: async () => { const page = await installTab5({}, 3000); PANEL(page, {chip: 'ESP32-P4', cfg: 'stored', id: 'm5stack-tab5'}); await page.clock.advance(500); return page; }},
  {name: 'an update the board table does not allow: the full install is offered', spec: {step: 'banner'}, make: async () => { const page = await tab5({rom: {chip: 'ESP32-P4', flashId: 0x1840ef, table: new Error('read failed')}}); pick(page, 'm5stack-tab5'); return pressed(page, 'updateGo', 4000); }},
  // sending the settings
  {name: 'Send was pressed: the line is out', spec: {step: 'send', working: true}, make: async () => { const page = await installTab5(); page.$('sendCfg').click(); await page.clock.advance(200); return page; }},
  {name: 'the board refused the settings', spec: {step: 'send'}, make: async () => { const page = await installTab5(); page.$('sendCfg').click(); await page.clock.advance(200); page.sim.say({t: 'setup', stored: false, err: 'bad pin map', note: 'pin 99 is not a pin'}); await page.clock.advance(300); return page; }},
  {name: 'the board answers that it is another board', spec: {step: 'send'}, make: async () => { const page = await installTab5(); page.$('sendCfg').click(); await page.clock.advance(200); page.sim.say({t: 'setup', stored: false, err: 'wrong board', i_am: 'dlc35010r'}); await page.clock.advance(300); return page; }},
  {name: 'the settings are stored, the panel restarts', spec: {step: 'send', working: true}, make: async () => { const page = await installTab5(); page.$('sendCfg').click(); await page.clock.advance(200); page.sim.say({t: 'setup', stored: true, mac: page.sim.mac, note: 'stored'}); await page.clock.advance(400); return page; }},
  {name: 'Send was pressed and the board never answers: Send again or Stop (WEB-75)', spec: {step: 'send'}, make: async () => { const page = await installTab5(); page.$('sendCfg').click(); await page.clock.advance(90000); return page; }},
  {name: 'the person stopped the wait on the board (WEB-75)', spec: {step: 'send', still: true}, make: async () => { const page = await installTab5(); page.$('sendCfg').click(); await page.clock.advance(20000); page.$('sendStop').click(); await page.clock.advance(300); return page; }},
  // the glass, Wi-Fi and the proof (the board file's own board, written and announced)
  {name: 'the glass asks the person to confirm', spec: {step: 'check', also: ['progress']}, make: async () => { const page = await pickedAndStored({wifi: false}); page.sim.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74}); await page.clock.advance(300); return page; }},
  {name: 'the glass asks the person to confirm: the orientation question (WEB-91)', spec: {step: 'check', also: ['progress']}, make: async () => { const page = await pickedAndStored({wifi: false}); page.sim.say({t: 'confirm', state: 'asking', input: 'touch', seconds: 30, target_px: 74}); await page.clock.advance(300); page.click('fpOrient'); await page.clock.advance(50); return page; }},
  {name: 'the glass asks for a typed code', spec: {step: 'check', also: ['progress']}, make: async () => { const page = await pickedAndStored({wifi: false}); page.sim.say({t: 'confirm', state: 'asking', input: 'digits', seconds: 30, code: '47'}); await page.clock.advance(300); return page; }},
  {name: 'the Wi-Fi step', spec: {step: 'wifi', also: ['progress'], waits: true}, make: async () => { const page = await pickedAndStored({wifi: false}); await confirmOnGlass(page, undefined, 'wait'); return page; }},
  {name: 'four corners touched: no screen proof is asked, the end', spec: {step: 'check', still: true}, make: async () => { const page = await pickedAndStored({wifi: false}); await confirmOnGlass(page); return page; }},
  {name: 'a panel that gives no verdict shows two digits and an arrow: the field is open', spec: {step: 'check'}, make: async () => { const page = await pickedAndStored({wifi: false}); await confirmOnGlass(page, null); return page; }},
  {name: 'a panel that gives no verdict shows a QR code: scan it or type the digits', spec: {step: 'check'}, make: async () => fpSession.oneGo({identify: true, fp: PROBED, verdict: null})},
  {name: 'detection: the probe was flashed and the board never answers', spec: {step: 'banner'}, make: async () => {
    const page = await detectPage({probe: {mode: 'silent'}, builds: BUILDS, rom: {chip: 'ESP32-S3', flashId: 0x1740ef}, lang: 'de-DE'}); await page.install('probe', {chip: 'ESP32-S3'}); await page.clock.advance(40000); return page;
  }},
  {name: 'detection: a candidate asks for consent', spec: {step: 'run'}, make: async () => consentPage({svc: fpSession.service({candidates: [STRONG], steps: undefined})})},
  {name: 'detection: no board matched', spec: {step: 'run'}, make: async () => fpSession({fp: PROBED, identify: true, svc: fpSession.service({candidates: [], steps: [{kind: 'none', commands: [], why: ''}]})})},
  {name: 'detection: the identify service is down', spec: {step: 'run'}, make: async () => { const page = await detectPage({probe: {mode: 'boot-report', fp: PROBED}, service: async () => { throw new TypeError('Failed to fetch'); }}); await openDetect(page); return page; }},
  {name: 'the Wi-Fi step: the panel refuses the network', spec: {step: 'wifi', also: ['progress']}, make: async () => {
    const page = await pickedAndStored({wifi: false}); await confirmOnGlass(page, undefined, 'wait');
    page.$('wifiSsid').value = 'Workshop'; page.$('wifiPass').value = 'secret-pass'; page.click('wifiSend'); await page.clock.advance(50);
    page.sim.say({t: 'setup', stored: false, err: 'bad ssid'}); await page.clock.advance(300); return page;
  }},
  {name: 'list: the board service is down', spec: {step: 'select'}, make: async () => { const page = await english({boards: {state: {down: true}}}); await page.clock.advance(3000); return page; }},
  {name: 'list: nothing matches the search', spec: {step: 'select'}, make: async () => { const page = await english(); page.$('pickFilter').value = 'zzzzqq'; page.$('pickFilter').fire('input'); await page.clock.advance(400); return page; }},
  // detection
  {name: 'detect panel before Start', spec: {step: 'run'}, make: async () => { const page = await detectPage({probe: {mode: 'boot-report', fp: PROBED}}); await page.clock.advance(60); await openDetect(page); return page; }},
  {name: 'detection: touch could not be checked, the error card blocks the confirmation (WEB-75)', spec: {step: 'run'}, make: async () => fpSession({fp: PROBED, identify: true, agree: true,
    steps: probeSteps([], () => ({t: 'touch', bus: 'spi', outcome: 'untestable', cause: 'map_unready', cs: -1, hits: []})),
    svc: fpSession.service({candidates: [STRONG, STRONG, STRONG], steps: [{kind: 'touch', commands: ['touch spi cs=33'], board: 'dlc35010r', line: 'id=dlc35010r', why: ''}]})})},
  {name: 'detection: the probe asks a question', spec: {step: 'run'}, make: async () => fpSession({fp: PROBED, identify: true, agree: false, steps: probeSteps(), wait: 16000})},
];

async function audited(state) { const page = await state.make(); return {page, result: audit(page, skeleton(page.html), state.spec)}; }
const read = () => (fs.existsSync(BASELINE) ? JSON.parse(fs.readFileSync(BASELINE, 'utf8')) : {states: {}});

module.exports = Object.assign(async function stepScenarios({check, scenario}) {
  const baseline = read().states, listed = Object.values(baseline).reduce((count, rules) => count + rules.length, 0);
  check(listed <= (read().max || 0), 'the baseline holds ' + listed + ' entries; it may only shrink (max ' + read().max + ')');
  // The check fails when the view does not do its work: a planted page that never hides a block, and one whose result never enters its step.
  await scenario('mutants: a view that hides nothing, a result that does not enter its step and a stale note are caught (WEB-82)', async function mutants() {
    const planted = [['the view hides nothing', [["if (show) delete $(id).dataset.vh; else $(id).dataset.vh = '1';", 'delete $(id).dataset.vh;']], 'the owner screenshot'],
      ['the do-not-unplug note stays while the port is gone', [["asks || S.link === 'retry' || S.link === 'gone';", 'asks;']], 'while the port is gone'],
      ['a result that stays in the work step', [["enter('send');\n    openSide();", 'openSide();']], 'Send is offered on the owner say-so']];
    for (const [what, mutate, which] of planted) {
      const state = STATES.find(candidate => candidate.name.includes(which));
      const page = await state.make({mutate}), result = audit(page, skeleton(page.html), state.spec);
      check(result.broken.length > 0, 'mutant not caught: ' + what);
    }
  });
  await scenario('a borrowed init is one callout that says so, in both languages, and the unverified text stands aside (HW-162)', async function borrowedCard() {
    for (const [language, say] of [['en-US', 'borrowed setup sequence that has not been seen on a real screen'], ['de-DE', 'geliehene Einrichtungssequenz']]) {
      const page = await english({boards: BORROWED, lang: language}); pick(page, 'm5stack-tab5');
      const note = page.$('boardNote').innerHTML;
      check(note.split('class="notice').length === 2 && note.includes(say), 'the borrowed card is one callout naming the borrowed setup: ' + note);
      check(!/Untested|Ungetestet/.test(note), 'the unverified callout stands aside: ' + note);
    }
    const plain = await english(); pick(plain, 'm5stack-tab5');
    check(/Untested/.test(plain.$('boardNote').innerHTML) && !/borrowed/.test(plain.$('boardNote').innerHTML), 'a board that borrows nothing keeps the unverified callout');
  });
  await scenario('the panel announce wait of nine seconds shows what is left of it and ends when Send is offered (WEB-82)', async function announceWait() {
    const waiting = await STATES.find(candidate => candidate.name.startsWith('written, waiting for the panel to announce itself')).make();
    const left = page => (page.$('progLeft').hidden ? '' : page.$('progLeft').textContent);
    check(/^Wartet noch höchstens [1-9] s\.$/.test(left(waiting)), 'waiting for the board to say who it is: ' + left(waiting));
    await waiting.clock.advance(10000);
    check(left(waiting) === '' && !waiting.$('sendCfg').disabled, 'nine seconds on, Send is offered on the owner say-so and no countdown is left: ' + left(waiting));
  });
  await scenario('the failure card takes the focus, the Install row keeps its place, the erasing install is never the primary, a too-small flash is said as that (WEB-82)', async function details() {
    const shot = STATES.find(candidate => candidate.name.includes('the owner screenshot')), page = await shot.make();
    check(page.document.activeElement === page.$('stuckAgain'), 'the button of the failure card has the focus the hidden Install held');
    const markup = (await english()).html;
    check(markup.indexOf('id="updateGo"') < markup.indexOf('id="installGo"') && !/id="wifiSsid"|id="wifiPass"/.test(markup.replace(new RegExp('<script[^]*?</script>', 'g'), '')), 'Update is above Install, and no card before the screen test holds a credential field (WEB-57)');
    const layout = await STATES.find(candidate => candidate.name.includes('table does not allow')).make();
    check(layout.$('banner').innerHTML.includes('<button class="btn" id="layoutCancel">') && layout.$('banner').innerHTML.includes('<button class="btn ghost" id="layoutInstall">'), 'Cancel is the primary of the layout card, the erasing install the ghost');
    const small = await STATES.find(candidate => candidate.name.includes('no image of the chip fits')).make();
    check(/4 MB Flash passt kein Panel-Image/.test(small.$('banner').textContent) && !/gebaut/.test(small.$('banner').textContent), 'a flash too small is not blamed on the chip: ' + small.$('banner').textContent);
  });
  for (const state of STATES) {
    await scenario(state.name + ': one step, one callout, two buttons, nothing impossible (WEB-82)', async () => {
      const {result} = await audited(state);
      const known = baseline[state.name] || [];
      const fresh = result.broken.filter(line => !known.some(entry => line.startsWith(entry.rule)));
      check(fresh.length === 0, state.name + ': ' + fresh.join(' | '));
      for (const entry of known) check(result.broken.some(line => line.startsWith(entry.rule)), 'the baseline entry for ' + state.name + ' (' + entry.rule + ') no longer applies: remove it');
    });
  }
}, {STATES, audited, skeleton, seen});

if (require.main === module) {
  (async () => {
    let fails = 0;
    for (const state of STATES) {
      try {
        const {page, result} = await audited(state);
        console.log((result.broken.length ? 'BREAKS ' : 'ok     ') + state.name);
        for (const line of result.broken) console.log('         ' + line);
        if (process.argv.includes('--print')) console.log('         ' + JSON.stringify({buttons: result.view.buttons.map(button => button.id), links: result.view.links.map(button => button.id), callouts: result.view.callouts, blocks: result.view.stepBlocks.map(node => node.id), progress: result.view.progress}));
        fails += result.broken.length ? 1 : 0;
      } catch (error) { console.log('THREW  ' + state.name + ' ' + (error.stack || error)); fails++; }
    }
    process.exit(fails ? 1 : 0);
  })();
}
