// @req WEB-101
// @req WEB-24
// @req WEB-111
// The one property every journey is judged by, checked on every state it passes through rather than written out per
// test: a journey either reaches a working panel, or it ends at a state that is true of the board and names a next
// action the person can take.
//
// Three ways a state fails, and each is a fault the owner met on 2026-12-25:
//   dead end      - no enabled action, and the page is not working or waiting on something that then arrives.
//   cannot help   - the journey ended here and no action it offers leads anywhere.
//   contradicted  - the page says something the board's own console denies ("this board did not say who it is",
//                   while the board answered every `id` poll within 30 ms).
//
// A new claim cannot appear without an entry: every warning the page shows during a run is in claims.js, with the console
// evidence that would refute it, or the run is marked `unjudged` and fails. A claim of success needs its evidence too, and
// a journey names the end it must reach, so a page that stops short of it is red however calm it looks.
'use strict';

const {CLAIMS, SUCCESS, KEPT, REVERTED} = require('./claims');
const DONE_HERE = [...SUCCESS, 'confirm.skipped', 'contrib.sent', 'page.browser.copied', 'page.phone.head'];   // after the last two, the way on is another browser or a computer
const {find, says, quoted} = require('./texts');
const {recordFaults, evidenceOf} = require('./record');

// What the page says while it is still doing something; a state like this is not a dead end if another state follows.
const TRANSIENT = /^(working|waiting)$/;

// One state of the page as a person meets it.
async function stateNow(rig) {
  return rig.page.evaluate(() => {
    const visible = element => !!element && !element.hidden && element.offsetParent !== null;
    const progress = document.getElementById('progress');
    const actions = [...document.querySelectorAll('button, a.btn, input[type=submit]')]
      .filter(element => visible(element) && !element.disabled)
      .map(element => ({id: element.id || '', primary: element.classList.contains('btn') && !element.classList.contains('ghost'), label: (element.innerText || element.value || '').trim().slice(0, 60)}))
      .filter(action => action.label);
    // What a person reads as "where am I": the card's own heading, the status line, the banner and what the page said.
    const heads = [...document.querySelectorAll('h1, h2, h3, #cardHead, #progStatus, #banner, #cardSaid, #cardSummary, #flashSaid, #installSaid, #sendMsg, #fpChoiceMsg, #question, .notice strong')]
      .filter(visible).map(element => element.innerText.trim().replace(/\s+/g, ' ').slice(0, 120)).filter(Boolean);
    const warnings = [...document.querySelectorAll('.notice.warn, .notice.bad, .error, #wifiErr, #mismatch, #flashNot')]
      .filter(visible).map(element => element.innerText.trim()).filter(Boolean);
    // The sentence under a heading, where a verdict is written ("The test passed."): judged like a heading, and scoped
    // to the cards rather than taken off the whole body, so a claim is read against what a person was told here.
    const notices = [...document.querySelectorAll('.notice, #fpTestPassed, #installSaid, #cardSaid, #cardSummary, #result')]
      .filter(visible).map(element => element.innerText.trim().replace(/\s+/g, ' ').slice(0, 200)).filter(Boolean);
    // A label a person cannot read whole: cut at the button's edge, past the screen's, or with a word broken across two lines.
    const brokenWord = element => {
      const walker = document.createTreeWalker(element, NodeFilter.SHOW_TEXT);
      for (let node; (node = walker.nextNode());) for (const word of node.data.matchAll(/[^\s\u00ad\/-]+/g)) {
        const range = document.createRange();
        range.setStart(node, word.index); range.setEnd(node, word.index + word[0].length);
        if (new Set([...range.getClientRects()].filter(box => box.width > 0).map(box => Math.round(box.top))).size > 1) return word[0];
      }
      return '';
    };
    const cut = [...document.querySelectorAll('button, a.btn')].filter(element => visible(element) && element.innerText.trim()).map(element => {
      const box = element.getBoundingClientRect(), label = element.innerText.trim().replace(/\s+/g, ' ').slice(0, 60), broken = brokenWord(element);
      if (broken) return `"${label}" breaks inside "${broken}"`;
      return element.scrollWidth > element.clientWidth + 1 || box.right > document.documentElement.clientWidth + 1 ? `"${label}" is cut off` : '';
    }).filter(Boolean);
    return {phase: progress ? progress.getAttribute('data-state') || '' : '', heads, actions, warnings, notices, cut,
            text: document.body.innerText.slice(0, 4000)};
  });
}

function signatureOf(state) {
  return [state.phase, state.heads.join('|'), state.actions.map(action => action.id + ':' + action.label).join('|'), state.warnings.join('|'), (state.notices || []).join('|'), (state.cut || []).join('|')].join('#');
}

// Follows the page while a journey runs and keeps every state it passed through.
class Walk {
  constructor(rig, board) {
    this.rig = rig;
    this.board = board;
    this.states = [];
    this.timer = null;
  }
  start(everyMs = 250) {
    const look = async () => {
      try {
        const state = await stateNow(this.rig);
        const signature = signatureOf(state);
        this.words = state.text;   // a sentence can change without a new heading or button: the end is read from what stands there now
        if (this.last && this.last.signature === signature) this.last.countsDown = this.last.countsDown || says(['wait.left'], state.text);
        else {
          this.states.push({...state, signature, at: Date.now(), lines: this.board.console.length, sent: this.board.sentLines.length,
            written: this.board.written.length, saidAtWrite: this.board.saidAtWrite || 0});
        }
      } catch (ignored) { /* a navigation or a closed page: the next look sees it */ }
    };
    this.look = look;   // also asked for just before a press: a quick hand leaves a card between two looks
    this.timer = setInterval(look, everyMs);
    if (this.timer.unref) this.timer.unref();
    return look();
  }
  stop() { clearInterval(this.timer); }

  // Wait for the page to settle before judging it: until the journey's own end is reached and has stood for a moment, or
  // the page has shown the same thing for longer than its longest retry (the eight handshakes of `!sync` at 2 s).
  async settle(ended, {quietMs = WAITING_IS_FAIR, maxMs = 60000} = {}) {
    const from = Date.now(), until = from + maxMs;
    for (;;) {
      if (this.look) await this.look();   // the last press may be younger than the last look
      const last = this.last;
      if (last && Date.now() - last.at >= 1500 && ended && ended()) return 'it reached its end';
      if (last && Date.now() - Math.max(last.at, from) >= quietMs) return 'it stopped changing';
      if (Date.now() >= until) return 'it was still changing';
      await new Promise(resolve => setTimeout(resolve, 300).unref());
    }
  }
  get last() { return this.states[this.states.length - 1] || null; }
}

// Every warning the run showed that CLAIMS has no entry for: the check cannot go stale behind a new string.
function unjudgedWarnings(states) {
  const unknown = new Set();
  for (const state of states) {
    const labels = state.actions.map(action => (action.label || '').replace(/\s+/g, ' ').trim()).filter(Boolean);
    for (const warning of state.warnings) {
      const text = warning.replace(/\s+/g, ' ').trim();
      if (labels.some(label => label === text || (label.length > 8 && text.includes(label)))) continue;   // a button, not a claim
      if (!CLAIMS.some(claim => says(claim.keys, warning))) unknown.add(text.slice(0, 120));
    }
  }
  return [...unknown];
}

// A state the console denies, or a success it never gave evidence of.
function contradictions(states, board) {
  const found = [];
  for (const state of states) {
    const lines = board.console.slice(0, state.lines), sent = board.sentLines.slice(0, state.sent);
    for (const claim of CLAIMS) {
      const hit = find(claim.keys, state.text);
      if (!hit || !claim.refutedBy({lines, since: lines.slice(state.saidAtWrite || 0), sent, said: state.text, index: hit.index, values: hit.values, board, state})) continue;
      // Quote the page's own words that made the claim, not the whole card: a reader has to see what was untrue.
      found.push(`the page said "${hit.words.replace(/\s+/g, ' ').slice(0, 110)}" while ${claim.because}`);
    }
  }
  return [...new Set(found)];
}

// A state with nothing a person can press, where the page then left them. A state the page itself moved on from is not
// a dead end however bare it looked: while an image is being written every control is down, and a person who waits a
// few seconds is carried on. So a bare state counts only where the journey ended, or where it stood long enough that
// waiting was no longer a reasonable thing to ask (WAITING_IS_FAIR).
const WAITING_IS_FAIR = 20000, COUNTED_WAIT_IS_FAIR = 60000;
// While the panel asks for its four taps the page has to wait for the person at the glass, so only then is waiting fair for longer.
const glassIsAsking = (state, board) => {
  const asked = board ? board.console.slice(0, state.lines).filter(line => /"t":"confirm"/.test(line)).pop() : null;
  return !!asked && !KEPT.test(asked) && !REVERTED.test(asked);
};
const countsDown = state => state.countsDown || says(['wait.left'], state.text);   // the page counts the wait down for the person
function deadEnds(states, board) {
  const found = [];
  states.forEach((state, index) => {
    if (state.actions.some(action => !notOnward(action))) return;
    if (says(DONE_HERE, state.text)) return;
    if (!state.phase && !state.heads.length && !state.warnings.length && !state.actions.length) return;   // the page before its first paint: nothing is drawn yet
    const next = states[index + 1];
    if (next && next.at - state.at < WAITING_IS_FAIR) return;   // the page moved on by itself
    if (next && glassIsAsking(state, board)) return;
    if (next && countsDown(state) && next.at - state.at < COUNTED_WAIT_IS_FAIR) return;
    found.push(`${state.heads.join(' / ') || state.phase || 'a state with no heading'}: nothing to press`
      + (next ? ` for ${Math.round((next.at - state.at) / 1000)} s` : ''));
  });
  return found;
}

// Stop, Copy details and Get help are the shell's, and "I do not see anything" answers a question nobody asked again: none is a way on: a state whose only action is Stop is a dead end for the person,
// however much pressing it changes the page.
const NOT_ONWARD = /^(stop|progStop|sendStop|waitStop|progSt|flashLogCopy|copyAddress|cardBack|fpNothing|ssHelpStart)$/i;
const notOnward = action => NOT_ONWARD.test(action.id) || /^(stop|abbrechen|copy details|details kopieren)$/i.test(action.label);

// Presses the way on the last screen offers first, its main button where it has one, and says whether that leads anywhere:
// another screen, or a line to the board.
async function wayOnHelps(rig, board, last, ms = 12000) {
  const onward = last.actions.filter(one => one.id && !notOnward(one)), action = onward.find(one => one.primary) || onward[0];
  if (!action) return {helps: false, by: null};
  const before = signatureOf(last), linesBefore = board.console.length, sentBefore = board.sentLines.length, writtenBefore = board.written.length;
  await rig.click('#' + action.id);
  for (const end = Date.now() + ms; Date.now() < end;) {
    if (signatureOf(await stateNow(rig)) !== before || board.console.length > linesBefore || board.sentLines.length > sentBefore || board.written.length > writtenBefore) return {helps: true, by: action.label};
    await new Promise(resolve => setTimeout(resolve, 250));
  }
  return {helps: false, by: action.label};
}

// The whole property, for one finished journey.
// The state line and the counts a contradiction is judged against: without them a reader cannot tell whether the board
// had answered by the time the page made its claim.
function dumpWalk(states, evidence, board) {
  const out = [];
  for (const [index, state] of states.entries()) {
    out.push(`    state ${index}: +${Math.round((state.at - states[0].at) / 1000)} s phase=${state.phase} said=${state.lines} wrote=${state.sent} heads=${JSON.stringify(state.heads)} actions=${JSON.stringify(state.actions.map(one => one.id + ':' + one.label))} warnings=${JSON.stringify(state.warnings)}`);
  }
  out.push('    details: ' + JSON.stringify(evidence.details.slice(0, 1200)));
  out.push('    the page wrote: ' + JSON.stringify((board.sentLines || []).slice(-12)));
  out.push('    the board said: ' + JSON.stringify((board.console || []).slice(-12)));
  out.push('    boots: ' + board.boots + ', app: ' + (board.appRun || '(none)') + ', written parts: ' + (board.written || []).length);
  if (states.length) out.push('    the last screen: ' + JSON.stringify(states[states.length - 1].text));
  return out.join('\n');
}

async function endingProblems(rig, board, last, reached) {
  if (reached || !last) return [];
  if (!last.actions.length) return ['the journey ended with nothing to press'];
  let tried;
  try { tried = await wayOnHelps(rig, board, last); } catch (error) { return [`the way on at the end is no way on: ${error.message}`]; }
  return tried.helps ? [] : [`the journey ended at "${last.heads.join(' / ') || last.phase}" and ${tried.by ? `pressing "${tried.by}" led nowhere` : 'nothing it offers is a way on'}`];
}

// @req WEB-111. Every button text a state showed cut or broken, each once.
function unreadable(states) {
  return [...new Set(states.flatMap(state => state.cut || []))].map(label => 'a button text nobody can read whole: ' + label);
}

// Whether the journey stands at the end it names: the last screen says one of `ends.page`, the board said `ends.board`.
function endReached(ends, walk, board) {
  const last = walk.last;
  return !!last && says(ends.page, walk.words || last.text) && (!ends.board || board.console.some(line => ends.board.test(line)));
}

function endFaults(ends, walk, board) {
  const last = walk.last, found = [];
  if (!last || !says(ends.page, walk.words || last.text)) found.push(`the journey did not reach its end: the last screen never said ${quoted(ends.page)}`);
  if (ends.board && !board.console.some(line => ends.board.test(line))) found.push(`the journey did not reach its end: the board never said ${ends.board}`);
  return found;
}

// Every setting the page sent, against the board that was picked: its id, its pins and its own address. `line` is that
// board's own line; the touch flips are the only keys that may differ, and only as the probe's taps corrected them.
const ADDED_BY_THE_PAGE = ['len', 'mac', 'ssid', 'pass'], TOUCH_FLIPS = ['tswap_xy', 'tmirror_x', 'tmirror_y'];
const wordsOf = line => Object.fromEntries(line.split(' ').filter(word => word.includes('=')).map(word => [word.slice(0, word.indexOf('=')), word.slice(word.indexOf('=') + 1)]));
const A_LINE_OF_ITS_OWN = /^setup (restore$|ssid=\S+( pass=\S+)?( mac=\S+)?$)/;   // the way back, and a network
const rightValue = (key, wanted, corrected) => (TOUCH_FLIPS.includes(key) ? String(corrected[key] || 0) : wanted[key]);
function foreignWords(words, wanted, corrected) {
  const wrong = Object.keys(words).filter(key => !ADDED_BY_THE_PAGE.includes(key) && words[key] !== rightValue(key, wanted, corrected));
  return wrong.map(key => [key + '=' + words[key], rightValue(key, wanted, corrected)].filter(one => one !== undefined).join(', not '));
}
function missingWords(words, wanted, corrected) {
  return [...Object.keys(wanted).filter(key => !(key in words)).map(key => `${key} is missing`),
          ...TOUCH_FLIPS.filter(key => corrected[key] && !(key in words)).map(key => `the taps called for ${key}=1 and it is missing`)];
}
const anotherAddress = (board, words) => !!(board.options && board.options.mac && words.mac) && words.mac.toLowerCase() !== board.options.mac.toLowerCase();
function foreignSettings(board, line) {
  const wanted = wordsOf(line), touched = board.console.map(text => /"t":"touch".*"corrected":(\{[^}]*\})/.exec(text)).filter(Boolean).pop();
  const corrected = touched ? JSON.parse(touched[1]) : {}, found = [];
  for (const sent of board.sentLines) {
    const setup = /^setup /.test(sent) && !A_LINE_OF_ITS_OWN.test(sent);
    const words = wordsOf(sent);
    if (/^setup /.test(sent) && !setup && anotherAddress(board, words)) found.push(`the page sent a network to another board's address: mac=${words.mac}`);
    if (!setup && !/^lamp map (?!clear)/.test(sent)) continue;
    const wrong = foreignWords(words, wanted, corrected).filter(what => !(board.turned || []).includes(what.split('=')[0]));
    if (setup) wrong.push(...missingWords(words, wanted, corrected), ...(anotherAddress(board, words) ? [`mac=${words.mac}`] : []));
    found.push(...wrong.map(what => `the page sent ${setup ? 'settings' : 'test pins'} that are not the picked board's: ${what}`));
  }
  return [...new Set(found)];
}

// A check on the glass that went back names every corner nobody reached, and says taps went wrong only where some did.
const CORNERS = ['top-left', 'top-right', 'bottom-right', 'bottom-left'];
function revertFaults(board) {
  const found = [];
  let reached = [], missed = 0;
  for (const text of board.console.filter(line => /"t":"confirm"/.test(line))) {
    const line = JSON.parse(text);
    if (line.state === 'asking') [reached, missed] = [[], 0];
    if (line.state === 'reached') reached.push(line.corner);
    if (line.state === 'missed') missed++;
    if (line.state !== 'reverted' || line.input !== 'touch' || line.reason === 'restarted') continue;
    const open = CORNERS.filter(corner => !reached.includes(corner));
    if (String([...(line.unreached || [])].sort()) !== String([...open].sort())) found.push(`the panel named ${line.unreached || 'no corner'} as not reached, and it was ${open.join(',') || 'none'}`);
    if (line.reason === 'misses' && !missed) found.push('the panel said that taps missed, and nobody tapped beside a mark');
  }
  return found;
}

async function judge(rig, board, walk, {ends, line = null}) {
  if (!ends) throw new Error('a run is judged by the end it names, and this one names none');
  const problems = [];
  const states = walk.states;
  if (!states.length) problems.push('the page showed no state at all');
  problems.push(...endFaults(ends, walk, board), ...deadEnds(states, board), ...contradictions(states, board));
  if (line) problems.push(...foreignSettings(board, line));
  problems.push(...revertFaults(board));
  for (const warning of unjudgedWarnings(states)) {
    problems.push(`unjudged: the page warned "${warning}" and claims.js has no entry saying what would refute it`);
  }
  if (states.some(state => says(['status.writing'], state.heads.join('\n')) && !says(['busy.writing.note'], state.text) && !board.unplugs)) problems.push('while it wrote, the page did not say to leave the cable in');
  problems.push(...unreadable(states), ...(rig.errors || []).map(error => 'the page threw in the browser: ' + error.slice(0, 200)));
  const evidence = await evidenceOf(rig);
  const dump = process.env.JOURNEYS_DUMP ? dumpWalk(states, evidence, board) : '';
  const last = walk.last;
  const done = !!last && says(DONE_HERE, last.text);
  problems.push(...recordFaults(evidence, board));
  problems.push(...await endingProblems(rig, board, last, done));
  return {done, dump, problems: [...new Set(problems)], states: states.length, last: last ? (last.heads.join(' / ') || last.phase) : '(none)'};
}

module.exports = {Walk, judge, stateNow, notOnward, signatureOf, contradictions, deadEnds, unjudgedWarnings, unreadable, endReached, endFaults, foreignSettings, revertFaults};
