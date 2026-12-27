// @req WEB-2
// @req WEB-3
//
// Run the generated bring-up page against a board that is not there.
//
// The page is the one part of this project with no hardware in it and, until
// this file, no test either: every claim it makes about handing over a port,
// catching a boot log or carrying a configuration was checked by flashing a
// board and watching. That is a slow way to find out that a page sends a word
// a question will eat.
//
// Two things are simulated, and the second one is the point.
//
//   - Enough of a browser to run the page's own script unmodified. Not a
//     browser: a registry of elements keyed by the ids the page actually
//     declares, plus a virtual clock, so a sixteen-second timeout is tested
//     in a millisecond. The page's JavaScript is taken from the generated
//     index.html rather than from a copy, so there is no second version of it
//     to drift.
//
//   - A probe on the other end of a serial port that behaves like the
//     firmware, INCLUDING the ways it is inconvenient. It can start talking
//     without being asked. It can already be stopped on a question by the
//     time anybody attaches. It can be an older build that has never heard of
//     the handshake. A simulator that is silent until spoken to encodes the
//     assumption that turned out to be false, and would have passed the bug
//     that this file exists because of.
//
// Nothing here is installed: no jsdom, no npm, no node_modules. The C tests
// in probe/test are dependency-free for the same reason and it is worth
// keeping.

'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const {execFileSync} = require('child_process');
const {unsealSetup} = require('./panelsim');
const {recording, entry} = require('./replytrack');

// REPLY_LOG=file: the page reads a recording copy of each service reply and one JSON line per reply is appended at exit (tools/replytrack.js).
const replyLog = process.env.REPLY_LOG, replyRows = [];
if (replyLog) process.on('exit', () => fs.appendFileSync(replyLog, replyRows.map(row => JSON.stringify(row()) + '\n').join('')));
function watched(method, url, reply) {
  if (!replyLog) return reply.body;
  const reads = new Set(), where = new URL(url);
  replyRows.push(() => entry(method, where.pathname + where.search, reply.status, reply.body, reads));
  return reply.body && typeof reply.body === 'object' ? recording(reply.body, reads) : reply.body;
}

const ROOT = path.resolve(__dirname, '..');
// @req WEB-108 - every card a published page reaches in any scenario, by what it shows; tools/test_page_budget.js judges them.
const {parse: parseMarkup, cardSeen, pageTexts, decode} = require('./cardview');
const {pressSend} = require('./pageanswer');
const cardsShown = new Map();
const textsShown = {en: new Set(), de: new Set()};   // every text of every published page, by language (tools/test_page_language.js)
// CARD_LOG=file: one JSON line per distinct state of the page's elements after each clock step, for tools/page_census.js to replay in a browser.
const cardLog = process.env.CARD_LOG, cardLanguage = process.env.CARD_LANGUAGE, cardsSeen = new Set(), UNLOGGED = new Set(['boardList', 'pickUnsupported', 'flashLog']);
const attributesOf = element => JSON.stringify([element.hidden, !!element.disabled, element.dataset, [...element.classList._s], element.style]);
const onPage = element => !element.parent || (element.parent.children.includes(element) && onPage(element.parent));
function logCards(document, byId, initial, language) {
  const state = [];
  for (const [id, element] of byId) {
    if ((UNLOGGED.has(id) && !(id === 'boardList' && document.getElementById('cards').dataset.card === 'select')) || !onPage(element)) continue;
    const attributes = attributesOf(element), content = element._html ? {html: element._html} : element._text ? {text: element._text} : {};
    if (!Object.keys(content).length && attributes === initial.get(id)) continue;
    state.push([id, Object.assign(content, {hidden: element.hidden, disabled: !!element.disabled, dataset: element.dataset, classes: [...element.classList._s], style: element.style})]);
  }
  const line = JSON.stringify({language, card: document.getElementById('cards').dataset.card, state});
  const signature = line.replace(new RegExp('\\d+', 'g'), '#');   // a percent or a byte count is not a new card
  if (cardsSeen.has(signature)) return;
  cardsSeen.add(signature);
  fs.appendFileSync(cardLog, line + '\n');
}
// As RegExp objects, not literals: lizard (tools/complexcheck.py) reads a regex literal as division and misparses.
const RE = {id: new RegExp('id="([\\w:-]+)"', 'g'), data: new RegExp('data-(send|copy|forget|pick|help|photo)="([^"]*)"', 'g'),  // namecheck: ok an existing name; this line only adds two data attributes
            tag: new RegExp('[.\\[ ]'), dataSel: new RegExp('^\\[data-(\\w+)\\]$'), tags: new RegExp('<[^>]*>', 'g'),
            space: new RegExp('\\s+', 'g'), hash: new RegExp('^#'), cr: new RegExp('\\r$'), quote: new RegExp('&quot;', 'g'), apostrophe: new RegExp('&#39;', 'g')};

// ---------------------------------------------------------------- the clock
//
// Virtual, because the page is mostly timeouts: a handshake retried every two
// seconds, a twenty-second wait for the installer to let go of the port, a
// fifteen-second wait for a configuration to be stored. Real timers would
// make this suite take a minute and make it flaky at the edges.
function makeClock() {
  const EPOCH = Date.parse('2026-01-01T00:00:00Z');
  let now = 0, seq = 0;
  const timers = new Map();
  const flush = async (turns = 6) => {
    for (let i = 0; i < turns; i++) await new Promise(r => setImmediate(r));
  };
  const api = {
    get now() { return now; },
    setTimeout(fn, ms) { const id = ++seq; timers.set(id, {at: now + (ms || 0), fn, every: null}); return id; },
    setInterval(fn, ms) { const id = ++seq; timers.set(id, {at: now + ms, fn, every: ms}); return id; },
    clear(id) { timers.delete(id); },
    async advance(ms) {
      const target = now + ms;
      await flush();   // what is already under way (a line in a stream) may arm the next timer
      for (;;) {
        let pick = null;
        for (const [id, t] of timers) {
          if (t.at <= target && (!pick || t.at < pick[1].at)) pick = [id, t];
        }
        if (!pick) break;
        now = pick[1].at;
        if (pick[1].every !== null) pick[1].at = now + pick[1].every;
        else timers.delete(pick[0]);
        try { pick[1].fn(); } catch (e) { api.errors.push(e); }
        await flush();
      }
      now = target;
      await flush();
    },
    flush,
    errors: [],
    EPOCH,
  };
  return api;
}

// ------------------------------------------------------------------ the DOM
//
// @req WEB-111. An element exists because the page's own markup declares it or the page made it, and goes when the page
// replaces or removes it. The page gets null for one that is not there, as in a browser; a test gets an error, since a
// check of an invented element cannot fail.
// The markup's own data-* attributes, `hidden` and `disabled`, as a browser reads them when it parses the tag; `readTag` takes the tag an id sits in.
function readAttrs(el, attrs) {
  for (const data of attrs.matchAll(new RegExp('\\sdata-([\\w-]+)="([^"]*)"', 'g'))) el.dataset[data[1].replace(new RegExp('-(\\w)', 'g'), (whole, letter) => letter.toUpperCase())] = decode(data[2]);
  if (new RegExp('\\shidden(?=\\s|$|=)').test(attrs)) el.hidden = true;
  if (new RegExp('\\sdisabled(?=\\s|$|=)').test(attrs)) el.disabled = true;
}
function readTag(el, html, at) {
  const tag = new RegExp('<(\\w+)((?:\\s+[\\w:-]+(?:="[^"]*")?)*)\\s*>').exec(html.slice(Math.max(0, html.lastIndexOf('<', at)), at + 400));
  if (tag) { el.tagName = tag[1].toUpperCase(); readAttrs(el, tag[2]); }
}

// Whether `markup` holds an element the last step of a selector names: a tag, a class or a [data-x].
function markupHolds(markup, selector) {
  const step = selector.trim().split(RE.space).pop(), tag = (new RegExp('^\\w+').exec(step) || [''])[0], classes = [...step.matchAll(new RegExp('\\.([\\w-]+)', 'g'))].map(found => found[1]);
  const attributes = [...step.matchAll(new RegExp('\\[([\\w-]+)(?:=[^\\]]*)?\\]', 'g'))].map(found => found[1]);
  return [...String(markup).matchAll(new RegExp('<(\\w+)([^>]*)>', 'g'))].some(([, name, rest]) => (!tag || name === tag) &&
    classes.every(wanted => ((new RegExp('class="([^"]*)"').exec(rest) || [])[1] || '').split(' ').includes(wanted)) && attributes.every(wanted => new RegExp('\\s' + wanted + '(?=[\\s=]|$)').test(rest)));
}
// The markup between an element's own tags, read off the page as served.
function markupInside(html, id) {
  const open = new RegExp('<(\\w+)[^>]*\\sid="' + id + '"[^>]*>').exec(html);
  if (!open) return '';
  const tags = new RegExp('<(/?)' + open[1] + '\\b[^>]*>', 'g');
  tags.lastIndex = open.index + open[0].length;
  for (let depth = 1, tag; (tag = tags.exec(html));) { depth += tag[1] ? -1 : 1; if (!depth) return html.slice(open.index + open[0].length, tag.index); }
  return '';
}

// A canvas, as far as the support request's pictures draw on one (R66): what it encodes is a JPEG blob of its size.
class Canvas {
  getContext() { return {fillRect() {}, drawImage() {}}; }
  toBlob(done, type) { done(new globalThis.Blob([Buffer.from('jpeg ' + this.width + 'x' + this.height)], {type})); }
}
function makeDom(clock) {
  const byId = new Map();
  const forget = element => { for (const child of element.children) forget(child); if (element.id && byId.get(element.id) === element) byId.delete(element.id); };
  class El extends Canvas {
    constructor(tag, doc) {
      super();
      this.tagName = (tag || 'div').toUpperCase();
      this.doc = doc;
      this.children = [];
      this.attrs = {};
      this.dataset = {};
      this.style = {};
      this._text = '';
      this._html = '';
      this.hidden = false;
      this.listeners = {};
      this._sel = new Map();
      this.served = '';            // the markup the page came with, until the page writes its own
      this.className = '';
      this.classList = {
        _s: new Set(),
        add: (...c) => c.forEach(x => this.classList._s.add(x)),
        remove: (...c) => c.forEach(x => this.classList._s.delete(x)),
        contains: c => this.classList._s.has(c),
        toggle: (c, on) => { if (on) this.classList._s.add(c); else this.classList._s.delete(c); },
      };
    }
    get textContent() { return this._text || strip(this._html); }
    set textContent(v) { this.dropChildren(); this._text = String(v); this._html = ''; }
    get innerHTML() { return this._html; }
    set innerHTML(v) {
      this._html = String(v);
      this._text = '';
      // An element the page filled in place shows in its parent's markup, as it does in a browser.
      if (this.parent && this.id) this.parent._html = this.parent._html.replace(new RegExp('(<(\\w+)[^>]*\\bid="' + this.id + '"[^>]*>)[^]*?(</\\2>)'), (whole, open, tag, close) => open + this._html + close);
      // A browser drops focus when the focused element leaves the page.
      if (this.children.includes(this.doc.activeElement)) this.doc.activeElement = null;
      this.dropChildren();
      // Whatever the page just wrote, the ids in it are now reachable - which
      // is how it wires up the buttons it renders into a notice.
      for (const m of this._html.matchAll(RE.id)) {
        const el = new El('div', this.doc);
        el.id = m[1];
        readTag(el, this._html, m.index);
        el.parent = this;
        byId.set(m[1], el);
        this.children.push(el);
      }
      for (const m of this._html.matchAll(RE.data)) {
        const el = new El('button', this.doc);
        el.dataset[m[1]] = decode(m[2]);
        el.parent = this;
        this.children.push(el);
      }
    }
    dropChildren() { for (const [, id] of this.served.matchAll(RE.id)) if (byId.has(id) && !byId.get(id).parent) byId.delete(id); for (const child of this.children) { forget(child); child.parent = null; } this.children = []; this._sel.clear(); this.served = ''; }
    contains(node) { return node === this || this.children.some(child => child.contains(node)); }
    append(...kids) { for (const child of kids) { child.parent = this; this.children.push(child); if (child.id) byId.set(child.id, child); } }
    replaceChildren(...kids) { this.dropChildren(); this._html = ''; this.append(...kids); }
    remove() { forget(this); if (this.parent) this.parent.children = this.parent.children.filter(child => child !== this); this.parent = null; }
    focus() { this.doc.activeElement = this; }
    select() {}
    click() { if (!this.disabled && this.onclick) this.onclick(); }   // as a browser does: a disabled button takes no press
    scrollIntoView() {}
    setAttribute(k, v) { this.attrs[k] = v; }
    getAttribute(k) { return this.attrs[k]; }
    addEventListener(ev, fn) { (this.listeners[ev] = this.listeners[ev] || []).push(fn); }
    fire(ev, obj) {
      const e = Object.assign({preventDefault() {}, stopPropagation() {}}, obj || {});
      for (const fn of this.listeners[ev] || []) fn(e);
      if (ev === 'click' && this.onclick) this.onclick(e);
      if (ev === 'keydown' && this.onkeydown) this.onkeydown(e);
      return e;
    }
    querySelector(sel) {
      for (const c of this.children) {
        if (sel.startsWith('#') && c.id === sel.slice(1)) return c;
      }
      if (sel.startsWith('#')) return byId.get(sel.slice(1)) || null;
      if (!this._sel.has(sel)) {
        if (!markupHolds(this._html || this.served, sel)) return null;
        const el = new El(sel.split(RE.tag)[0] || 'div', this.doc);
        el.parent = this;
        this._sel.set(sel, el);
      }
      return this._sel.get(sel);
    }
    querySelectorAll(sel) {
      const m = sel.match(RE.dataSel);
      if (m) return this.children.filter(c => c.dataset[m[1]] !== undefined);
      return this.children.filter(c => c.tagName === sel.toUpperCase());
    }
    get value() { return this._value === undefined ? '' : this._value; }
    set value(v) { this._value = v; }
  }

  const document = makeDocument(El, byId);
  document.body = new El('body', document);
  return {document, El, byId, strip};
}

const strip = html => decode(String(html).replace(RE.tags, ' ')).replace(RE.space, ' ').trim();   // textContent, entities read as a browser reads them

// The document: elements by id, and the rail the page reads by selector.
function makeDocument(El, byId) {
  const rail = [1, 2, 3, 4].map(() => new El('div', null));
  const document = {
    title: 'LumiLang',
    visibilityState: 'visible',   // @req WEB-110 - the tab, as a browser reports it; the page object's `tab(state)` moves it
    createElement(tag) { return new El(tag, document); },
    listeners: {},
    addEventListener(event, listener) { (document.listeners[event] = document.listeners[event] || []).push(listener); },
    fire(event) { for (const listener of document.listeners[event] || []) listener(); },
    getElementById(id) {
      return byId.get(id) || null;
    },
    querySelector(sel) {
      if (sel === '.lumilang-bar') return document._siteLink || null;   // not the page's: the site adds it (`siteLink`)
      return sel.startsWith('#') ? document.getElementById(sel.slice(1)) : null;
    },
    querySelectorAll(sel) {
      if (sel === '#rail div') {
        return rail;
      }
      return [];
    },
  };
  return document;
}

// ------------------------------------------------------------- a serial port
//
// Real web streams, because the page builds a real pipeline on top of them -
// TextDecoderStream, a reader, a writer - and a hand-rolled stand-in would be
// testing the stand-in.
class FakePort {
  constructor(sim, opts = {}) {
    this.sim = sim;
    this.held = !!opts.held;     // the installer still has it
    // A board with the usual two-transistor auto-reset circuit on its bridge,
    // which is what DTR and RTS are for. `autoReset: false` is the other kind
    // - a panel whose bridge never had the transistors, or whose chip is on
    // its own USB - where the signals are accepted, recorded, and reach
    // nothing. That board is not exotic: it is the one the operator has to
    // put into download mode by holding BOOT, and the one this page had no
    // way of telling apart from a board that was merely slow.
    this.autoReset = opts.autoReset !== false;
    // Some platforms refuse setSignals outright, which the page used to
    // swallow whole on every reset it sent on the operator's behalf.
    this.refuseSignals = opts.refuseSignals || null;
    this.open_ = false;
    this.signals = [];
    this.dtr = false;
    this.rts = false;
    this.enLow = false;
    // What a port says about itself, which is how the page tells one adapter
    // from another while the board on the end of it is silent.
    this.info = opts.info === null ? {}
              : (opts.info || {usbVendorId: 0x1a86, usbProductId: 0x7523});
    this.resets = 0;             // EN releases that actually restarted it
    this.downloadBoots = 0;      // ... with IO0 held low: into the ROM loader
    this.resetsAtHandover = 0;
    // The cable is out, or the chip re-enumerated. A port in this state does
    // not open and its stream in flight has already failed - which is the
    // shape the page sees, in that order, before any event reaches it.
    this.gone = false;
    this.stallWrites = 0;        // the next writes the port takes never finish, as on a stalled USB buffer
  }
  async open() {
    if (this.gone) throw new Error('The device has been lost.');
    if (this.held) throw new Error('port is held by the installer');
    if (this.open_) throw new Error('already open');
    this.open_ = true;
    this.readable = new ReadableStream({
      start: c => { this.ctl = c; this.sim.attach(line => {
        if (this.open_) c.enqueue(new TextEncoder().encode(line + '\r\n'));
      }); },
      cancel: () => { this.sim.detach(); },
    });
    let buf = '';
    const decoder = new TextDecoder();
    this.writable = new WritableStream({
      write: chunk => {
        if (this.stallWrites > 0) { this.stallWrites--; return new Promise(() => {}); }
        if (this.sim.chunks) this.sim.chunks.push(chunk.length);
        if (this.sim.lose && --this.sim.lose === 0) return;   // the nth piece from `lose` set is dropped, as a full ring drops it
        buf += decoder.decode(chunk, {stream: true});
        let i;
        while ((i = buf.indexOf('\n')) >= 0) {
          this.sim.line(buf.slice(0, i).replace(RE.cr, ''));
          buf = buf.slice(i + 1);
        }
      },
    });
  }
  async close() { this.open_ = false; this.sim.detach(); }
  // The cable coming out, from the page's side of it. The read in flight
  // fails rather than ending tidily: a stream that merely completes is a
  // reader that was cancelled, which is what an orderly release looks like,
  // and the page has to tell those two apart.
  unplug() {
    this.gone = true;
    this.open_ = false;
    try { if (this.ctl) this.ctl.error(new Error('The device has been lost.')); } catch (e) {}
    this.sim.detach();
  }
  getInfo() { return this.info; }
  // The circuit as it is actually drawn, rather than "RTS falling means
  // reset". EN is pulled low when RTS is asserted and DTR is not, IO0 when
  // DTR is asserted and RTS is not, and both asserted together cancel - which
  // is why opening a serial port, which raises both on Linux, does not reset
  // an ESP board, and why a page that deasserts both after open does not
  // either. The chip starts when EN is released, into the ROM loader if IO0
  // is low at that moment.
  async setSignals(s) {
    this.signals.push(s);
    if (this.refuseSignals) throw new Error(this.refuseSignals);
    if (s.dataTerminalReady !== undefined) this.dtr = !!s.dataTerminalReady;
    if (s.requestToSend !== undefined) this.rts = !!s.requestToSend;
    const enLow = this.rts && !this.dtr;
    const released = this.enLow && !enLow;
    this.enLow = enLow;
    if (!released || !this.autoReset) return;
    this.resets++;
    if (this.dtr && !this.rts) { this.downloadBoots++; return; }
    this.sim.reset();
  }
}

// ------------------------------------- a navigator.serial that can lose a port
//
// getPorts() answers a list that changes, because that is the whole of what a
// board going away and coming back looks like from a page: it leaves the list
// and comes back to it as a DIFFERENT object with the same getInfo(). A page
// that kept a reference and compared by identity finds nothing that matches.
//
// The three ways it goes are not one event. The cable coming out revokes the
// port and raises `disconnect`; a board resetting on its own USB peripheral
// drops the stream and re-enumerates with nothing revoked and no event at
// all; a board entering download mode does the first while the chip is still
// physically there. What they share is the read in flight failing - so a page
// that listens only for the event handles one case of three, and `dropStream`
// is the one that catches that.
function makeSerial(clock, sim, port, opts) {
  const ports = opts.granted ? [port] : [];   // the ports this page has been granted: none until the chooser grants one, as in a browser
  const listeners = {};
  const fireSerial = (ev, p) => {
    const e = {type: ev, port: p, target: p};
    for (const fn of listeners[ev] || []) fn(e);
  };
  const forget = t => { const i = ports.indexOf(t); if (i >= 0) ports.splice(i, 1); };

  // A browser without Web Serial is not a browser with a broken one: the
  // property is simply absent, which is what Firefox and Safari look like.
  // `opts.clipboard`: 'refuse' rejects the write, 'none' has no clipboard (an insecure page).
  const clipboard = opts.clipboard === 'none' ? undefined : {writeText: async text => {
    if (opts.clipboard === 'refuse') throw new Error('NotAllowedError');
    (opts.copied = opts.copied || []).push(text);
  }};
  // `chooser.refuse`: the name of the error the port chooser throws (NotFoundError: dismissed or empty; SecurityError: blocked).
  const chooser = {refuse: null, calls: 0};
  const permissions = opts.permission ? {query: async () => ({state: opts.permission})} : undefined;
  // `userAgent`: a phone's (lumilang-web src/lib/phone.js names the same); absent, the page sees a desktop Chrome.
  const navigator = opts.noSerial ? {language: opts.lang, clipboard, userAgent: opts.userAgent} : {
    language: opts.lang,
    userAgent: opts.userAgent,
    clipboard,
    permissions,
    wakeLock: opts.wakeLock,   // @req WEB-113 - absent where a browser has none
    locks: opts.locks,   // @req WEB-119 - absent where a browser has none
    serial: {
      getPorts: async () => (opts.noPorts ? [] : ports.slice()),
      requestPort: async () => {
        chooser.calls++;
        if (chooser.during) chooser.during();
        if (chooser.refuse) throw Object.assign(new Error('No port selected by the user.'), {name: chooser.refuse});
        const chosen = chooser.pick || port;
        if (!ports.includes(chosen)) ports.push(chosen);
        return chosen;
      },
      addEventListener: (ev, fn) => {
        (listeners[ev] = listeners[ev] || []).push(fn);
      },
      removeEventListener: (ev, fn) => {
        listeners[ev] = (listeners[ev] || []).filter(f => f !== fn);
      },
    },
  };

  const link = {
    // The cable comes out: the stream fails, the port stops opening, the
    // browser drops it from getPorts() and only then raises `disconnect`.
    async unplug(p) {
      const t = p || port;
      t.unplug();
      forget(t);
      await clock.advance(1);
      fireSerial('disconnect', t);
      await clock.advance(1);
    },
    // The same, with no event at all.
    async dropStream(p) {
      const t = p || port;
      t.unplug();
      forget(t);
      await clock.advance(1);
    },
    // The board comes back. `same: true` is the same port object returning,
    // which is what a board with a separate USB bridge does - the bridge
    // never went away. The default is the harder and more common case.
    async replug(o = {}) {
      const p2 = o.same
        ? Object.assign(port, {gone: false})
        : new FakePort(sim, {info: o.info || port.info, autoReset: port.autoReset});
      if (!ports.includes(p2)) ports.push(p2);
      await clock.advance(1);
      fireSerial('connect', p2);
      await clock.advance(1);
      return p2;
    },
  };
  return {navigator, ports, fireSerial, link, chooser};
}

// ------------------------------------------------------------------ the probe
//
// The firmware's console, in the shapes it actually takes.
//
//   mode 'boot-report'  what this change makes it: it prints stages 1-3 at
//                       boot, says where it is, and waits to be asked for the
//                       rest.
//   mode 'auto-run'     what it did before, and what a board flashed from an
//                       older image still does: it walks straight into the
//                       guided run at boot and is stopped on a question long
//                       before anybody has the port. It understands !sync.
//   mode 'legacy'       the same, with no handshake at all - every line that
//                       is not one of the options is an error.
//   mode 'silent'       nothing on the wire. A board that never came up.
//   mode 'loop'         a firmware in a crash loop: `loop.lines` printed every `loop.every` ms, `loop.times` times from 200 ms, and no answer to anything (WEB-102).
//   mode 'panel'        the panel application's door, which a test switches to once it has flashed one.
//
// `answers` is what the operator would press; anything not listed is answered
// with the first option.
class ProbeSim {
  constructor(clock, opts = {}) {
    this.clock = clock;
    this.mode = opts.mode || 'boot-report';
    this.mac = opts.mac || SIMULATED_MAC;
    this.chip = opts.chip || 'ESP32-S3';
    this.answers = opts.answers || {};
    this.outcome = opts.outcome || 'identified';   // or 'abandoned'
    this.fp = opts.fp || null;                      // answers `fingerprint` when set (WEB-25)
    this.oldPanel = !!opts.oldPanel;
    this.runsAtBoot = !!opts.runsAtBoot;            // the probe starts its run at once after a reset: its state says running
    this.helloSilent = !!opts.helloSilent;          // swallows `hello` without a word
    this.hello = opts.hello || null;                // answers `hello` with this when set; a firmware from before the gate does not (WEB-28)
    this.rom = opts.rom || null;
    this.loop = opts.loop || null;
    this.steps = opts.steps || null;                // answers the service's step verbs (WEB-34): (line, sim) => true when taken
    this.asked = 0;                                 // the `seq` of the last question, as the probe numbers them
    this.sink = null;
    this.sent = [];        // every line the page wrote
    this.written = [];       // every line as the page wrote it, len= and all
    this.chunks = [];        // the size of every piece the page wrote
    this.lose = 0;           // set to n: the nth piece written from now never arrives
    this.emitted = [];     // every line the probe wrote
    this.pending = null;
    this.phase = this.runsAtBoot ? 'running' : 'idle';
    this.lastBoard = null;
    this.booted = false;
    this.boot();
  }
  attach(sink) { this.sink = sink; }
  detach() { this.sink = null; }
  say(obj) {
    const line = JSON.stringify(obj);
    this.emitted.push(line);
    if (obj.t === 'board') this.lastBoard = line;
    if (this.sink) this.sink(line);
  }
  raw(line) { this.emitted.push(line); if (this.sink) this.sink(line); }
  reset() { this.pending = null; this.phase = this.runsAtBoot ? 'running' : 'idle'; this.booted = false; this.boot(); }

  boot() {
    if (this.mode === 'loop') {
      const {lines, every, times} = this.loop;
      for (let round = 0; round < times; round++) for (const [index, line] of lines.entries()) this.clock.setTimeout(() => this.raw(line), 200 + round * every + index * 20);
      return;
    }
    if (this.mode === 'silent' || this.mode === 'panel') return;
    // A board reset twice in quick succession - which is what a flash
    // followed by the page's own pulse is - boots once, not twice.
    if (this.bootTimer) this.clock.clear(this.bootTimer);
    // The 1.5 s the firmware waits before it says anything, which is also the
    // window the flashing page is trying to get the port back inside.
    this.bootTimer = this.clock.setTimeout(() => {
      this.booted = true;
      // The ROM's own banner comes first on a real reset, before any firmware speaks.
      if (this.rom) this.raw(this.rom);
      this.report();
      if (this.mode === 'boot-report') {
        this.say({t: 'note', msg: 'send run for the rest'});
        this.state();
      } else {
        // The old behaviour: straight on into the part that asks, with
        // nobody listening.
        this.phase = 'running';
        this.stage4();
      }
    }, 1500);
  }

  report() {
    this.say({t: 'stage', n: 1, of: 7, name: 'silicon', doing: 'what the chip says'});
    this.say({t: 'board', chip: this.chip, rev: 2, cores: 2, flash_mb: 16.0,
              psram_kb: 8192, psram_mode: 'oct', mac: this.mac});
    this.say({t: 'stage', n: 2, of: 7, name: 'wiring', doing: 'what is idling'});
    this.say({t: 'stage', n: 3, of: 7, name: 'identity', doing: 'against every board on file'});
    // The identity stage's own end-of-list marker. It is a "done" and it is
    // not the end of anything - the page must not mistake it for one.
    this.say({t: 'done', matched: 1, of: 157, note: 'a shared wiring names a family'});
  }

  state() {
    if (this.lastBoard) { this.emitted.push(this.lastBoard); if (this.sink) this.sink(this.lastBoard); }
    this.say({t: 'state', phase: this.phase, asking: this.pending ? this.pending.id : null,
              run: 1, safe_mode: false, cmd: 'run',
              note: 'this line answers !sync, which is safe to send at any moment'});
    if (this.pending) {
      this.emitted.push(this.pending.line);
      if (this.sink) this.sink(this.pending.line);
    }
  }

  // `then`: what an answer leads to, instead of the guided run's next stage.
  ask(id, q, opts, then = null) {
    this.pending = {id, opts, then, line: JSON.stringify(
      {t: 'ask', id, seq: ++this.asked, q, ui: opts.length ? 'buttons' : 'text', opts: opts.map(value => ({v: value, l: value})), timeout_ms: 120000})};
    this.say({t: 'ask', id, msg: 'YOUR TURN - answer with the buttons below'});
    this.emitted.push(this.pending.line);
    if (this.sink) this.sink(this.pending.line);
  }

  line(written) {
    this.written.push(written);
    const unsealed = unsealSetup(written);
    if (unsealed.lost) { this.say(Object.assign({t: 'setup', stored: false, err: 'the line arrived cut short'}, unsealed.lost)); return; }
    this.heard(unsealed.line);
  }

  heard(text) {
    this.sent.push(text);
    if (['silent', 'loop'].includes(this.mode)) return;      /* nothing is listening */
    // The panel's door after a flash: HW-39's proof line is acknowledged, anything else it does not know is
    // panel_setup.c's error, which names no command; `oldPanel` is a build from before HW-39.
    if (this.mode === 'panel') {
      const known = text.startsWith('proof ') && !this.oldPanel;
      this.say(known ? {t: 'proof', shown: true} : {t: 'err', msg: 'unknown command', note: 'try help'});
      return;
    }
    if (text === '!sync') {
      if (this.mode === 'legacy') {
        if (this.pending) {
          this.say({t: 'err', msg: 'not one of the options', id: this.pending.id, got: text});
        } else {
          this.say({t: 'err', msg: 'unknown command', cmd: text});
        }
        return;
      }
      this.state();
      return;
    }
    if (this.pending) {
      const p = this.pending;
      text = this.untagged(text);
      if (p.opts.length && !p.opts.includes(text)) {
        this.say({t: 'err', msg: 'not one of the options', id: p.id, got: text});
        return;
      }
      this.pending = null;
      this.say({t: 'answer', id: p.id, value: text});
      if (p.then) p.then(text);
      else this.next(p.id, text);
      return;
    }
    if (text === 'run') { this.phase = 'running'; this.report(); this.stage4(); return; }
    if (this.verb(text)) return;
    if (text === '') return;
    this.say({t: 'err', msg: 'unknown command', cmd: text});
  }

  // An answer tagged with the open question's number, as the page sends one, without its tag.
  untagged(text) {
    const tag = new RegExp('^@(\\d+) ').exec(text);
    return tag && Number(tag[1]) === this.asked ? text.slice(tag[0].length) : text;
  }

  // The verbs a firmware may or may not know; true when one was answered. `hello` (WEB-28) is answered with `this.hello`,
  // swallowed when `helloSilent`, and an unknown command (the default) before the gate existed.
  verb(text) {
    const section = text.startsWith('fingerprint ') ? text.slice(12) : null;
    if (['silicon', 'pins', 'decay', 'race', 'i2c'].includes(section) && this.fp) { this.fingerprint(section); return true; }
    if (this.steps && this.steps(text, this)) return true;
    if (text !== 'hello' || !this.hello) return false;
    if (!this.helloSilent) this.clock.setTimeout(() => this.say(Object.assign({t: 'hello'}, this.hello)), 50);
    return true;
  }

  // @req WEB-25: the `fingerprint` command (probe/FINGERPRINT.md §7.1): one {"t":"fp"} line holding silicon and
  // every section collected so far. `fp` is {record, pins, decay, temp_dc, race, i2c}; a section left out is never answered,
  // and decay brings temp_dc and the race with it, as the probe's does.
  fingerprint(section) {
    const f = this.fp;
    if (section !== 'silicon' && f[section] === undefined) return;
    const along = section === 'decay' ? {temp_dc: f.temp_dc, race: f.race} : {};
    this.clock.setTimeout(() => {   // a record holds what was collected when it is printed, not what was asked since
      this.fpHave = Object.assign(this.fpHave || {}, section === 'silicon' ? {} : {[section]: f[section]},
                                  Object.fromEntries(Object.entries(along).filter(([, value]) => value !== undefined)));
      this.say(Object.assign({t: 'fp'}, f.record, this.fpHave));
    }, section === 'decay' ? 9000 : 200);
  }

  pick(id, opts) {
    const want = this.answers[id];
    return opts.includes(want) ? want : opts[0];
  }

  // The inventory the guided run takes before it drives anything. Spelled
  // {"t":"pin","gpio":n} - which is not the spelling the `observe` command
  // uses, and the difference is why this is here.
  inventory(pins) {
    for (const p of (pins || [0, 1, 2, 21])) {
      this.say({t: 'pin', gpio: p, state: p === 2 ? 'held_low' : 'free',
                mv: -1, up: 1, dn: 0, driven: false, bl_ok: true});
    }
  }

  stage4() {
    this.inventory();
    this.say({t: 'stage', n: 4, of: 7, name: 'panel', doing: 'the first step that drives pins'});
    this.ask('discover.saw',
             'A pattern of vertical colour stripes has just been sent to the screen.',
             ['bars', 'colours', 'flash', 'nothing', 'again', 'stop', 'dark', 'backlight']);
  }

  next(id, value) {
    if (id === 'discover.saw') {
      if (value === 'stop' || this.outcome === 'abandoned') {
        this.phase = 'done';
        this.say({t: 'done', ok: false,
                  note: 'the panel stage ended without a pin map that drew'});
        return;
      }
      if (value === 'dark' || value === 'backlight') {
        // Evidence about the lamp, not about the map: no verdict, ask again.
        this.say({t: 'note', msg: 'that is evidence about the lamp, not about this map'});
        this.stage4();
        return;
      }
      this.say({t: 'verdict', found: 'dlc35010r', controller: 'ILI9488', exact: true});
      this.say({t: 'stage', n: 6, of: 7, name: 'orientation', doing: 'which way up'});
      this.ask('panel.corner', 'Which corner is the white square actually in?',
               ['tl', 'tr', 'bl', 'br', 'none']);
      return;
    }
    if (id === 'panel.corner') {
      this.phase = 'done';
      this.say({t: 'done', ok: true, note: 'bring-up complete - the full configuration follows'});
      this.say({t: 'config', id: 'dlc35010r', controller: 'ILI9488', bus: 'i80',
                width: 480, height: 320});
      this.say({t: 'config', pins: {wr: 18, rd: 48, dc: 45, cs: -2, rst: 46,
                                    backlight: -1, data_width: 16,
                                    data: [47, 21, 14, 13, 12, 11, 10, 9, 3, 8, 16, 15, 7, 6, 5, 4]}});
      this.say({t: 'config', panel: {swap_xy: true, mirror_x: false, mirror_y: true,
                                     bgr: false, swap_bytes: false, bl_low: false, invert: false}});
      this.say({t: 'config', touch: {sda: 38, scl: 39}});
    }
  }
}

// ------------------------------------------------------------------ the page
//
// Generated, then run. Generating it here rather than reading a checked-in
// copy is what makes this a test of tools/mksite.py.

/* The smallest thing mksite.py will accept as an application image: the 0xE9
 * image magic, one segment header, and an esp_app_desc_t at 0x20 carrying a
 * version. Layout is mksite.py's APP_DESC_OFFSET/APP_DESC_MAGIC and the field
 * offsets beside them; if that file's constants move, this moves with them and
 * the suite says so rather than a page silently losing its version. */
function standInImage(version = '0.1.0+testpage', project = 'panel', build = '') {
  const buf = Buffer.alloc(0x100, 0);
  buf.writeUInt8(0xE9, 0);                 // image magic
  buf.writeUInt8(1, 1);                    // one segment, whose length the page's build cuts the image to
  buf.writeUInt32LE(0x100 - 0x20 - 0x10, 0x1C);
  buf.writeUInt32LE(0xABCD5432, 0x20);     // esp_app_desc_t magic
  buf.writeUInt32LE(6611, 0x20 + 4);       // secure_version: the build number mksite requires of an update image (OTA-2)
  buf.write(version, 0x20 + 16, 32, 'utf8');
  buf.write(project, 0x20 + 48, 32, 'utf8');
  if (build) Buffer.from(build, 'hex').copy(buf, 0x20 + 144);   // app_elf_sha256: the 16 hex a probe's hello names
  return buf;
}

// A partition table as gen_esp32part.py writes it, read from one of the panel's own CSVs; with where its otadata and first app slot are.
function csvTable(file) {
  const subtypes = {nvs: 2, phy: 1, ota: 0, spiffs: 0x82, factory: 0, ota_0: 0x10, ota_1: 0x11};
  const number = text => (/K$/.test(text) ? parseInt(text) * 1024 : Number(text));
  const rows = fs.readFileSync(path.join(ROOT, file), 'utf8').split('\n').filter(line => line.trim() && !line.startsWith('#')).map(line => {
    const [label, kind, subtype, offset, size] = line.split(',').map(field => field.trim());
    return {label, type: kind === 'app' ? 0 : 1, subtype: subtype in subtypes ? subtypes[subtype] : Number(subtype), offset: number(offset), size: number(size)};
  });
  const bin = Buffer.concat(rows.map(({label, type, subtype, offset, size}) => {
    const entry = Buffer.alloc(32, 0);
    entry.writeUInt16LE(0x50AA, 0);
    entry.writeUInt8(type, 2);
    entry.writeUInt8(subtype, 3);
    entry.writeUInt32LE(offset, 4);
    entry.writeUInt32LE(size, 8);
    entry.write(label, 12, 16, 'ascii');
    return entry;
  }).concat([Buffer.alloc(32, 0xFF)]));
  const otadata = rows.find(row => row.type === 1 && row.subtype === 0);
  return {bin, rows, otadata: otadata && otadata.offset, app: rows.find(row => row.type === 0).offset};
}

// The partition table standInParts publishes for a build (what a board flashed from it carries in flash).
function partsTable(csv) {
  return csv ? csvTable(csv).bin : fs.readFileSync(path.join(ROOT, 'tools', 'testdata', 'panel-partition-table.bin'));
}

// A build as ESP-IDF leaves one to be flashed as parts (WEB-4), with the real partition table, the chain table or any of the
// panel's partition CSVs (`csv`); `encrypted` marks its app the way flasher_args.json does. The bootloader's header says 16 MB, or 4 on the chain table.
function standInParts(directory, {name, encrypted = false, chain = false, csv = chain ? 'panel/partitions.chain-4mb.csv' : null}) {
  const bootloader = standInImage();
  bootloader.writeUInt8(chain ? 0x2F : 0x4F, 3);
  const grid = csv && csvTable(csv), otadata = grid ? grid.otadata : 0xf000, app = grid ? grid.app : 0x20000;
  const table = partsTable(csv);
  const folder = path.join(directory, 'firmware', name), files = {
    '0x0': ['bootloader/bootloader.bin', bootloader],
    '0x8000': ['partition_table/partition-table.bin', table],
    ...(otadata === undefined ? {} : {['0x' + otadata.toString(16)]: ['ota_data_initial.bin', Buffer.alloc(0x2000, 0xFF)]}),
    ['0x' + app.toString(16)]: ['panel.bin', standInImage()]};
  for (const [rel, bytes] of Object.values(files)) {
    fs.mkdirSync(path.dirname(path.join(folder, rel)), {recursive: true});
    fs.writeFileSync(path.join(folder, rel), bytes);
  }
  fs.writeFileSync(path.join(folder, 'flasher_args.json'), JSON.stringify({
    flash_files: Object.fromEntries(Object.entries(files).map(([o, [rel]]) => [o, rel])),
    app: {offset: '0x' + app.toString(16), file: 'panel.bin', encrypted: String(encrypted)}}));
}

// What a page is generated from unless a test names its builds: the panel as parts, which an update can write.
// MERGED_BUILDS is the panel as one image from 0x0, which an update refuses.
const DEFAULT_BUILDS = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, 'panel-ota-esp32s3.bin'];
const MERGED_BUILDS = ['probe-esp32.bin', 'probe-esp32s3.bin', 'panel-esp32s3.bin', 'panel-ota-esp32s3.bin'];

// mksite.py is 2.7 s a run (0.7 s once TREE_SHARE below holds the tree half) and the suites ask for a few dozen distinct pages 136 times, so each is generated once.
const generated = new Map();
// The board support and the catalogue plan (about 1.6 s of a 2.7 s mksite.py run) depend on the tree alone, which a
// suite never changes: the first run keeps them in TREE_SHARE and the rest read them (derived_cache.shared, CI-42).
if (!process.env.TREE_SHARE) {
  const share = fs.mkdtempSync(path.join(os.tmpdir(), 'pageharness-share-'));
  process.env.TREE_SHARE = share;
  process.on('exit', () => fs.rmSync(share, {recursive: true, force: true}));
}

// `files`, when given, receives every manifest the page could fetch.
function generatePage(builds, page = 'index.html', files = null, environment = {}) {
  const key = JSON.stringify([builds, page, environment]);
  if (!generated.has(key)) generated.set(key, generateFresh(builds, page, environment));
  const {html, manifests, partData} = generated.get(key);
  if (files) {
    for (const [name, text] of manifests) files.set(name, text);
    PUBLISHED_PARTS.set(files, new Map([...(PUBLISHED_PARTS.get(files) || []), ...partData]));
  }
  return html;
}
// The bytes of every part a generated site publishes, by the manifests' map it was generated into: the page checks each part's sha256.
const PUBLISHED_PARTS = new WeakMap();
function publishedParts(directory) {
  const found = new Map();
  const walk = relative => {
    for (const entry of fs.readdirSync(path.join(directory, relative), {withFileTypes: true})) {
      const name = relative + '/' + entry.name;
      if (entry.isDirectory()) walk(name); else found.set(name, fs.readFileSync(path.join(directory, name)));
    }
  };
  if (fs.existsSync(path.join(directory, 'firmware'))) walk('firmware');
  return found;
}

function generateFresh(builds, page, environment) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'pageharness-'));
  try {
    // Built from the images that exist, each a stand-in mksite.py reads a
    // version from: it refuses one without, and faking that away hides the check.
    fs.mkdirSync(path.join(dir, 'firmware'), {recursive: true});
    for (const artefact of builds || DEFAULT_BUILDS) {
      if (typeof artefact === 'object' && artefact.file) fs.writeFileSync(path.join(dir, 'firmware', artefact.file), artefact.text);   // a file CI writes beside the images
      else if (typeof artefact === 'object') standInParts(dir, artefact);
      else fs.writeFileSync(path.join(dir, 'firmware', artefact), artefact.startsWith('probe-') ? standInImage('0.1.0+testpage', 'probe', BUILD) : standInImage());   // the probe is the build HELLO names
    }
    execFileSync('python3', [path.join(ROOT, 'tools', 'mksite.py'), dir].concat(environment.DF_SETUP_API ? ['--identify-api', environment.DF_SETUP_API] : [],
                                                                         environment.debug ? ['--debug'] : []),
                 {stdio: 'pipe', env: Object.assign({}, process.env, environment)});
    const html = fs.readFileSync(path.join(dir, 'cvsfl', page), 'utf8');
    const manifests = fs.readdirSync(path.join(dir, 'cvsfl')).filter(name => name.endsWith('.json'))
      .map(name => [name, fs.readFileSync(path.join(dir, 'cvsfl', name), 'utf8')]);
    return {html, manifests, partData: publishedParts(path.join(dir, 'cvsfl'))};
  } finally {
    fs.rmSync(dir, {recursive: true, force: true});
  }
}

// The size a manifest publishes for a part: what a part served as it is published weighs.
function publishedBytes(files, name) {
  let found;
  for (const text of files.values()) JSON.parse(text, (key, value) => { if (value && value.path === name && found === undefined) found = value.bytes; return value; });
  return found;
}

// What the page reaches beyond the DOM: object URLs a test can read back, the
// manifests it fetches, and a console that keeps every line it was handed.
function pageIO(files, service, boardService, missingParts = [], partBytes = null, partReply = null, hungFiles = []) {
  const blobs = new Map(), consoleLines = [], requests = [], boardRequests = [], parts = [];
  let nblob = 0;
  const URLs = {createObjectURL: b => { const u = 'blob:' + (++nblob); blobs.set(u, b); return u; },
                revokeObjectURL: u => blobs.delete(u)};
  function Blob(parts, o) { this.parts = parts; this.type = (o && o.type) || ''; }
  // The published page names the service by a path on its own origin, forwarded there to the service: the stand-in origin drops that path.
  const absolute = name => name.replace(new RegExp('^/api/setup(?=/)'), API);
  // Anything absolute is the setup service (WEB-26): logged whole, answered by `service` or refused as offline.
  const serviceFetch = async (name, init) => {
    requests.push({url: name, method: init.method || 'GET', headers: init.headers || {}, body: init.body || null,
                   credentials: init.credentials});
    if (!service) throw new TypeError('Failed to fetch');
    const r = await service(name, init);
    const h = r.headers || {};
    const body = watched(init.method || 'GET', name, r);
    return {ok: 400 > r.status, status: r.status, json: r.stallBody ? () => new Promise(() => {}) : async () => body, blob: async () => new Blob([r.bytes || ''], {type: h['content-type'] || ''}), headers: {get: name => h[name.toLowerCase()] || null}};
  };
  // A firmware part as the Pages CDN serves it: its published bytes, or what `partReply(name, attempt)` says (a status, headers, a size, `flip` for one bit changed; a promise holds the answer back).
  const partResponse = async name => {
    parts.push(name);
    const reply = partReply && await partReply(name, parts.filter(part => part === name).length);
    if (reply && reply.bytes !== undefined) return {ok: true, status: 200, arrayBuffer: async () => new ArrayBuffer(reply.bytes)};
    if (reply && reply.flip) {   // the published bytes with one bit changed: same size, another sha256
      const bytes = Uint8Array.from((PUBLISHED_PARTS.get(files) || new Map()).get(name) || new Uint8Array(publishedBytes(files, name)));
      bytes[bytes.length >> 1] ^= 1;
      return {ok: true, status: 200, arrayBuffer: async () => bytes.buffer};
    }
    if (reply) return {ok: false, status: reply.status, headers: {get: key => (reply.headers || {})[key.toLowerCase()] || null}};
    const published = partBytes === null && (PUBLISHED_PARTS.get(files) || new Map()).get(name);
    if (published) return {ok: true, status: 200, arrayBuffer: async () => published.buffer.slice(published.byteOffset, published.byteOffset + published.length)};
    return {ok: true, status: 200, arrayBuffer: async () => new ArrayBuffer(partBytes === null ? publishedBytes(files, name) : partBytes)};
  };
  const fetch = async (asked, init = {}) => {
    const name = absolute(asked);
    if (hungFiles.includes(name)) return new Promise(() => {});   // a request the network never answers
    if (boardService && name.startsWith('http') && name.slice(name.indexOf('/', 8)).startsWith('/v1/boards')) {
      const request = {url: name, method: init.method || 'GET', headers: init.headers || {}, body: init.body || null, credentials: init.credentials};
      boardRequests.push(request);
      const reply = await boardService(name.slice(name.indexOf('/', 8)), request);
      const headers = reply.headers || {};
      const body = watched(request.method, name, reply);
      return {ok: 400 > reply.status, status: reply.status, json: async () => body, headers: {get: key => headers[key.toLowerCase()] || null}};
    }
    if (name.startsWith('https:') || name.startsWith('http:')) return serviceFetch(name, init);
    if (name.startsWith('firmware/') && !missingParts.includes(name)) return partResponse(name);   // a part the page writes itself (WEB-39)
    if (!files.has(name)) return {ok: false, status: 404, json: async () => { throw new Error('404 ' + name); },
                                  arrayBuffer: async () => new TextEncoder().encode('<h1>404</h1>').buffer};
    // A size override serves zeros of that size, so the manifest names their sha256 too.
    const zeros = partBytes === null ? null : require('crypto').createHash('sha256').update(Buffer.alloc(partBytes)).digest('hex');
    return {ok: true, status: 200, json: async () => JSON.parse(files.get(name), (key, value) => (partBytes === null ? value : key === 'bytes' ? partBytes : key === 'sha256' ? zeros : value))};
  };
  const pageConsole = Object.fromEntries(['log', 'info', 'warn', 'error', 'debug'].map(k =>
    [k, (...a) => { consoleLines.push(a.map(String).join(' ')); }]));
  return {URLs, Blob, fetch, pageConsole, blobs, consoleLines, requests, boardRequests, parts};
}

// esptool-js 0.6 as the page drives it: the ROM loader holds the port from main() to disconnect(), and
// after('hard_reset') pulses RTS as its HardReset does. `rom`: chip, flashId, flashCap (C3/S3 only), psramCap (S3), revision (major x 100 + minor), unreachable,
// unidentified (the loader synced and has no chip), manualGate (the page's question before a write is left to the test; else "Use this board" is pressed once it shows),
// changeBaudFails, silentWhenRaised (the chip stops answering once the baud is raised), writeFailsWhenRaised (the first block times out), dropsWhenRaised (the port is lost after the first block: a NetworkError), failAt (the write throws failError, else a timeout, after that many parts), throttled (a hidden tab's clamped timers: a region read and a written block give up as the library's own poll does, WEB-110),
// tabAt (address => ...: the scenario moves the tab as that region is read), stubOutlives (the first write fails with the RAM stub left running; a
// loader that syncs onto it must use the stub's commands, as the library does once IS_STUB is set; the board's reset clears it), partBytes (the size of every part), script (fileArray => steps
// {wait, index, written, total, look} the library reports, `look` called after each). Each write keeps its parts' addresses and bytes.
const SIMULATED_MAC = 'C0:4E:30:00:8B:00';   // the one board every simulator here stands for

function fakeEsptool(clock, rom, writes, answerGate, tabHidden = () => false) {
  const sleep = ms => new Promise(resolve => clock.setTimeout(resolve, ms));
  // @req WEB-110 - `rom.throttled`: what the pinned esptool-js does while a hidden tab clamps its timers. Its read measures
  // the deadline on the wall clock and polls through a timer, so it sleeps past the deadline and gives up with the board's
  // answer in the transport's buffer. tools/test_page_hidden.js drives the library itself to show that is what it does.
  const THROTTLED_MS = 3000;   // the block and region deadline its poll sleeps past
  const throttled = async () => {
    if (!rom.throttled || !tabHidden()) return;
    await sleep(THROTTLED_MS);
    throw new Error('Serial data stream stopped: Possible serial noise or corruption.');
  };
  class Transport {
    constructor(device) { this.device = device; }
    async disconnect() { (this.device.disconnects = this.device.disconnects || []).push(this.device.held); this.device.resetsAtHandover = this.device.resets; this.device.held = false; }
  }
  class ESPLoader {
    constructor({transport, baudrate, terminal}) {
      this.transport = transport;
      this.terminal = terminal;
      this.baudrate = baudrate;
      writes.bauds.push('loader@' + baudrate);
      // The chip and the firmware on it are one board, so the ROM loader reads the same MAC the simulated board has.
      // The page has no other source: no firmware prints one (SEC-24).
      this.chip = Object.assign({CHIP_NAME: rom.chip, readMac: async () => { if (rom.macUnreadable) throw new Error('this chip does not answer'); return rom.mac || SIMULATED_MAC; }}, rom.flashCap === undefined ? {} : {getFlashCap: async () => rom.flashCap},
                                rom.psramCap === undefined ? {} : {getPsramCap: async () => rom.psramCap},
                                rom.revision === undefined ? {} : {getChipRevision: async () => rom.revision});
    }
    async main() {
      if (rom.busy) throw Object.assign(new Error("Failed to execute 'open' on 'SerialPort': Failed to open serial port."), {name: 'NetworkError'});
      if (this.transport.device.gone) throw Object.assign(new Error('The device has been lost.'), {name: 'NetworkError'});
      if (rom.unreachable) throw new Error('Failed to connect with the device');
      if (rom.unidentified) throw new TypeError("Cannot read properties of null (reading 'getChipDescription')");   // esptool-js 0.6 on a chip it has no magic for
      writes.calls.push('main');
      this.transport.device.held = true;
      for (const line of rom.say || []) this.terminal.writeLine(line);
      if (rom.hang === 'connect' || writes.calls.filter(call => call === 'main').length > rom.connects) return new Promise(() => {});   // a loader that never answers, or not once it has `connects` times
      this.syncStubDetected = !!this.transport.device.stubRunning;
      if (rom.stubOutlives) this.transport.device.stubRunning = true;
      await sleep(100);
      return rom.chip;
    }
    refuseBeforeWriting() {
      if (rom.stubOutlives && this.syncStubDetected && !this.IS_STUB) throw new Error('No serial data received.');
      if (rom.writeFailsWhenRaised && this.raised) throw new Error('Timed out waiting for packet header');
    }
    async changeBaud() {
      if (rom.hang === 'baud') return new Promise(() => {});
      writes.bauds.push('changeBaud@' + this.baudrate);
      if (rom.changeBaudFails) throw new Error('Failed to change the baud rate');
      this.raised = this.baudrate > 115200;
    }
    async eraseFlash() { writes.calls.push('eraseFlash'); writes.stray.push('eraseFlash'); }
    async eraseRegion() { writes.calls.push('eraseRegion'); writes.stray.push('eraseRegion'); }
    async readFlash(address, size) {
      writes.reads.push([address, size]);
      writes.order.push('read');
      if (rom.tabAt) rom.tabAt(address);   // the scenario moves the tab as this region is read
      if (address >= rom.hangFrom) return new Promise(() => {});   // a region that never answers
      await throttled();
      if (rom.table instanceof Error) throw rom.table;
      const refused = rom.readError && rom.readError(address);
      if (refused) throw refused;
      if (rom.flash) return Uint8Array.from(Buffer.concat([rom.flash.subarray(address, address + size), Buffer.alloc(size, 0xFF)]).subarray(0, size));   // a whole flash image: erased beyond it
      return Uint8Array.from(Buffer.concat([rom.table, Buffer.alloc(size, 0xFF)]).subarray(0, size));
    }
    async readFlashId() {
      if (rom.hang === 'flash') return new Promise(() => {});
      if (rom.silentWhenRaised && this.raised) throw new Error('No serial data received.');
      const answer = tries => clock.setTimeout(() => { if (!answerGate() && tries < 20) answer(tries + 1); }, 50);
      if (!rom.manualGate) answer(0);
      return rom.flashId;
    }
    async writeFlash(options) {
      writes.calls.push('writeFlash');
      writes.order.push('write');
      this.refuseBeforeWriting();
      writes.push({addresses: options.fileArray.map(file => file.address), eraseAll: options.eraseAll,
                   files: new Map(options.fileArray.map(file => [file.address, file.data]))});
      if (rom.stubOutlives && writes.length === 1) throw new Error('Timed out waiting for packet header');
      for (const step of rom.script ? rom.script(options.fileArray) : []) {
        await sleep(step.wait);
        if (step.written !== undefined) options.reportProgress(step.index, step.written, step.total);
        if (step.look) step.look();
        await throttled();   // a block's acknowledgement is read on the same poll as a region (WEB-110)
        if (rom.dropsWhenRaised && this.raised) throw Object.assign(new Error('The device has been lost.'), {name: 'NetworkError'});
      }
      if (!rom.script) for (const [index, file] of options.fileArray.entries()) {
        if (rom.failAt === index) throw rom.failError || new Error('Timed out waiting for packet header');
        options.reportProgress(index, file.data.length, file.data.length);
      }
      await sleep(300);
    }
    async after() {
      this.transport.device.stubRunning = false;
      if (rom.hardReset === false) return;
      await this.transport.device.setSignals({dataTerminalReady: false, requestToSend: true});
      await sleep(100);
      await this.transport.device.setSignals({dataTerminalReady: false, requestToSend: false});
    }
  }
  return {Transport, ESPLoader};
}

// A module the page loads from a file it publishes (the importers, @lumilang/board-import; the setup composer,
// @lumilang/board-fingerprint's setup.js), imported from the tree. The importers' `yaml` resolves as the page's
// import map resolves it, and their module is null when no copy of yaml is installed here.
const YAML = ['node_modules', 'lumilang-tools/node_modules', 'tools/node_modules'].map(d => path.join(ROOT, d, 'yaml'))
  .concat(['/app/node_modules/yaml']).find(d => fs.existsSync(path.join(d, 'browser', 'index.js')));
let hooked = false;
async function publishedModule(src) {
  const [name, ...rest] = src.split('/');
  if (name === 'board-import') {
    if (!YAML) return null;
    if (!hooked) {
      hooked = true;
      const url = require('url').pathToFileURL(path.join(YAML, 'browser', 'index.js')).href, Module = require('module');
      // Node before 22.15 has no registerHooks; register() takes the same hook from a module of its own.
      const resolve = (specifier, context, nextResolve) => (specifier === 'yaml' ? {url, shortCircuit: true} : nextResolve(specifier, context));
      if (Module.registerHooks) Module.registerHooks({resolve});
      else Module.register('data:text/javascript,' + encodeURIComponent('const url = ' + JSON.stringify(url) + '; export const resolve = ' + resolve));
    }
  }
  const pkg = [path.join(ROOT, 'node_modules', '@LumiLang', name), path.join(ROOT, 'lumilang-tools', 'packages', name)]
    .find(d => fs.existsSync(path.join(d, 'package.json')));
  return pkg ? import(require('url').pathToFileURL(path.join(pkg, rest.join('/'))).href) : null;
}

// The part of IndexedDB the identify queue uses (put, delete, getAll on one store), over `rows`, which a test can keep across a reload.
function fakeIndexedDB(rows = new Map()) {
  const clone = v => JSON.parse(JSON.stringify(v));
  const req = fn => {
    const r = {};
    Promise.resolve().then(() => {
      try { r.result = fn(); if (r.onsuccess) r.onsuccess(); } catch (e) { r.error = e; if (r.onerror) r.onerror(); }
    });
    return r;
  };
  const store = {put: e => req(() => { rows.set(e.client_id, clone(e)); }), delete: id => req(() => { rows.delete(id); }),
                 getAll: () => req(() => [...rows.values()].map(clone))};
  const db = {transaction: () => ({objectStore: () => store}), createObjectStore() {}};
  let created = rows.size > 0;
  return {rows, open() {
    const r = {};
    Promise.resolve().then(() => {
      r.result = db;
      if (!created) { created = true; if (r.onupgradeneeded) r.onupgradeneeded(); }
      if (r.onsuccess) r.onsuccess();
    });
    return r;
  }};
}

// WebCrypto as far as the page uses it; node's own digest resolves off the virtual clock's turns, this one does not.
function fakeCrypto() {
  return {getRandomValues: a => globalThis.crypto.getRandomValues(a),
          subtle: {digest: async (alg, data) => { const d = require('crypto').createHash('sha256').update(data).digest(); return d.buffer.slice(d.byteOffset, d.byteOffset + d.length); }}};
}

function loadPage(opts = {}) {
  if (cardLanguage) opts = Object.assign({}, opts, {lang: cardLanguage});
  const files = new Map();
  // `mutate`: [from, to] pairs applied to the generated page, for a test that shows its check can fail.
  const html = (opts.mutate || []).reduce((text, [from, to]) => { if (!text.includes(from)) throw new Error('mutation target gone: ' + from); return text.replace(from, to); },
                                          opts.html || generatePage(opts.builds, 'index.html', files, opts.env));
  const clock = makeClock();
  const {document, El, byId} = makeDom(clock);   // namecheck: ok the DOM class keeps its name; this line only adds byId

  // The ids the page's own markup declares. Registering them up front is what
  // makes "the page asked for an element that does not exist" a thing this
  // harness could notice, rather than something it papers over.
  const markup = html.replace(new RegExp('<script[^>]*>[\\s\\S]*?</script>|<!--[\\s\\S]*?-->', 'g'), '');   // an id in the page's code is no element
  const declared = new Set([...markup.matchAll(new RegExp('id="([\\w:-]+)"', 'g'))].map(m => m[1]));
  for (const id of declared) byId.set(id, Object.assign(new El('div', document), {id, served: markupInside(markup, id)}));
  // The tags the markup declares, read before the script runs.
  for (const tag of html.matchAll(new RegExp('<(\\w+)((?:\\s+[\\w:-]+(?:="[^"]*")?)*)\\s*>', 'g'))) {
    const id = (new RegExp('\\sid="([\\w:-]+)"').exec(tag[2]) || [])[1];
    if (id && declared.has(id)) readAttrs(document.getElementById(id), tag[2]);
  }
  const markupAttributes = new Map([...byId].map(([id, element]) => [id, attributesOf(element)]));

  const scripts = [...html.matchAll(new RegExp('<script>([\\s\\S]*?)</script>', 'g'))].map(m => m[1]);
  const dataLine = scripts.find(script => script.includes('window.FLEET'));
  const flow = scripts.find(script => script.includes('startRunWatch'));
  if (!flow) throw new Error('the generated page has no flow script in it');
  const DATA = JSON.parse(dataLine.slice(dataLine.indexOf('=') + 1).trim().replace(new RegExp(';$'), ''));

  const store = new Map();
  // Boards met before the page loads; the namespace is read from the page so it cannot drift.
  const ns = (new RegExp("const NS = '([^']+)'").exec(flow) || [])[1];
  if (!ns) throw new Error('the page no longer declares its storage namespace');
  if (opts.seed) {
    store.set(ns + ':index', JSON.stringify(opts.seed.map(r => r.mac)));
    for (const r of opts.seed) store.set(ns + ':board:' + r.mac, JSON.stringify(r));
  }
  // An adapter a previous session found has no auto-reset circuit: only a reload shows it kept.
  if (opts.seedNoReset) store.set(ns + ':noreset', JSON.stringify(Object.fromEntries(opts.seedNoReset.map(k => [k, true]))));
  const localStorage = {
    getItem: k => (store.has(k) ? store.get(k) : null),
    setItem: (k, v) => { if (opts.noStorage) throw new Error('site data blocked'); store.set(k, String(v)); },
    removeItem: k => store.delete(k),
  };

  const sim = (opts.makeSim || (c => new ProbeSim(c, opts.probe || {})))(clock);
  const port = new FakePort(sim, Object.assign({held: !!opts.portHeld}, opts.port || {}));
  const {navigator, ports, fireSerial, link, chooser} = makeSerial(clock, sim, port, opts);

  const RealDate = Date;
  function FakeDate(...a) { return a.length ? new RealDate(...a) : new RealDate(clock.EPOCH + clock.now); }
  FakeDate.now = () => clock.EPOCH + clock.now;
  FakeDate.parse = RealDate.parse;

  const session = opts.session || new Map();   // one tab's sessionStorage, shared across a reload
  const idb = opts.idb === null ? undefined : fakeIndexedDB(opts.idbRows);
  // The text selection: what a person has marked, as far as the page asks (`selectAllChildren` is what the page does on a refused copy).
  const selection = {isCollapsed: true, anchorNode: null, selectAllChildren(node) { selection.isCollapsed = false; selection.anchorNode = node; }};
  document.getSelection = () => selection;
  const winListeners = {};
  const win = {FLEET: DATA, createImageBitmap: async file => (String(file.name).includes('broken') ? Promise.reject(new Error('decode')) : {width: 4000, height: 3000, close() {}}), addEventListener: (event, listener) => { (winListeners[event] = winListeners[event] || []).push(listener); }, fire: event => (winListeners[event] || []).forEach(listener => listener({})), getSelection: () => selection, isSecureContext: true, crypto: fakeCrypto(), indexedDB: idb, history: {replaceState(state, title, url) { win.url = url; location.hash = url.includes('#') ? url.slice(url.indexOf('#')) : ''; }},
               sessionStorage: {getItem: k => (session.has(k) ? session.get(k) : null),
                                setItem: (k, v) => session.set(k, String(v)), removeItem: k => session.delete(k)}};
  const location = {reload() { win.reloaded = true; }, search: opts.search || '', hash: opts.hash || '',
                    pathname: '/cvsfl/index.html', assign(url) { win.assigned = url; }};
  if (opts.path) location.pathname = opts.path;
  if (opts.siteLink) document._siteLink = opts.siteLink;

  const boards = opts.boards === null ? null : fakeBoards(opts.boards, clock);
  const {URLs, Blob, fetch, pageConsole, blobs, consoleLines, requests, boardRequests, parts} = pageIO(files, opts.service, boards, opts.missingParts, (opts.rom || {}).partBytes === undefined ? null : opts.rom.partBytes, opts.partReply, opts.hungFiles);
  // The flash the ROM loader reads (WEB-39): 16 MB by its ID unless a scenario says otherwise.
  const rom = Object.assign({chip: 'ESP32-S3', flashId: 0x1840ef}, opts.rom || {}), writes = Object.assign([], {stray: [], calls: [], bauds: [], reads: [], order: []});   // stray: an erase that did not come with a write; bauds: each loader's start and baud change
  // `rom.table`: the partition table in the board's flash (an Error: the read fails); the table of the first panel build unless a scenario says otherwise.
  if (rom.table === undefined) {
    const panel = (opts.builds || DEFAULT_BUILDS).find(build => typeof build === 'object' && /^panel/.test(build.name));
    rom.table = panel ? partsTable(panel.csv || (panel.chain ? 'panel/partitions.chain-4mb.csv' : null)) : Buffer.alloc(0);
  }
  if (opts.rom !== null) win.esptool = fakeEsptool(clock, rom, writes, () => {
    const use = document.getElementById('flashUse');
    if (use && !use.disabled) use.click();
    return !!use;
  }, () => document.visibilityState === 'hidden');
  if (boards && !DATA.api) DATA.api = API;   // the board service's base, as --identify-api sets it
  // The page's module scripts (the board-fingerprint package, the importers), imported as the ES modules they are;
  // their exports become the window global the page reads lazily. `ready` resolves when all are in.
  const MODULE = new RegExp('<script type="module" data-pkg="[^"]+"( data-src="([^"]+)")?>([\\s\\S]*?)</script>', 'g');
  const ready = Promise.all([...html.matchAll(MODULE)].map(async m => {
    const glob = new RegExp('globalThis\\.(\\w+) = ').exec(m[3])[1];
    const ns = m[2] ? await publishedModule(m[2])
                    : await import('data:text/javascript;base64,' + Buffer.from(m[3]).toString('base64'));
    if (ns || (opts.modules && opts.modules[glob])) win[glob] = Object.assign({}, ns || {}, (opts.modules || {})[glob]);
  }));
  if (opts.seedStore) for (const [k, v] of Object.entries(opts.seedStore)) store.set(k, JSON.stringify(v));
  const fn = new Function(
    'document', 'window', 'navigator', 'localStorage', 'setTimeout', 'setInterval',
    'clearTimeout', 'clearInterval', 'Date', 'confirm', 'location', 'URL', 'Blob',
    'TextEncoder', 'TextDecoderStream', 'console', 'fetch',
    flow);
  // A browser's timers and fetch throw "Illegal invocation" when called as a method of anything but window.
  const own = f => function (...a) { if (this !== undefined && this !== win) throw new TypeError('Illegal invocation'); return f(...a); };
  fn(document, win, navigator, localStorage,
     own((f, ms) => clock.setTimeout(f, ms)), own((f, ms) => clock.setInterval(f, ms)),
     own(id => clock.clear(id)), own(id => clock.clear(id)),
     FakeDate, () => true, location, URLs, Blob,
     TextEncoder, TextDecoderStream, pageConsole, own(fetch));

  let template = null;
  const seeCard = () => cardSeen(template = template || parseMarkup(html), byId), language = (opts.lang || 'en').slice(0, 2);
  const seeTexts = () => pageTexts(template = template || parseMarkup(html), byId);
  const published = !opts.mutate && !opts.html && !(opts.env || {}).debug;
  const advance = clock.advance;
  clock.advance = async ms => {
    const result = await advance(ms);
    if (cardLog) logCards(document, byId, markupAttributes, language);
    if (published) { const seen = Object.assign(seeCard(), {language}); cardsShown.set(JSON.stringify(seen), seen); for (const text of seeTexts()) (textsShown[language]).add(text); }
    return result;
  };
  const shows = id => byId.has(id) && onPage(byId.get(id));   // for a check that something is gone
  const pressable = () => [...byId].filter(([, element]) => element.tagName === 'BUTTON' && !element.disabled && onPage(element)).map(([id]) => id);
  const $ = id => { const element = document.getElementById(id); if (!element) throw new Error('the page has no #' + id + ' now; a person can press ' + pressable().join(' ')); return element; };
  const STEP_PARTS = ['cardHead', 'cardSummary', 'fpBox', 'slotPrimary', 'slotSecondary', 'slotLink'];
  return {
    clock, document, html, sim, port, $, shows, pressable, win, location, store, cardSeen: seeCard, idb, session, declared, ns, blobs, files, consoleLines, requests, boardRequests, boards, ready, texts: seeTexts, copied: () => opts.copied || [],
    rom, writes, parts, chooser,
    // What the page has put on the screen, flattened, for assertions that are
    // about what the operator can see rather than about the DOM.
    screen: () => ['banner', 'boardPick', 'sendBox', 'fpConfirm', ...STEP_PARTS, 'stageNow', 'question', 'log'].filter(id => byId.has(id))   // stageNow and log are the debug build's
        .map(id => $(id).textContent + ' ' + $(id).innerHTML).join('\n'),
    // The run's step card as it reads top to bottom: heading, summary, body, then the primary, secondary and link slots (WEB-59).
    step: () => STEP_PARTS.map(id => $(id).innerHTML).join('\n').replace(RE.quote, '"').replace(RE.apostrophe, "'"),   // quotes read as shown
    stepText: () => STEP_PARTS.map(id => $(id).textContent).join(' '),
    // The safety card's own parts: the line under the bullets and its slots, where Start detection sits.
    choice: () => ['fpChoice', 'slotPrimary', 'slotSecondary', 'slotLink'].map(id => $(id).innerHTML).join(''),
    progress: () => $('progress').querySelector('.msg').textContent,
    // Answer whatever question is on screen the way an operator would: find
    // the option and press it. An option button carries its value in a data
    // attribute because its visible text is now a child element - some
    // options are a picture and a caption rather than a word - so the value
    // is what this matches on, with the text as a fallback for a plain
    // button that has no swatch.
    press(value) {
      const ctl = $('qControls');
      for (const b of ctl.children) {
        if (b.dataset.v === value || b.textContent === value) { b.click(); return true; }
      }
      return false;
    },
    // The options the page is offering right now.
    options() {
      const ctl = $('qControls');
      return ctl.children.filter(c => c.tagName === 'BUTTON')
        .map(b => (b.dataset.v !== undefined ? b.dataset.v : b.textContent));
    },
    // The control the page drew for the question on screen: every option, with
    // whether it came with a picture of itself and whether that picture moves.
    optionCards() {
      const ctl = $('qControls');
      return ctl.children.filter(c => c.tagName === 'BUTTON').map(b => {
        const sw = b.children.find(c => c.className && c.className.indexOf('sw ') === 0);
        return {v: b.dataset.v, label: b.title, swatch: sw ? sw.className : null,
                animated: !!(sw && sw.children.length)};
      });
    },
    // What the pin map is showing for one GPIO. The map is the one part of
    // the page that is watched rather than read, and it was also the part
    // with no test - which is how it went a whole project without ever being
    // filled in during a run.
    pin(n) {
      const el = $('pinGrid').children[n];
      return el ? {classes: [...el.classList._s], title: el.title || ''} : null;
    },
    click(id) { const el = $(id); if (!el) return false; el.click(); return true; },
    // Keystrokes go to the focused element, as in a browser, and are lost when nothing has focus.
    type(text) { for (const key of text) if (document.activeElement) document.activeElement.value += key; },
    // The debug view's "just connect" (a page built with `debug: true`); the published page connects through Start detection.
    async attach() { $('justConnect').click(); await clock.advance(1); },
    // Start detection pressed again, by the way a person has: Stop, then Detect my board.
    detectAgain() { $('cardBack').click(); $('detectOpen').click(); $('fpIdentify').click(); },

    ports,
    fireSerial,
    // @req WEB-110 - the person switches to another tab ('hidden') and comes back ('visible'); the port stays open, only the
    // timers are throttled. Synchronous, so a scenario can schedule it on the clock, from inside a run.
    tab(state) { document.visibilityState = state; document.fire('visibilitychange'); },
    ...link,
    // Every write is the page's own esptool-js session (WEB-39): detection's first flash (`probe`, Start detection on a board
    // that does not answer `hello`), or the board card's Install (`new`) and Update (`panel`); the ROM loader holds the port,
    // writes, hard-resets (none with `installerReset: false`) and lets go. Returns that write: addresses and bytes.
    async install(which, opts = {}) {
      // `chip: undefined` passed on purpose is a loader that synced and named no chip, which a board really can do; `||` made that
      // untestable by handing every run an ESP32-S3, so no test could reach the page's absent-identity branch.
      Object.assign(rom, {chip: 'chip' in opts ? opts.chip : 'ESP32-S3', hardReset: opts.installerReset !== false});
      const before = writes.length;
      if (which === 'probe') {
        await clock.advance(60);   // Start detection is drawn on the safety card once the identify service answers its health check
        if ($('cards').dataset.card !== 'detect') $('detectOpen').click();
        $('fpIdentify').click();
        await clock.advance(6500);
      } else {
        $({new: 'installGo', panel: 'updateGo'}[which]).click();
        await clock.advance(1);
      }
      await clock.advance(1000);
      await clock.advance(2000);
      return writes.length > before ? writes[writes.length - 1] : null;
    },
  };
}

// ------------------------------------------------- identification (WEB-25, WEB-26)
//
// Entry points for driving the identify flow, also from an end-to-end test against the real service:
//   fpSession({fp, identify, svc, wait, rom, page, env, agree})  a page with a probe that answers `fingerprint`, attached
//       and identified. `svc`: a function (url, init) -> {status, body}; null: unreachable; fpSession.forward(base)
//       sends every request to a real API (set env.DF_SETUP_API to that base).
//   fpSession.oneGo(o)   the same, accepted and installed in one go, back on the proof stage; o.ssid/o.pass are typed
//                        and sent in the Wi-Fi step that follows the glass (WEB-57), o.shareOff ticks the opt-out box.
//   fpFinish(P, v)       flash the panel, let it store its line, restart and its glass give verdict v (touch kept by default, null none): returns the proof line's words, empty when none was sent.
//   confirmOnGlass(P, v) the glass asks, then gives verdict v (kept by default; null: a panel that never asks).
const API = 'https://api.stand-in.local';
const BUILD = '0123456789abcdef';
// What `hello` answers: the probe's own record (probe/test/vectors/primitives.json, which its backtest holds it to), with a release build.
const DRAW_OPTIONS = JSON.parse(fs.readFileSync(path.join(ROOT, 'probe', 'test', 'vectors', 'primitives.json'), 'utf8')).draw.questions;   // what the probe's draw asks
const HELLO = (({t, ...fields}) => Object.assign(fields, {build: BUILD}))(JSON.parse(fs.readFileSync(path.join(ROOT, 'probe', 'test', 'vectors', 'primitives.json'), 'utf8')).hello.record);
const LIBRARY = path.join(ROOT, 'tools', 'testdata', 'bfp-library.json');

const CONSENT = {version: 'photo-consent-1', text: 'I confirm the photo shows only the board.', notice: 'Photos are kept and used to identify boards.'};
const UPLOAD = {token: 'u1', url: 'https://api.test/u/u1', expires: '2026-10-14T00:00:00Z'};
// The support link (lumilang-fleet-api contract/setups.md, SRV-42): its consent, the forum, and the post the service writes.
const SUPPORT = {consent: {version: 'support-consent-1', text: 'Publish this support page for 14 days.', notice: 'No address, panel id or key is ever shown.'},
  forum: {name: 'Third party integrations', url: 'https://community.home-assistant.io/c/third-party/15'},
  post: {title: 'LumiLang setup: Guition 4848S040 (ESP32-S3): 2 configurations tried, none kept', body: '**Board:** Guition\n\nhttps://api.test/s/c1', category: ''},
  link: {code: 'c1', url: 'https://api.test/s/c1', expires: '2026-01-15T00:00:00Z'}};
const supportPath = (path, tail) => path.startsWith('/v1/setups/') && path.split('?')[0].endsWith(tail);
// The service's routes as [method, path test, answer]; the first that matches answers.
const ROUTES = [
  // `decay` as the service placed the client (WEB-40): true unless an option says false, or undefined for a service that does not say.
  ['GET', path => path === '/v1/health', options => (options.unhealthy ? {status: 503, body: {}}
    : {status: 200, body: Object.assign({ok: true, version: 'test'}, 'decay' in options ? (options.decay === undefined ? {} : {decay: options.decay}) : {decay: true})})],
  ['POST', route => route === '/v1/evidence-reports', options => ({status: options.evidenceStatus || 201, body: {id: 'e1'}})],   // @req SRV-116
  ['POST', p => p === '/v1/identify', () => ({status: 201, body: {experimental: true, library: {version: '2026.10.08.test'},
    decision: 'match', session: {id: 's1', key: 'k1'}}})],
  ['GET', p => p === '/v1/setups/consent', () => ({status: 200, body: CONSENT})],
  ['POST', p => p === '/v1/setups', o => (o.refuseSetups ? {status: o.refuseSetups, body: {code: 'setup-rate-limited'}}
    : {status: 201, body: {experimental: true, session: {id: 't1', key: 'k-t1', delete_token: 'd-t1'}, upload: Object.assign({}, UPLOAD, o.expires ? {expires: o.expires} : {}), consent: CONSENT, identification: null, evidence: {}}})],
  ['POST', p => p.startsWith('/v1/setups/') && p.endsWith('/evidence'), (o, init) => (init.body instanceof FormData
    ? {status: 200, body: {experimental: true, upload: 'upload-1', photos: init.body.getAll('photo').map((file, i) => ({sha256: 'ab'.repeat(31) + '0' + i, w: 64, h: 64}))}}
    : {status: 200, body: {experimental: true, identification: null, url: {url: 'https://shop.example/x', status: o.urlStatus || 'fetched', title: 'Shop title'}}})],
  ['POST', p => p.startsWith('/v1/setups/') && p.endsWith('/upload'), () => ({status: 200, body: {experimental: true, upload: Object.assign({}, UPLOAD, {url: 'https://api.test/u/u2'})}})],
  ['POST', p => p.endsWith('/candidates'), (o, init) => {
    const candidate = servedCandidate(o, JSON.parse(init.body || '{}'));
    const step = (o.steps || []).shift() || (candidate ? {kind: 'confirm', board: candidate.board, line: candidate.line, why: 'the board-settings test decides'}
      : {kind: 'none', why: 'none'});
    return {status: 200, body: {experimental: true, candidates: candidate ? [candidate] : [], next_step: o.nextStep || null, step,
      suggestions: o.suggestions || [], ai: o.ai || 'none', ai_reason: o.aiReason || null}};
  }],
  ['POST', p => p.endsWith('/outcome'), () => ({status: 200, body: {state: 'confirmed',
    proof: {url: API + '/s/0123456789abcdefghjkmnpqrs', check: {digits: '47', colours: 'GBR'}}}})],
  ['POST', p => p.endsWith('/contribution'), () => ({status: 201, body: {status: 'pending'}})],
  ['POST', p => p.endsWith('/probe'), o => (o.probe403 ? {status: 403, body: {code: 'setup-probe-build-unknown'}} : {status: 200, body: {stored: {}}})],
  ['POST', p => p.endsWith('/answers'), () => ({status: 200, body: {}})],
  ['POST', path => path === '/v1/screen-reports', options => (options.refuse ? {status: 422, body: {code: 'screen-report-invalid'}}
    : {status: 201, body: {experimental: true}})],
  // The support request (SRV-70): an address without an @ is refused; a later visit reads `options.requests[<session id>]`.
  // The support request (SRV-70, R66): multipart words (10 characters at least), log and pictures; a later visit reads `options.requests[<session id>]`.
  ['POST', path => supportPath(path, '/support-request'), (options, init) => (init.body instanceof FormData && String(init.body.get('description') || '').trim().length >= 10
    ? {status: 201, body: {experimental: true, request: {created: '2026-10-16T10:00:00Z', answered: null, email: false, supported: null, described: true,
      images: ['front', 'back', 'error', 'other'].filter(slot => init.body.get(slot))}}}
    : {status: 422, body: {code: 'setup-request-invalid'}})],
  ['GET', path => supportPath(path, '/support-request'), (options, init, path) => ({status: 200,
    body: {experimental: true, request: (options.requests || {})[path.split('/')[3]] || null}})],
  ['GET', path => supportPath(path, '/support'), (options, init, path) => ({status: 200, body: {experimental: true, consent: SUPPORT.consent, forum: SUPPORT.forum,
    link: path.includes('?code=') ? {expires: SUPPORT.link.expires, images: 0, notes: 0} : null, post: path.includes('?code=') ? SUPPORT.post : null}})],
  ['POST', path => supportPath(path, '/support'), (options, init) => (JSON.parse(init.body).consent === SUPPORT.consent.version
    ? {status: 201, body: {experimental: true, support: SUPPORT.link, post: SUPPORT.post, forum: SUPPORT.forum}}
    : {status: 422, body: {code: 'setup-consent-required'}})],
  ['POST', path => supportPath(path, '/support/images'), (options, init) => (init.body.get('consent') === SUPPORT.consent.version
    ? {status: 200, body: {experimental: true, images: [{sha256: 'cd'.repeat(32), w: 64, h: 64}]}} : {status: 422, body: {code: 'setup-consent-required'}})],
  ['POST', path => supportPath(path, '/support/notes'), () => ({status: 204, body: null})],
  ['DELETE', () => true, o => (o.deleteFails ? {status: 503, body: {}} : {status: 204, body: null})],
];

// down: true (nothing answers), 'later' (only the health check does); busy: seconds of 429; deleteFails; refuse (a screen report);
// The candidate a /candidates request gets: the next of `options.candidates`, or with `stay` and no attempt the one it got before.
function servedCandidate(options, body) {
  const list = options.candidates || [{board: 'esp32-4848s040c', line: BOARDS_FIXTURE.lines['esp32-4848s040c'].setup, why: 'pins match the bench sample', source: 'verified'}];
  options.served = options.served || 0;
  if (body.stay && options.served && !(body.attempts || []).length) return list[options.served - 1];
  return list[options.served++];
}

// candidates: the ordered list /candidates serves one by one (then none; `stay` without an attempt serves the same again); steps: the
// `step` each answer names in turn (then confirm the candidate); nextStep: its next_step; suggestions, ai, aiReason: its words-only cards and AI verdict;
// expires: when the first phone link of a new session runs out.
function fakeService(opts = {}) {
  return async (url, init) => {
    const p = url.slice(url.indexOf('/', 8)), health = p === '/v1/health';
    if (opts.down && !(opts.down === 'later' && health)) throw new TypeError('Failed to fetch');
    if (opts.busy && !health) return {status: 429, headers: {'retry-after': String(opts.busy)}, body: {code: 'setup-rate-limited'}};
    const r = ROUTES.find(([m, test]) => m === init.method && test(p));
    return r ? r[2](opts, init, p) : {status: 404, body: {}};
  };
}

// The board service of lumilang-fleet-api's contract/boards.md over a trimmed copy of its catalogue: GET /v1/boards
// (q, limit, cursor) lists cards without a setup line; POST /v1/boards/{id}/setup answers one line. `opts.cards`,
// `opts.lines` replace the fixture; the returned handler's `state` (down, status, delay) can change between calls.
const BOARDS_FIXTURE = JSON.parse(fs.readFileSync(path.join(ROOT, 'tools', 'testdata', 'boards-api.json'), 'utf8'));
// A card as the index carries it: no confirmations, and of its attribution only the source.
const INDEX_KEYS = ['id', 'name', 'maker', 'chip', 'controller', 'bus', 'w', 'h', 'inch', 'shape', 'touch', 'tier', 'status', 'reason', 'borrowed', 'installs_as'];   // borrowed: HW-162; installs_as: WEB-118
const indexCard = card => Object.assign(Object.fromEntries(INDEX_KEYS.map(key => [key, card[key]])), {attribution: {source: (card.attribution || {}).source || null}});
const cardText = card => [card.name, card.id, card.maker, card.chip, card.controller, card.bus, card.w + 'x' + card.h, card.inch].join(' ').toLowerCase();
function boardsPage(hits, url) {
  const limit = Math.min(50, Number(url.searchParams.get('limit')) || 50), from = Number(url.searchParams.get('cursor')) || 0;
  const next = from + limit < hits.length ? String(from + limit) : null;
  return {status: 200, body: {experimental: true, total: hits.length, next, boards: hits.slice(from, from + limit)}};
}
function boardsList(cards, url) {
  const words = String(url.searchParams.get('q') || '').toLowerCase().split(' ').filter(Boolean);
  return boardsPage(cards.filter(card => words.every(word => cardText(card).includes(word))), url);
}
function boardsSetup(cards, lines, id) {
  if (!cards.some(card => card.id === id)) return {status: 404, body: {code: 'setup-not-found', what: 'board'}};
  if (!lines[id]) return {status: 404, body: {code: 'setup-not-found', what: 'setup'}};
  return {status: 200, body: {experimental: true, board: id, setup: lines[id].setup, source: lines[id].source}};
}
// The service's session rule (SRV-38): a named session needs its Bearer, else the pick opens one and answers it.
function boardsSetupIn(handler, cards, lines, id, request) {
  const given = JSON.parse(request.body || '{}').session, key = (request.headers.authorization || '').replace('Bearer ', '');
  const known = given && handler.sessions.find(entry => entry.id === given);
  if (given && !(known && known.key === key)) return {status: 401, body: {code: 'setup-key-invalid'}};
  const answer = boardsSetup(cards, lines, id);
  if (answer.status !== 200 || given) return answer;
  const opened = {id: 'pick' + (handler.sessions.length + 1), key: 'key' + (handler.sessions.length + 1)};
  handler.sessions.push(opened);
  return {status: 200, body: Object.assign({}, answer.body, {session: opened})};
}
function fakeBoards(options = {}, clock = null) {
  const cards = options.cards || BOARDS_FIXTURE.boards, lines = options.lines || BOARDS_FIXTURE.lines;
  const handler = async (route, request) => {
    if (handler.state.delay && clock) await new Promise(resolve => clock.setTimeout(resolve, handler.state.delay));
    if (handler.state.down) throw new TypeError('Failed to fetch');
    if (handler.state.status) return {status: handler.state.status, body: {code: 'setup-rate-limited'}};
    const url = new URL('http://x' + route), found = new RegExp('^/v1/boards/([^/]+)/setup$').exec(url.pathname);
    if (found && request.method === 'POST') return boardsSetupIn(handler, cards, lines, decodeURIComponent(found[1]), request);
    if (url.pathname !== '/v1/boards' || request.method !== 'GET') return {status: 404, body: {}};
    // The whole index in one answer, tagged by its content (lumilang-fleet-api contract/boards.md `fields=index`).
    if (url.searchParams.get('fields') === 'index') return {status: 200, headers: {etag: '"' + cards.length + '-' + cardText(cards[0] || {}).length + '"'},
      body: {experimental: true, total: cards.length, next: null, boards: cards.map(indexCard)}};
    return boardsList(cards, url);
  };
  handler.sessions = options.sessions || [];   // every session a pick opened or the identify run brought
  handler.state = Object.assign({down: false, status: 0}, options.state);
  return handler;
}

async function fpSession(o = {}) {
  const P = loadPage(Object.assign({probe: {mode: 'boot-report', fp: o.fp, rom: o.rom, hello: o.hello === undefined ? HELLO : o.hello, helloSilent: o.helloSilent,
                                            steps: o.steps},
                                    env: Object.assign({BFP_LIBRARY: LIBRARY, DF_SETUP_API: API}, o.identify ? {} : {debug: true}, o.env),
                                    service: o.svc === null ? undefined : (o.svc || fakeService())}, o.page || {}));
  await P.ready;
  await new Promise(resolve => setImmediate(resolve));
  await P.clock.advance(60);
  if (o.identify) await openDetect(P);
  if (o.before) await o.before(P);   // what the person does first, with the page up
  // Start detection connects, and a probe that answers `hello` is used as it is; without Identify, the debug view's connect.
  if (o.identify) P.click('fpIdentify');
  else await P.attach();
  await P.clock.advance(2000);
  if (o.rom) P.sim.raw(o.rom);   // a reset's ROM banner, as the page sees it when it holds the port across the reset
  await waitAgreeing(P, o.wait || (o.identify ? 16000 : 3000), o.agree === undefined ? o.steps : o.agree);
  return P;
}
// The safety card, once Start detection is on it: it appears when GET /v1/health answers, which against a real service takes real time.
async function openDetect(page) {
  page.click('detectOpen');
  for (let tries = 0; tries < 100 && !page.choice().includes('id="fpIdentify"'); tries++) {
    await new Promise(resolve => setTimeout(resolve, 20));
    await page.clock.advance(1);
  }
}
// The wait, with a person who agrees to try every candidate the probe would drive (default when `steps` run; `agree: false` leaves the card standing).
async function waitAgreeing(page, wait, agree) {
  for (let spent = 0; agree && spent < wait; spent += 100) {
    await page.clock.advance(100);
    if (page.step().includes('id="fpTry"')) page.click('fpTry');
  }
  if (!agree) await page.clock.advance(wait);
}
fpSession.service = fakeService;
fpSession.forward = base => async (url, init) => {
  for (let attempt = 0; ; attempt++) {
    // A connection DEV resets before answering is sent again, twice at most; the third error is the page's.
    const reply = await fetch(base + url.slice(url.indexOf('/', 8)), init).catch(async error => {
      if (attempt >= 2) throw error;
      await new Promise(done => setTimeout(done, 2000 * (attempt + 1)));
      return null;
    });
    if (!reply) continue;
    const retryAfter = Number(reply.headers.get('retry-after')) || 10 * (attempt + 1);
    // A shared API's brief rate limit is not its answer to the page: wait up to a minute, three times; a longer one is answered.
    if (reply.status === 429 && attempt < 3 && retryAfter <= 60) {
      await new Promise(done => setTimeout(done, 1000 * retryAfter));
      continue;
    }
    return {status: reply.status, body: reply.status === 204 ? null : await reply.json().catch(() => null)};
  }
};
fpSession.oneGo = async o => {
  const P = await fpSession(Object.assign({page: {builds: [{name: 'panel-esp32s3'}, 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin']}}, o));
  await fpAccept(P);
  if (o.shareOff) P.$('shareOff').checked = true;   // an NVS image is written only for a row that exists, and this is the one a test can ask for
  await P.clock.advance(10);
  P.sim.mode = 'panel';
  const written = await P.install('new');
  P.nvs = Buffer.from(written.files.get(written.addresses[written.addresses.length - 1]));   // the NVS image is the last part
  P.sim.say({t: 'panel', mac: P.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'esp32-4848s040c', wifi: false});
  await confirmOnGlass(P, o.verdict, o.ssid ? 'wait' : 'skip');
  if (!o.ssid) return P;
  P.$('wifiSsid').value = o.ssid;
  P.$('wifiPass').value = o.pass || '';
  P.click('wifiSend');
  await P.clock.advance(50);
  P.sim.say({t: 'setup', stored: true, wifi: o.ssid, note: 'saved'});
  await P.clock.advance(50);
  P.sim.say({t: 'panel', mac: P.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'esp32-4848s040c', wifi: true});
  await P.clock.advance(200);
  return P;
};

// HW-73: the restarted panel asks its glass, and a person keeps the setup ({state: 'reverted', ...} to refuse it).
// WEB-57: a kept setup is followed by the Wi-Fi step, the one place the network is asked; `wifi: 'wait'` leaves it standing, else the person skips it.
async function confirmOnGlass(page, verdict = {state: 'kept', input: 'touch'}, wifi = 'skip') {
  await page.clock.advance(200);
  if (verdict === null) await page.clock.advance(26000);   // the page's own 25 s end
  else {
    page.sim.say({t: 'confirm', state: 'asking', input: verdict.input || 'touch', seconds: 30, target_px: 74});
    await page.clock.advance(100);
    page.sim.say(Object.assign({t: 'confirm'}, verdict));
    await page.clock.advance(200);
  }
  if (wifi === 'skip' && (verdict === null || verdict.state === 'kept') && page.$('wifiStepHost').innerHTML.includes('id="wifiSkip"')) {
    page.click('wifiSkip');
    await page.clock.advance(200);
  }
}

// The loop's happy path: the service's step is the board-settings test of its candidate; install it.
async function fpAccept(P) {
  P.click('fpUse');
  await P.clock.advance(10);
}

async function fpFinish(page, verdict) {   // namecheck: ok called from four test files; renaming it is its own pass
  // Without a candidate on screen the person chooses the board from the list, and installs from its card.
  if (!page.$('boardPick').innerHTML) page.$('boardList').querySelectorAll('[data-pick]').find(x => x.dataset.pick === 'esp32-4848s040c').click();
  page.sim.mode = 'panel';
  await page.install('panel');
  const mac = page.sim.mac;   // the same chip the probe ran on
  page.sim.say({t: 'panel', mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'none', id: 'x', panel: '480x480'});
  await page.clock.advance(50);
  pressSend(page);
  await page.clock.advance(6000);
  page.sim.say({t: 'setup', stored: true, mac, note: 'stored'});
  await page.clock.advance(50);
  page.sim.say({t: 'panel', mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'x', panel: '480x480'});
  await confirmOnGlass(page, verdict);
  return (page.sim.sent.find(line => line.startsWith('proof ')) || '').split(' ');
}

// The probe's side of the service's step verbs (WEB-34) for a ProbeSim: each prints its record; `lamp` and `draw` first
// print the map's `panel` record (with `up`) and ask; `refuse` names the verbs it refuses with an `err`.
// `touch`: the record each `touch` console line answers, by its try (0 first); the default passes on four hits.
const TOUCH_PASSED = {t: 'touch', bus: 'spi', outcome: 'passed', cause: null, cs: 33, hits: ['top-left', 'top-right', 'bottom-left', 'bottom-right'].map((id, index) => ({id, hit: true, x: index % 2 ? 216 : 24, y: index < 2 ? 24 : 296, raw_x: 500, raw_y: 600}))};
function probeSteps(refuse = [], touch = () => TOUCH_PASSED) {
  let touches = 0;
  return (text, sim) => {
    const verb = text.startsWith('lamp map') ? 'lamp map' : text.split(' ')[0], words = text.split(' ');
    if (refuse.includes(verb)) { sim.say({t: 'err', msg: verb + ' refused'}); return true; }
    if (verb === 'lamp' || verb === 'draw' || verb === 'touch') sim.say({t: 'panel', board: 'map', up: true});
    if (verb === 'i2cscan') sim.say({t: 'i2cscan', sda: +words[1], scl: +words[2], outcome: 'ok', confirmed: {}, acked_only: []});
    else if (verb === 'lamp map') sim.say({t: 'lamp_map', ready: true});
    else if (verb === 'touch') { const record = touch(touches++); if (record) sim.say(record); }   // null: the probe is still waiting for a finger
    else if (verb === 'lamp') {   // HW-108: a blinking step offers steady and again, and again asks afresh
      const options = /blink=\d+$/.test(text) ? ['lit', 'dark', 'steady', 'again'] : ['lit', 'dark'];
      const put = () => sim.ask('lamp.lit', 'Is it lit?', options, value => (value === 'again' ? put() : sim.say({t: 'lamp', asked: '', white: true, answer: value})));
      put();
    }
    else if (verb === 'draw' && words[1] === 'describe') sim.ask('draw.describe', 'Describe what you see, in your own words - short is fine.', [], value => sim.say({t: 'draw', pattern: 'describe', drawn: true, answer: value}));
    else if (verb === 'draw') {   // HW-111: the options are the contract's
      const id = 'draw.' + words[1];
      sim.ask(id, 'Four bars were drawn. What colours do you see?', DRAW_OPTIONS[id] || ['rgbw', 'bgrw'], value => sim.say({t: 'draw', pattern: words[1], drawn: true, answer: value}));
    }
    else if (['step', 'touchrst', 'expander', 'rail'].includes(verb)) sim.say({t: {step: 'step', touchrst: 'touch_reset', expander: 'expander_step', rail: 'rail'}[verb], group: 'test'});
    else return false;
    return true;
  };
}

// loadPage, then wait for what the page asks of the board service on load (the list arrives in the next turns).
async function loadSettled(opts) {
  const P = loadPage(opts);
  await P.ready;
  await new Promise(resolve => setImmediate(resolve));
  return P;
}

// A page detection runs on: the identify service answers, so the detect panel offers Start detection (WEB-35).
function detectPage(options = {}) {
  return loadSettled(Object.assign({service: fakeService()}, options, {env: Object.assign({BFP_LIBRARY: LIBRARY, DF_SETUP_API: API}, options.env)}));
}

// What an install leaves of the board's old data: a whole-chip erase, or (WEB-39) every data partition no part covers written blank.
// The page appends the blanks after every part (a published part may itself be blank, an otadata), so they are the write's blank tail.
const isBlank = data => data.length > 0 && data.every(byte => byte === 0xff);
function blankAddresses(write) {
  const files = [...write.files];
  let first = files.length;
  while (first > 0 && isBlank(files[first - 1][1])) first--;
  return files.slice(first).map(([address]) => address);
}
const wiped = write => !!write && (write.eraseAll === true || blankAddresses(write).length > 0);
module.exports = {wiped, blankAddresses, cardsShown, textsShown, csvTable, partsTable, standInParts, standInImage, MERGED_BUILDS, loadSettled, detectPage, openDetect, fakeBoards, BOARDS_FIXTURE, loadPage, ProbeSim, FakePort, makeClock, generatePage, fpSession, fpFinish, fpAccept, confirmOnGlass, probeSteps, TOUCH_PASSED, API, BUILD, HELLO, CONSENT, SUPPORT};
