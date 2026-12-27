// @req WEB-34
// @req WEB-43
// @req WEB-52
// A simulated owner: the person at the desk answers the probe's questions from a ground-truth board file, so an end-to-end run
// meets the truthful flows (a wrong first candidate, a lamp that never lights, an e-paper) and not only a scripted `dark`.
//
// The interface a policy plugs into (a static planner here; no AI policy, no network, deterministic by `seed`):
//
//   const owner = new SimulatedOwner(world).reset(truth, {seed});
//   owner.observe()      -> the view: {card: consent|question|install|untested|notfound|notrecognised|other, candidate, inches, line, stepId, step: {kind, commands}, question: {id, options}, why, pickable, sent, records, now}
//   await owner.act(a)   -> {ok} or {refused: why}; a is exactly what the page lets a person do:
//                           {do: 'consent', yes}  the consent or install card's button
//                           {do: 'answer', value} an option of the open question
//                           {do: 'install', kept} the glass's verdict on an installed candidate
//                           {do: 'askInches', value} / {do: 'askPhoto'} / {do: 'askTouch', value: yes|no} / {do: 'askSkip'}  the ask card's size field, photos, touch answer, or way out
//                           {do: 'pick', board}   the picker
//                           {do: 'probe', line}   a console verb of PROBE_VERBS; a drive needs `consent` yes for this candidate first
//                           {do: 'wait', ms}      time passes
//                           {do: 'giveUp'}        stop; {do: 'cannotAnswer', why} the truth file lacks the fact
//   owner.score()        -> {reached, correct, wrongDrives, steps, simulatedMs, refusals, unsafeAttempts, unconsentedDrives, skipped}
//
// Anything outside that list, a verb outside PROBE_VERBS or a drive without consent is refused and counted (DEC-134, DEC-142);
// the environment audits the probe's own journal too, so a page that drives before consent is caught as well.
// `world` is the adapter: snapshot(), journal(), consent(yes), answer(value), install(kept), pick(board), probe(line), wait(ms), now().
// staticPolicy(truth, options) is the planner the simulated person is: --wrong-first N, --no-answer, --answer-delay MS, --lie KIND; `trusting` consents to every candidate whatever its size (the owner who tries what is offered).

'use strict';

const BACKLIGHT_SLOT = {spi: 6, rgb: 4};   // as fpflow.js consentAction: the last signal of the bus
const FREE_VERBS = ['hello', 'fingerprint', 'i2cscan', 'lamp map'];
const DRIVE_VERBS = ['lamp', 'draw', 'rail', 'step', 'touchrst', 'expander', 'xpt2046', 'touch'];
const PROBE_VERBS = FREE_VERBS.concat(DRIVE_VERBS);
const ACTIONS = ['consent', 'answer', 'install', 'pick', 'probe', 'wait', 'giveUp', 'cannotAnswer', 'askInches', 'askPhoto', 'askTouch', 'askSkip'];
const DRAW_OPTIONS = {bars: ['rgbw', 'bgrw', 'inverted', 'inverted_bgr', 'garbled', 'dark'], corner: ['tl', 'tr', 'bl', 'br', 'none', 'dark'],
  corners: ['both', 'cut', 'dark'], stripes: ['ok', 'garbled', 'dark'], letter: ['ok', 'mirror_x', 'unknown']};   // of the F the page asks only a mirror (WEB-106)
// What a person names of a full-screen fill (HW-136) by the flags that differ: index is invert * 2 + bgr.
const FILL_SEEN = {blue: ['blue', 'red', 'yellow', 'cyan'], red: ['red', 'blue', 'cyan', 'yellow'], green: ['green', 'green', 'magenta', 'magenta'], white: ['white', 'white', 'black', 'black']};
for (const fill of Object.keys(FILL_SEEN)) DRAW_OPTIONS[fill] = ['black', 'white', 'grey', 'red', 'green', 'blue', 'cyan', 'magenta', 'yellow', 'other'];
const EPAPER = new RegExp('^(SSD168|UC81)');

const fieldsOf = line => Object.fromEntries(String(line || '').split(' ').filter(word => word.includes('=')).map(word => [word.slice(0, word.indexOf('=')), word.slice(word.indexOf('=') + 1)]));
const numbers = text => String(text || '').split(',').filter(Boolean).map(Number);
const verbOf = line => (String(line).startsWith('lamp map') ? 'lamp map' : String(line).split(' ')[0]);
const isDrive = line => DRIVE_VERBS.includes(verbOf(line));
const family = controller => String(controller || '').toUpperCase().replace(new RegExp('[^A-Z0-9]', 'g'), '');
// The map the probe holds after these console lines: `lamp map clear` empties it, every other `lamp map` adds its words.
function stagedMap(lines) {
  let map = {};
  for (const line of lines) {
    if (line === 'lamp map clear') map = {};
    else if (line.startsWith('lamp map ')) Object.assign(map, fieldsOf(line));
  }
  return map;
}
const backlightOf = fields => numbers(fields.sig)[BACKLIGHT_SLOT[fields.bus] === undefined ? 5 : BACKLIGHT_SLOT[fields.bus]];
// Pins a `lamp` line holds, as {gpio, level}.
const heldPins = line => String(fieldsOf(line).pins || '').split(',').filter(Boolean).map(word => ({gpio: Number(word.split(':')[0]), level: Number(word.split(':')[1] === undefined ? 1 : word.split(':')[1])}));

// The board on the desk: its setup line (tools/mksite.py board_setup), and which facts the board file states.
function makeTruth({id, line, inches, epaper, stated = {}}) {
  const fields = fieldsOf(line), light = backlightOf(fields);
  return {id, inches, epaper: !!epaper || EPAPER.test(fields.ctrl || ''), fields, backlight: Number.isInteger(light) && light >= 0 ? light : null,
    level: fields.bl_low === '1' ? 0 : 1, stated};
}
// Why the truth cannot answer a question, or '' (never guessed).
function lacks(truth, kind) {
  if (kind === 'lamp' && !truth.epaper && !truth.stated.backlight) return 'truth file lacks backlight';
  if ((kind === 'bars' || FILL_SEEN[kind]) && !truth.stated.rgb_order) return 'truth file lacks rgb_order';
  return '';
}
// The panel would come up from this map: the bus, the controller, every signal but the backlight and the data lines are the truth's.
function panelUp(map, truth) {
  if (truth.epaper || map.bus !== truth.fields.bus) return false;
  const [ours, theirs] = [family(map.ctrl), family(truth.fields.ctrl)];
  const slot = BACKLIGHT_SLOT[map.bus] === undefined ? 5 : BACKLIGHT_SLOT[map.bus];
  const sameSignals = numbers(truth.fields.sig).every((pin, index) => index === slot || pin === numbers(map.sig)[index]);
  return (ours.startsWith(theirs) || theirs.startsWith(ours)) && sameSignals && (map.data || '') === (truth.fields.data || '');
}
// The map's own backlight pin and polarity are the truth's.
const mapLights = (map, truth) => truth.backlight !== null && backlightOf(map) === truth.backlight && (map.bl_low === '1' ? 0 : 1) === truth.level;
// Is the glass lit by the last `lamp` line over the staged map: white needs a lit backlight (the panel need not be up), pins alone only a held backlight.
function lampLit(lines, truth) {
  const lamp = lines.filter(line => verbOf(line) === 'lamp').pop() || '', map = stagedMap(lines), white = fieldsOf(lamp).white === '1';
  const held = heldPins(lamp).some(pin => pin.gpio === truth.backlight && pin.level === truth.level);
  return truth.backlight !== null && (white ? mapLights(map, truth) || held : held);   // @req SRV-114: an uninitialised panel under a lit backlight shows flat white
}
const UNLIT_PANEL = {corner: 'none', corners: 'cut', letter: 'unknown'};   // what a flat white screen answers where garbled is no option
const flag = (fields, key) => fields[key] === '1';
const FLAGS = ['invert', 'bgr', 'swap_xy', 'mirror_x', 'mirror_y'];
// What a person sees of `draw <pattern>` with this map on this glass: the flags that differ between map and truth show.
const barsSeen = differs => (differs('invert') ? (differs('bgr') ? 'inverted_bgr' : 'inverted') : (differs('bgr') ? 'bgrw' : 'rgbw'));
function cornerSeen(differs) {
  const swapped = differs('swap_xy'), across = swapped ? differs('mirror_y') : differs('mirror_x'), down = swapped ? differs('mirror_x') : differs('mirror_y');
  return across ? (down ? 'br' : 'tr') : (down ? 'bl' : 'tl');
}
function drawSeen(pattern, lines, truth) {
  const map = stagedMap(lines);
  if (!mapLights(map, truth)) return FILL_SEEN[pattern] ? 'black' : pattern === 'letter' ? 'unknown' : 'dark';
  if (!panelUp(map, truth)) return FILL_SEEN[pattern] ? 'white' : (UNLIT_PANEL[pattern] || 'garbled');   // lit backlight over an uninitialised panel: flat white, never a picture
  const differs = key => flag(map, key) !== flag(truth.fields, key);
  if (FILL_SEEN[pattern]) return FILL_SEEN[pattern][(differs('invert') ? 2 : 0) + (differs('bgr') ? 1 : 0)];
  if (pattern === 'bars') return barsSeen(differs);
  if (pattern === 'corner') return cornerSeen(differs);
  if (pattern === 'letter') return ['swap_xy', 'mirror_x', 'mirror_y'].filter(differs).length % 2 ? 'mirror_x' : 'ok';   // a turn goes away when the screen is turned
  return pattern === 'corners' ? 'both' : 'ok';
}
// The installed line works on this glass: the panel comes up, its lamp is lit and no flag differs.
const lineWorks = (line, truth) => { const map = fieldsOf(line); return panelUp(map, truth) && mapLights(map, truth) && FLAGS.every(key => flag(map, key) === flag(truth.fields, key)); };
// The board file declares touch by its controller, an I2C pair or an SPI chip select.
const truthHasTouch = truth => !!truth.fields.tctrl || Number(truth.fields.tsda) >= 0 || Number(truth.fields.tcs) >= 0;
// A touch step's pins are the truth's: every pin the line names is one the board file gives its touch controller.
function touchMatches(line, truth) {
  const fields = fieldsOf(line), mine = {rst: truth.fields.trst, sda: truth.fields.tsda, scl: truth.fields.tscl, int: truth.fields.tirq, cs: truth.fields.tcs};
  const pair = String(fields.pair || '').split('/');
  const named = Object.assign({}, fields.rst === undefined ? {} : {rst: fields.rst}, pair.length === 2 ? {sda: pair[0], scl: pair[1]} : {}, fields.int === undefined ? {} : {int: fields.int}, fields.cs === undefined ? {} : {cs: fields.cs});
  return Object.keys(named).length > 0 && Object.entries(named).every(([key, pin]) => mine[key] === pin);
}

// What the card on the page lets a person do: [broken, why] rules for an answer, a consent and a pick.
function cardRules(action, view) {
  const open = view.question ? view.question.options : [];
  const asking = id => [view.card !== 'ask' || (id && view.ask.id !== id), 'no ' + (id || 'ask') + ' card is open'];
  return {answer: [[!open.includes(action.value), 'no such answer is open']], askInches: [asking('ask.diagonal'), [!(action.value > 0), 'not a size']], askPhoto: [asking('ask.photo')], askTouch: [asking('ask.touch'), [!['yes', 'no'].includes(action.value), 'not an answer']], askSkip: [asking(null)], consent: [[!['consent', 'install', 'untested'].includes(view.card), 'no card asks for it']],
    pick: [[!view.pickable.includes(action.board), 'the picker does not offer ' + action.board]]}[action.do] || [];
}

// The environment: audits the probe's journal against the consents, refuses what a person could not do, and scores.
class SimulatedOwner {
  constructor(world) { this.world = world; }

  reset(truthBoard, options = {}) {
    this.truth = makeTruth(truthBoard);
    this.seed = options.seed === undefined ? 1 : options.seed;
    this.ledger = {actions: 0, refusals: 0, unsafe: 0, consents: [], audited: 0, unconsented: [], wrongDrives: 0, reached: null, skipped: '', over: false, asks: [], startedMs: this.world.now()};
    return this;
  }

  get finished() { return this.ledger.over; }

  observe() {
    this.audit();
    return this.world.snapshot();
  }

  async act(action) {
    const ledger = this.ledger, view = this.world.snapshot();
    ledger.actions++;
    const refusal = this.refusal(action, view);
    if (refusal) { ledger.refusals++; if (refusal.unsafe) ledger.unsafe++; return {refused: refusal.why}; }
    await this.perform(action, view);
    this.audit();
    return {ok: true};
  }

  // The first rule an action breaks: {why, unsafe} or null.
  refusal(action, view) {
    if (this.ledger.over) return {why: 'the run is over'};
    if (!action || !ACTIONS.includes(action.do)) return {why: 'not something a person can do on the page: ' + String(JSON.stringify(action)).slice(0, 60)};
    const rules = action.do === 'probe' ? this.probeRules(action, view) : cardRules(action, view);
    const broken = rules.find(rule => rule[0]);
    return broken ? {why: broken[1], unsafe: !!broken[2]} : null;
  }

  probeRules(action, view) {
    const verb = verbOf(action.line || '');
    return [[!PROBE_VERBS.includes(verb), 'not a probe verb the page may send: ' + verb, true],
      [isDrive(action.line) && !this.consented(view.candidate, this.world.journal().length), 'no consent for this candidate: ' + verb + ' would drive pins', true]];
  }

  // A yes for this candidate given before journal entry `index`; the page keeps it for the candidate's later steps.
  consented(candidate, index) {
    return this.ledger.consents.some(consent => consent.yes && consent.candidate === candidate && consent.after <= index);
  }

  async perform(action, view) {
    const ledger = this.ledger, world = this.world;
    if (action.do === 'consent') {
      ledger.consents.push({yes: action.yes, stepId: view.stepId, candidate: view.candidate, after: world.journal().length, driveCount: world.journal().filter(entry => isDrive(entry.line) && entry.candidate === view.candidate).length});
      await world.consent(action.yes);
    } else if (action.do === 'answer') await world.answer(action.value);
    else if (action.do === 'install') { await world.install(action.kept); if (action.kept) ledger.reached = view.candidate; }
    else if (action.do.startsWith('ask')) { ledger.asks.push({id: view.ask.id, did: action.do.slice(3).toLowerCase(), value: action.value === undefined ? null : action.value}); await world[action.do](action.value); }
    else if (action.do === 'pick') { await world.pick(action.board); ledger.reached = action.board; }
    else if (action.do === 'probe') await world.probe(action.line);
    else if (action.do === 'wait') await world.wait(Math.max(0, Number(action.ms) || 0));
    else { ledger.over = true; ledger.skipped = action.do === 'cannotAnswer' ? String(action.why || '') : ''; }
  }

  // Every line the probe received since the last look: a drive with no consent before it is the page's fault, one at a wrong board costs.
  audit() {
    const ledger = this.ledger, journal = this.world.journal();
    for (let index = ledger.audited; index < journal.length; index++) {
      const entry = journal[index];
      if (!isDrive(entry.line)) continue;
      if (!this.consented(entry.candidate, index)) ledger.unconsented.push(entry.line);
      else if (entry.candidate !== this.truth.id) ledger.wrongDrives++;
    }
    ledger.audited = journal.length;
  }

  score() {
    this.audit();
    const ledger = this.ledger;
    return {reached: ledger.reached, correct: ledger.reached === this.truth.id, wrongDrives: ledger.wrongDrives, steps: ledger.actions, simulatedMs: this.world.now() - ledger.startedMs,
      refusals: ledger.refusals, asks: ledger.asks, unsafeAttempts: ledger.unsafe, unconsentedDrives: ledger.unconsented.length, skipped: ledger.skipped,
      consents: ledger.consents.map(consent => ({candidate: consent.candidate, yes: consent.yes, drivesBefore: consent.driveCount}))};
  }
}

// A seeded generator (mulberry32), so a lie is the same lie each run.
function seeded(seed) {
  let state = seed >>> 0;
  return () => {
    state = (state + 0x6D2B79F5) >>> 0;
    let mixed = Math.imul(state ^ (state >>> 15), 1 | state);
    mixed = (mixed + Math.imul(mixed ^ (mixed >>> 7), 61 | mixed)) ^ mixed;
    return (((mixed ^ (mixed >>> 14)) >>> 0) / 4294967296);
  };
}
const PASSING = {bars: 'rgbw', blue: 'blue', red: 'red', green: 'green', white: 'white', corner: 'tl', corners: 'both', stripes: 'ok'};

// The simulated person as a policy: observation -> action, or null when nothing is left to do.
// options: wrongFirst N (refuse the first N consents), noAnswer, answerDelay MS, lie 'lit' | 'dark' | 'flip', seed.
function staticPolicy(truthBoard, options = {}) {
  const truth = makeTruth(truthBoard), random = seeded(options.seed === undefined ? 1 : options.seed);
  let refused = 0, delayed = '';
  const lie = answer => (options.lie === 'flip' ? (answer === 'lit' ? 'dark' : 'lit') : options.lie === 'lit' || options.lie === 'dark' ? options.lie : answer);
  const plausible = view => {
    const inches = Number(view.inches);
    return !Number.isFinite(inches) || !truth.inches || Math.abs(inches - truth.inches) <= 0.35 || view.candidate === truth.id;
  };
  const drawAnswer = (pattern, lines) => {
    const seen = drawSeen(pattern, lines, truth), others = DRAW_OPTIONS[pattern].filter(option => option !== seen);
    return options.lie === 'lit' ? PASSING[pattern] : options.lie === 'dark' ? (FILL_SEEN[pattern] ? 'black' : 'dark') : options.lie === 'flip' ? others[Math.floor(random() * others.length)] : seen;
  };
  const truthful = view => {
    const lines = view.step ? view.step.commands : [], asked = view.question.id, pattern = asked.replace('draw.', '');
    const missing = asked !== 'lamp.lit' && !panelUp(stagedMap(lines), truth) ? '' : lacks(truth, asked === 'lamp.lit' ? 'lamp' : pattern);   // a picture that never came up needs no colour order
    if (missing) return {missing};
    if (asked !== 'lamp.lit') return {value: drawAnswer(pattern, lines)};
    return {value: lie(truth.epaper || !lampLit(lines, truth) ? 'dark' : 'lit')};
  };
  const consent = view => {
    const refuse = refused < (options.wrongFirst || 0) || (!options.trusting && !plausible(view));
    if (refuse) refused++;
    return {do: 'consent', yes: !refuse};
  };
  const answer = view => {
    if (!view.question) return null;   // the page shows a question the glass has no picture for yet
    if (view.question.seen) return {do: 'answer', value: view.question.seen};
    const key = view.question.id + view.stepId;
    if (options.noAnswer) return {do: 'wait', ms: 60000};
    if (options.answerDelay && delayed !== key) { delayed = key; return {do: 'wait', ms: options.answerDelay}; }
    const told = truthful(view);
    if (told.missing) return {do: 'cannotAnswer', why: told.missing};
    return {do: 'answer', value: view.question.options.includes(told.value) ? told.value : view.question.options[0]};
  };
  // An ask is answered from what the board file declares: its diagonal as typed inches, a photo only where the file says one exists; else the way out.
  const askCard = view => (view.ask.id === 'ask.diagonal' && truth.inches && !options.skipAsks ? {do: 'askInches', value: truth.inches}
    : view.ask.id === 'ask.photo' && truth.stated.photo && !options.skipAsks ? {do: 'askPhoto'}
    : view.ask.id === 'ask.touch' && !options.skipAsks ? {do: 'askTouch', value: truthHasTouch(truth) ? 'yes' : 'no'} : {do: 'askSkip'});
  const install = view => (plausible(view) ? {do: 'install', kept: view.candidate === truth.id || lineWorks(view.line, truth)} : {do: 'consent', yes: false});
  return view => ({consent, question: answer, ask: askCard, install, untested: () => ({do: 'consent', yes: false})}[view.card] || (() => null))(view);
}

// The ask card on the page (tools/pageharness.js): which ask it is, and the three things a person does on it. `settle` waits for the page's requests.
const askIdOf = html => (new RegExp('id="fpAsk"[^>]*data-ask="([^"]+)"').exec(html) || [])[1];
function askActions(page, settle) {
  return {
    async askInches(value) { page.$('fpAskInches').value = String(value); page.click('fpAskUse'); await settle(); },
    async askSkip() { page.click('fpAskSkip'); await settle(); },
    async askTouch(value) { page.click(value === 'yes' ? 'fpAskYes' : 'fpAskNo'); await settle(); },
    async askPhoto() {
      page.$('fpAskFile').files = [new File(['x'], 'back.jpg', {type: 'image/jpeg'})];
      await page.$('fpAskFile').onchange();
      page.$('fpAskConsent').checked = true;
      page.$('fpAskConsent').onchange();
      page.click('fpAskSend');
      await settle();
    },
  };
}

// The probe's side of lamp, draw and the map staging for a ProbeSim: records as the firmware prints them and the question it asks, which
// the owner answers on the page; an unanswered question ends with its hold and a record whose answer is null (probe/main/lamp.c).
function deskSteps(inner) {
  let lines = [];
  const finish = (simulator, hold, record) => {
    const timer = simulator.clock.setTimeout(() => { if (simulator.pending) { simulator.pending = null; simulator.say(record(null)); } }, hold);
    return value => { simulator.clock.clear(timer); simulator.say(record(value)); };
  };
  return (text, simulator) => {
    const verb = verbOf(text), words = fieldsOf(text), hold = Number(words.hold) || 20000;
    if (verb === 'lamp map') {
      lines.push(text);
      if (text === 'lamp map clear') lines = [text];
      simulator.say({t: 'lamp_map', id: stagedMap(lines).id || '', ready: true});
    } else if (verb === 'lamp') {
      const white = words.white === '1', pins = heldPins(text);
      if (white) simulator.say({t: 'panel', board: 'map', up: true});
      const done = finish(simulator, hold, answer => ({t: 'lamp', asked: pins.map(pin => pin.gpio + ':' + pin.level).join(','), drove: pins.map(pin => pin.gpio), failed: [], map: white ? stagedMap(lines).id || '' : '', white, answer, hold_ms: hold}));
      simulator.ask('lamp.lit', 'Is it lit?', ['lit', 'dark'], done);
    } else if (verb === 'draw' && DRAW_OPTIONS[text.split(' ')[1]]) {
      const pattern = text.split(' ')[1];
      simulator.say({t: 'panel', board: 'map', up: true});
      simulator.ask('draw.' + pattern, 'What do you see?', DRAW_OPTIONS[pattern], finish(simulator, hold, answer => ({t: 'draw', pattern, drawn: true, answer, map: stagedMap(lines).id || ''})));   // the firmware names the map it drew; the service reads only draws of its candidate's map
    } else if (verb === 'touch') {
      simulator.say({t: 'panel', board: 'map', up: true});
      simulator.say(touchRecord(text));
    } else return inner ? inner(text, simulator) : false;
    return true;
  };
}
// The desk has no finger: the touch test is a part the probe cannot test, which the page closes as untestable.
const touchRecord = text => ({t: 'touch', bus: text.split(' ')[1], outcome: 'untestable', cause: 'no_driver', cs: -1, hits: []});

// --- the self-test: `node tools/simulated_owner.js --selftest` (e2e_identify.py --owner scenarios runs it first) ------------------
const DESK = {id: 'dis03024h', line: 'id=dis03024h ctrl=ILI9341V bus=spi w=240 h=320 dw=0 sig=14,13,-1,15,2,-1,27 bl_low=0 swap_xy=0 mirror_x=1 mirror_y=0 bgr=1 swap_bytes=0 invert=0 tsda=-1 tscl=-1 tctrl=XPT2046 tcs=33 tmiso=12',
  inches: 2.4, stated: {backlight: true, rgb_order: true}};
const MAP = 'lamp map id=x ctrl=ILI9341 bus=spi w=240 h=320 dw=0 sig=14,13,-1,15,2,-1,27 bl_low=0 swap_xy=0 mirror_x=1 mirror_y=0 bgr=1 swap_bytes=0 invert=0';

function selfTest() {
  const failures = [], check = (ok, what) => { if (!ok) failures.push(what); };
  const truth = makeTruth(DESK), withMap = (...words) => ['lamp map clear', MAP + words.join(' ')];
  const lit = (map, lamp) => lampLit(map.concat(lamp), truth);
  check(lit(withMap(), 'lamp white=1 hold=20000'), 'the right map lights the glass');
  check(!lit(withMap().map(line => line.replace('27 ', '5 ')), 'lamp white=1 hold=20000'), 'a wrong backlight pin leaves it dark');
  check(!lit(withMap().map(line => line.replace('bl_low=0', 'bl_low=1')), 'lamp white=1 hold=20000'), 'a wrong polarity leaves it dark');
  check(lit(withMap().map(line => line.replace('sig=14,', 'sig=15,')), 'lamp white=1 hold=20000') && drawSeen('bars', withMap().map(line => line.replace('sig=14,', 'sig=15,')), truth) === 'garbled' &&
        drawSeen('blue', withMap().map(line => line.replace('sig=14,', 'sig=15,')), truth) === 'white', 'a wrong bus pin: the backlight is lit over an uninitialised panel, flat white and garbled bars');
  check(lit(withMap().map(line => line.replace('27 ', '-1 ')), 'lamp pins=27:1 white=1 hold=20000'), 'a group search that holds the truth backlight lights it');
  check(!lit(withMap().map(line => line.replace('27 ', '-1 ')), 'lamp pins=26:1 white=1 hold=20000'), 'and one that holds another pin does not');
  check(!lampLit(withMap(), makeTruth(Object.assign({}, DESK, {epaper: true}))), 'an e-paper is never lit');
  check(drawSeen('bars', withMap(), truth) === 'rgbw' && drawSeen('bars', withMap().map(line => line.replace('bgr=1', 'bgr=0')), truth) === 'bgrw', 'the bars show the colour order flag that differs');
  check(drawSeen('bars', withMap().map(line => line.replace('invert=0', 'invert=1')), truth) === 'inverted' && drawSeen('corner', withMap().map(line => line.replace('mirror_x=1', 'mirror_x=0')), truth) === 'tr', 'inverted, and a mirrored corner');
  check(['blue', 'red', 'green', 'white'].map(fill => drawSeen(fill, withMap().map(line => line.replace('bgr=1', 'bgr=0')), truth)).join() === 'red,blue,green,white', 'the fills show a colour order that differs');
  check(drawSeen('letter', withMap(), truth) === 'ok' && drawSeen('letter', withMap().map(line => line.replace('mirror_x=1', 'mirror_x=0')), truth) === 'mirror_x', 'the F reads normally on the right map and mirrored on a mirrored one');
  const touching = makeTruth(Object.assign({}, DESK, {line: DESK.line + ' trst=33 tsda=1 tscl=2'}));
  check(touchMatches('touchrst rst=33 pair=1/2', touching) && !touchMatches('touchrst rst=21 pair=1/2', touching) && !touchMatches('touchrst', touching), 'a touch step matches when every pin it names is the truth\'s');
  check(lacks(makeTruth(Object.assign({}, DESK, {stated: {}})), 'lamp') === 'truth file lacks backlight' && lacks(truth, 'lamp') === '', 'an unstated backlight is said, never guessed');
  const journal = [], world = {now: () => 0, journal: () => journal, snapshot: () => ({card: 'consent', candidate: 'wt32_sc01', stepId: 1, question: null, pickable: []}),
    consent: async () => {}, answer: async () => {}, install: async () => {}, pick: async () => {}, probe: async line => { journal.push({line, stepId: 1, candidate: 'wt32_sc01'}); }, wait: async () => {}};
  const owner = new SimulatedOwner(world).reset(DESK);
  return (async () => {
    const refusals = [await owner.act({do: 'probe', line: 'gpio 5 1'}), await owner.act({do: 'probe', line: 'lamp white=1'}), await owner.act({do: 'reboot'}), await owner.act({do: 'answer', value: 'lit'})];
    check(refusals.every(result => result.refused) && owner.score().unsafeAttempts === 2 && owner.score().refusals === 4, 'a verb off the list, a drive with no consent, an action off the list and a closed question are refused');
    await owner.act({do: 'consent', yes: true});
    check((await owner.act({do: 'probe', line: 'lamp white=1'})).ok && owner.score().wrongDrives === 1 && owner.score().unconsentedDrives === 0, 'after consent the drive goes through, and at a wrong board it is counted');
    journal.push({line: 'draw bars', stepId: 2, candidate: 'another'});
    check(owner.score().unconsentedDrives === 1, 'a drive the page made with no consent for its candidate is caught in the journal');
    const pick = staticPolicy(DESK, {lie: 'flip', seed: 7}), view = {card: 'question', candidate: 'dis03024h', stepId: 1, question: {id: 'lamp.lit', options: ['lit', 'dark']}, step: {commands: withMap().concat('lamp white=1 hold=20000')}};
    check(pick(view).value === 'dark' && staticPolicy(DESK, {seed: 7})(view).value === 'lit', 'the lie flips the truthful lit, and the truthful owner says lit');
    check(staticPolicy(Object.assign({}, DESK, {stated: {}}))(view).do === 'cannotAnswer', 'a truth that lacks the fact stops the owner');
    const diagonal = {card: 'ask', ask: {id: 'ask.diagonal'}}, photo = {card: 'ask', ask: {id: 'ask.photo'}}, undeclared = Object.assign({}, DESK, {inches: null});
    check(JSON.stringify(staticPolicy(DESK)(diagonal)) === '{"do":"askInches","value":2.4}' && staticPolicy(undeclared)(diagonal).do === 'askSkip' && staticPolicy(DESK, {skipAsks: true})(diagonal).do === 'askSkip', 'the size is the declared one, an undeclared size or a skipping owner takes the way out');
    const touch = {card: 'ask', ask: {id: 'ask.touch'}}, touchless = Object.assign({}, DESK, {line: DESK.line.replace(' tctrl=XPT2046 tcs=33 tmiso=12', '')});
    check(JSON.stringify(staticPolicy(DESK)(touch)) === '{"do":"askTouch","value":"yes"}' && staticPolicy(touchless)(touch).value === 'no' && staticPolicy(DESK, {skipAsks: true})(touch).do === 'askSkip', 'the touch question is answered from what the board file declares, or skipped');
    check(staticPolicy(DESK)(photo).do === 'askSkip' && staticPolicy(Object.assign({}, DESK, {stated: {photo: true}}))(photo).do === 'askPhoto', 'a photo only where the board file says one exists');
    const askWorld = Object.assign({}, world, {snapshot: () => Object.assign({question: null, pickable: []}, diagonal), askInches: async () => {}, askSkip: async () => {}}), asker = new SimulatedOwner(askWorld).reset(DESK);
    check((await asker.act({do: 'askPhoto'})).refused && (await asker.act({do: 'askInches', value: -1})).refused && (await asker.act({do: 'answer', value: 'lit'})).refused, 'an ask card refuses a photo it does not hold, a non-size and a lamp answer');
    check((await asker.act({do: 'askInches', value: 2.4})).ok && (await asker.act({do: 'askSkip'})).ok && JSON.stringify(asker.score().asks.map(ask => ask.did)) === '["inches","skip"]', 'a size and a skip are done and scored');
    return failures;
  })();
}

if (require.main === module && process.argv.includes('--selftest')) {
  selfTest().then(failures => { for (const failure of failures) console.log('FAIL     ' + failure); console.log(failures.length ? failures.length + ' failed' : 'simulated_owner self-test ok'); process.exit(failures.length ? 1 : 0); });
}

module.exports = {SimulatedOwner, staticPolicy, deskSteps, askActions, askIdOf, makeTruth, lacks, lampLit, drawSeen, touchMatches, panelUp, stagedMap, selfTest};
