// @req WEB-56
// The debug build's inspector: one timeline of everything the flashing page does, masked before it is stored.
// mksite.py splices this file in only with --debug; the published page never holds it.

const INSPECTOR_LIMIT = 5000, INSPECTOR_VIEW_ROWS = 400, INSPECTOR_TEXT_MAX = 4000;
const INSPECTOR_SOURCES = ['rx', 'tx', 'flasher', 'state', 'api', 'timer', 'error'];
const INSPECTOR_LEVELS = ['info', 'warn', 'error'];
const INSPECTOR_STORE_KEY = 'LumiLang:inspector-open';
const INSPECTOR_STATE_NAMES = ['page', 'owner', 'link', 'flash', 'probe'];

// Order matters: an Authorization value is taken whole before the generic key rule sees it.
const INSPECTOR_MASKS = [
  [/(authorization["']?\s*[:=]\s*"?)(?:(?:bearer|basic)\s+)?[^\s",}]+/gi, '$1***'],
  [/\beyJ[\w-]{8,}\.[\w-]{8,}\.[\w-]*/g, '***'],
  [/\bbearer\s+[\w.~+/=-]+/gi, 'Bearer ***'],
  [/(\b(?:pass(?:word|wd|phrase)?|psk|token|secret|api[_-]?key)\b\\?["']?\s*[:=]\s*)(\\?"[^"\\]*\\?"|'[^']*'|[^\s&,}"'\\]+)/gi,
    (_all, key, value) => { const quote = value.startsWith('\\"') ? '\\"' : /^["']/.test(value) ? value[0] : ''; return key + quote + '***' + quote; }],
  [/\b[0-9a-f]{2}(?:[:-][0-9a-f]{2}){5}\b/gi, '[mac]'],
  [/\b(?:\d{1,3}\.){3}\d{1,3}\b/g, '[ip]'],
];

function inspectorMask(text) {
  return INSPECTOR_MASKS.reduce((masked, [pattern, replacement]) => masked.replace(pattern, replacement), String(text));
}

function inspectorEscape(text) {
  return String(text).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
}

function inspectorParse(text) {
  try { const value = JSON.parse(text); return value && typeof value === 'object' ? value : null; } catch (error) { return null; }
}

function inspectorLevel(source, kind, text) {
  if (source === 'error') return 'error';
  if (source === 'api') {
    const status = Number((/"status":(\d+)/.exec(text) || [])[1] || 0);
    return kind === 'error' || status >= 500 ? 'error' : status >= 400 ? 'warn' : 'info';
  }
  if (source === 'rx') { const record = inspectorParse(text); return record && (record.t === 'err' || record.t === 'warn') ? 'warn' : 'info'; }
  if (source === 'tx') return 'info';
  return /\b(fail\w*|error|timed? ?out|lost|gone|gave up|refus\w*|interrupted)\b/i.test(text) ? 'warn' : 'info';
}

// environment: now(), doc, win, store (sessionStorage), setTimeout, copy(text), download(name, text, type), limit (tests).
function makeInspector(environment) {
  const limit = environment.limit || INSPECTOR_LIMIT, started = environment.now();
  const entries = [], states = {};
  const filter = {sources: new Set(INSPECTOR_SOURCES), level: 'info', text: ''};
  let counter = 0, lastAt = started, selected = null, paused = false, open = false, dock = null, renderTimer = null, renderedAt = 0;

  function remember(value) { try { environment.store.setItem(INSPECTOR_STORE_KEY, value ? '1' : '0'); } catch (error) { /* storage blocked */ } }
  function remembered() { try { return environment.store.getItem(INSPECTOR_STORE_KEY) === '1'; } catch (error) { return false; } }

  function textOf(data) {
    if (typeof data === 'string') return data;
    try { return JSON.stringify(data); } catch (error) { return String(data); }
  }

  function event(source, kind, data) {
    const at = environment.now(), text = inspectorMask(textOf(data)).slice(0, INSPECTOR_TEXT_MAX);
    const entry = {id: ++counter, at: at - started, delta: at - lastAt, source, kind, level: inspectorLevel(source, kind, text), text};
    lastAt = at;
    entries.push(entry);
    if (entries.length > limit) entries.splice(0, entries.length - limit);
    if (source === 'state') states[kind] = text;
    if (source === 'rx') {
      const record = inspectorParse(text);
      if (record && record.t === 'hello') states.probe = [record.fwk, record.build].filter(Boolean).join(' ') || 'hello';
    }
    schedule();
    return entry;
  }

  // The same entry once the reply body is in: merged into the masked record, never from the raw one.
  function amend(entry, extra) {
    const record = inspectorParse(entry.text) || {};
    entry.text = inspectorMask(textOf(Object.assign(record, extra))).slice(0, INSPECTOR_TEXT_MAX);
    schedule();
  }

  function wrapFetch(native) {
    return async function (url, init) {
      const request = init || {}, began = environment.now(), path = String(url).replace(/^https?:\/\/[^/]+/, '');
      const sent = {method: request.method || 'GET', path, request: {headers: request.headers, body: typeof request.body === 'string' ? inspectorParse(request.body) || request.body : request.body ? '[' + typeof request.body + ']' : undefined}};
      let reply;
      try { reply = await native(url, init); } catch (error) {
        event('api', 'error', Object.assign(sent, {error: String(error && error.message || error), ms: environment.now() - began}));
        throw error;
      }
      const entry = event('api', 'call', Object.assign(sent, {status: reply.status, ms: environment.now() - began}));
      // Only a small text reply is read: a firmware part must not be copied.
      const type = reply.headers && reply.headers.get ? reply.headers.get('content-type') || '' : '';
      if (reply.clone && (type.includes('json') || type.includes('text'))) reply.clone().text().then(body => amend(entry, {response: body.slice(0, 2000)}), () => {});
      return reply;
    };
  }

  const visible = () => {
    const needle = filter.text.toLowerCase(), floor = INSPECTOR_LEVELS.indexOf(filter.level);
    return entries.filter(entry => filter.sources.has(entry.source) && INSPECTOR_LEVELS.indexOf(entry.level) >= floor &&
      (!needle || (entry.source + ' ' + entry.kind + ' ' + entry.text).toLowerCase().includes(needle)));
  };

  // The .log line follows the debug log the harness records: "+ms line", a sent line behind "> ", other sources in brackets.
  function logLine(entry) {
    const body = entry.source === 'rx' ? entry.text : entry.source === 'tx' ? '> ' + entry.text : '[' + entry.source + ' ' + entry.kind + '] ' + entry.text;
    return '+' + entry.at + ' ' + body;
  }
  const logText = () => visible().map(logLine).join('\n') + '\n';
  const jsonLinesText = () => visible().map(entry => JSON.stringify({i: entry.id, t: entry.at, dt: entry.delta, src: entry.source, kind: entry.kind, level: entry.level, text: entry.text})).join('\n') + '\n';

  function detail(id) {
    const entry = entries.find(candidate => candidate.id === id);
    if (!entry) return '';
    const record = inspectorParse(entry.text);
    const bytes = Array.from(new TextEncoder().encode(entry.text).slice(0, 256), byte => byte.toString(16).padStart(2, '0')).join(' ');
    return entry.text + (record ? '\n\n' + JSON.stringify(record, null, 2) : '') + '\n\nbytes (first 256, masked): ' + bytes;
  }

  function header() {
    return INSPECTOR_STATE_NAMES.map(name => name + ': ' + (states[name] || '-')).join('  ') + '  entries: ' + entries.length;
  }

  // --- the dock ----------------------------------------------------------
  const part = id => environment.doc.getElementById(id);
  const rowHtml = entry => '<div class="dbgRow" data-id="' + entry.id + '" data-source="' + entry.source + '" data-level="' + entry.level + '">' +
    '<span class="dbgT">+' + entry.at + '</span><span class="dbgD">+' + entry.delta + '</span><span class="dbgS">' + entry.source + '</span>' +
    '<span class="dbgK">' + inspectorEscape(entry.kind) + '</span><span class="dbgX">' + inspectorEscape(entry.text.slice(0, 600)) + '</span></div>';

  // @req WEB-93 - text selected in the dock is not redrawn away: the timeline waits until the selection ends, and rows that did not change are not written.
  let late = false, drawn = '';
  const holding = () => {
    const selection = environment.doc.getSelection();
    return !!dock && !!selection && !selection.isCollapsed && dock.contains(selection.anchorNode);
  };
  function render() {
    renderTimer = null;
    renderedAt = environment.now();
    if (!dock) return;
    if (holding()) { late = true; return; }
    late = false;
    const shown = visible();
    part('dbgState').textContent = header();
    const rows = shown.slice(-INSPECTOR_VIEW_ROWS).map(rowHtml).join('');
    if (rows !== drawn) { part('dbgRows').innerHTML = rows; drawn = rows; }
    part('dbgCount').textContent = shown.length + ' of ' + entries.length + (shown.length > INSPECTOR_VIEW_ROWS ? ', last ' + INSPECTOR_VIEW_ROWS + ' drawn' : '');
    if (!paused) part('dbgRows').scrollTop = part('dbgRows').scrollHeight;
  }
  function schedule() {
    if (!dock || !open || renderTimer !== null) return;
    renderTimer = environment.setTimeout(render, Math.max(0, 100 - (environment.now() - renderedAt)));
  }

  function setOpen(on) {
    open = !!on;
    remember(open);
    if (!dock) return;
    dock.dataset.open = open ? '1' : '0';
    part('dbgToggle').textContent = open ? 'Hide' : 'Inspector';
    environment.doc.body.style.paddingBottom = open && dock.dataset.side === 'bottom' ? '45vh' : '';
    if (open) render();
  }
  function select(id) {
    selected = id;
    if (dock) part('dbgDetail').textContent = detail(id);
    return detail(id);
  }

  const STYLE = '#dbgDock{position:fixed;z-index:50;left:0;right:0;bottom:0;max-width:100vw;box-sizing:border-box;background:var(--surface-2,#1b1b1b);color:var(--ink-2,#ddd);' +
    'border-top:1px solid var(--line-2,#444);font:12px/1.35 "IBM Plex Mono",monospace;overflow:hidden}' +
    '#dbgDock[data-side="right"]{left:auto;top:0;width:420px;border-top:0;border-left:1px solid var(--line-2,#444)}' +
    '#dbgDock[data-open="0"]{left:auto;width:auto;top:auto;border:1px solid var(--line-2,#444)}#dbgDock[data-open="0"] .dbgBody,#dbgDock[data-open="0"] #dbgState,#dbgDock[data-open="0"] #dbgSide,#dbgDock[data-open="0"] b{display:none}' +
    '#dbgDock .dbgHead,#dbgDock .dbgBar{display:flex;flex-wrap:wrap;gap:6px;align-items:center;padding:4px 6px}' +
    '#dbgDock .dbgBody{display:flex;flex-direction:column;height:42vh}#dbgDock[data-side="right"] .dbgBody{height:calc(100vh - 30px)}' +
    '#dbgState{overflow-wrap:anywhere;min-width:0}#dbgSearch{min-width:0;width:9em}#dbgDock button,#dbgDock select,#dbgDock input{font:inherit;max-width:100%}' +
    '#dbgRows{flex:1;min-height:0;overflow:auto}.dbgRow{display:flex;flex-wrap:wrap;gap:0 6px;padding:1px 6px;cursor:pointer;border-bottom:1px solid rgba(128,128,128,.15)}' +
    '.dbgRow span{flex:none}.dbgRow .dbgX{flex:1;min-width:0;word-break:break-all;white-space:pre-wrap}.dbgRow:hover{background:rgba(128,128,128,.18)}' +
    '.dbgRow[data-level="warn"] .dbgX{color:#d1a24e}.dbgRow[data-level="error"] .dbgX{color:#e0473c}.dbgT{color:#8fc9a3}.dbgD{color:#888}' +
    '#dbgDetail{margin:0;max-height:30%;overflow:auto;white-space:pre-wrap;word-break:break-all;border-top:1px solid var(--line-2,#444);padding:4px 6px}' +
    '@media(max-width:700px){.dbgRow .dbgX{flex-basis:100%}#dbgDock[data-side="right"]{left:0;top:auto;width:auto;border-left:0;border-top:1px solid var(--line-2,#444)}' +
    '#dbgDock[data-side="right"] .dbgBody{height:42vh}}';

  function mount() {
    if (dock) return dock;
    dock = environment.doc.createElement('div');
    dock.id = 'dbgDock';
    dock.dataset.side = 'bottom';
    dock.dataset.open = '0';
    dock.innerHTML = '<style>' + STYLE + '</style><div class="dbgHead"><b>Inspector</b><span id="dbgState"></span>' +
      '<button id="dbgToggle" class="btn ghost" type="button">Inspector</button><button id="dbgSide" class="btn ghost" type="button">Dock side</button></div>' +
      '<div class="dbgBody"><div class="dbgBar">' +
      INSPECTOR_SOURCES.map(name => '<label><input type="checkbox" id="dbgSource_' + name + '" checked> ' + name + '</label>').join('') +
      '<select id="dbgLevel"><option value="info">all levels</option><option value="warn">warn+</option><option value="error">error</option></select>' +
      '<input id="dbgSearch" placeholder="search" autocomplete="off" spellcheck="false">' +
      '<label><input type="checkbox" id="dbgPause"> pause scroll</label><span id="dbgCount"></span></div>' +
      '<div class="dbgBar"><button id="dbgCopy" class="btn ghost" type="button">Copy visible</button><button id="dbgLog" class="btn ghost" type="button">Download .log</button>' +
      '<button id="dbgJsonl" class="btn ghost" type="button">Download .jsonl</button><button id="dbgClear" class="btn ghost" type="button">Clear</button></div>' +
      '<div id="dbgRows"></div><pre id="dbgDetail"></pre></div>';
    environment.doc.body.append(dock);
    part('dbgToggle').onclick = () => setOpen(!open);
    part('dbgSide').onclick = () => { dock.dataset.side = dock.dataset.side === 'bottom' ? 'right' : 'bottom'; setOpen(open); };
    for (const name of INSPECTOR_SOURCES) {
      part('dbgSource_' + name).onchange = () => { if (part('dbgSource_' + name).checked) filter.sources.add(name); else filter.sources.delete(name); render(); };
    }
    part('dbgLevel').onchange = () => { filter.level = part('dbgLevel').value; render(); };
    part('dbgSearch').oninput = () => { filter.text = part('dbgSearch').value; render(); };
    part('dbgPause').onchange = () => { paused = !!part('dbgPause').checked; };
    part('dbgCopy').onclick = () => environment.copy(logText());
    part('dbgLog').onclick = () => environment.download('display-fleet-session.log', logText(), 'text/plain');
    part('dbgJsonl').onclick = () => environment.download('display-fleet-session.jsonl', jsonLinesText(), 'application/x-ndjson');
    part('dbgClear').onclick = () => { entries.length = 0; selected = null; render(); };
    part('dbgRows').onclick = click => {
      let node = click && click.target;
      while (node && !(node.dataset && node.dataset.id)) node = node.parentNode;
      if (node) select(Number(node.dataset.id));
    };
    if (environment.win && environment.win.addEventListener) {
      environment.win.addEventListener('error', failure => event('error', 'exception', (failure.message || 'error') + (failure.filename ? ' at ' + failure.filename + ':' + failure.lineno : '')));
      environment.win.addEventListener('unhandledrejection', failure => event('error', 'rejection', String(failure.reason && (failure.reason.stack || failure.reason.message) || failure.reason)));
    }
    environment.doc.addEventListener('selectionchange', () => { if (late && !holding()) render(); });
    setOpen(remembered());
    return dock;
  }

  return {event, wrapFetch, mount, entries: () => entries.slice(), visible, setFilter: change => {
      if (change.sources) filter.sources = new Set(change.sources);
      if (change.level) filter.level = change.level;
      if (change.text !== undefined) filter.text = change.text;
      render();
    }, setPaused: on => { paused = !!on; }, setOpen, isOpen: () => open, select, selectedId: () => selected, detail, header, logText, jsonLinesText, render, clear: () => { entries.length = 0; render(); }};
}

if (typeof module !== 'undefined') module.exports = {makeInspector, inspectorMask, INSPECTOR_LIMIT};
