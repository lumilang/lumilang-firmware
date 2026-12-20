// @req WEB-28
// The identify queue: a record waits in IndexedDB under a client-made id until the service has taken it, so a lost response
// or a closed tab neither loses nor duplicates it. Inlined into FLOW_JS at __FQ_JS__; env.idb is indexedDB, env.rand fills random bytes.
// Without IndexedDB (a private window) the queue lives for the page's life only.

function makeFpQueue(env) {
  const STORE = 'queue', mem = new Map();
  let db = null;
  function open() {
    if (db) return Promise.resolve(db);
    return new Promise((ok, no) => {
      if (!env.idb) { no(new Error('no IndexedDB')); return; }
      const r = env.idb.open('df.fp', 1);
      r.onupgradeneeded = () => r.result.createObjectStore(STORE, {keyPath: 'client_id'});
      r.onsuccess = () => { db = r.result; ok(db); };
      r.onerror = () => no(r.error);
    });
  }
  const done = req => new Promise((ok, no) => { req.onsuccess = () => ok(req.result); req.onerror = () => no(req.error); });
  async function tx(mode, f) {
    const d = await open();
    return done(f(d.transaction(STORE, mode).objectStore(STORE)));
  }
  async function put(e) {
    mem.set(e.client_id, e);
    try { await tx('readwrite', s => s.put(e)); } catch (x) { /* the in-memory copy still retries */ }
  }
  async function del(id) {
    mem.delete(id);
    try { await tx('readwrite', s => s.delete(id)); } catch (x) { /* a stale row is delivered again as a repeat */ }
  }
  async function all() {
    try { for (const e of await tx('readonly', s => s.getAll())) mem.set(e.client_id, e); } catch (x) { /* memory only */ }
    return [...mem.values()];
  }

  const hex = u8 => [...u8].map(b => b.toString(16).padStart(2, '0')).join('');
  // A version 4 UUID.
  function uuid() {
    const b = env.rand(16);
    b[6] = (b[6] & 0x0f) | 0x40;
    b[8] = (b[8] & 0x3f) | 0x80;
    const h = hex(b);
    return [h.slice(0, 8), h.slice(8, 12), h.slice(12, 16), h.slice(16, 20), h.slice(20)].join('-');
  }
  // 128 random bits as 22 base64url characters: the session key the service stores only the sha256 of.
  function sessionKey() {
    return btoa(String.fromCharCode(...env.rand(16))).split('=')[0].split('+').join('-').split('/').join('_');
  }
  return {put, del, all, uuid, sessionKey};
}

// What the probe-level body carries: the console log (without a line the board echoes of what the page sent, or one shaped like
// a credential) and the typed events. `now` is the clock; nothing here is sent by itself.
const FP_LOG_MAX = 1000000, FP_DROPPED_VERBS = ['setup', 'wifi', 'mqtt', 'keep', 'ident'];   // namecheck: ok existing names; this line only adds verbs
// A key may close its quote before the colon: a JSON record names its secrets that way (WEB-93).
const FP_SECRET = new RegExp('(ssid|pass|password|passwd|psk|token|secret|bearer|authorization|api[_-]?key)["\']?\\s*[=:]|eyJ[\\w-]{8,}\\.[\\w-]{8,}\\.', 'i');   // namecheck: ok an existing name; this line only closes a quote
// A console line may leave the page unless it is a credential verb's or shaped like a credential (WEB-93: also what the report copies).
function consoleLineMayLeave(line) {
  const bare = line.trim().replace(new RegExp('^> *'), '');
  let t = null;
  if (bare.startsWith('{')) { try { t = JSON.parse(bare).t; } catch (e) { t = null; } }
  return !(FP_DROPPED_VERBS.includes(t) || FP_DROPPED_VERBS.includes(bare.split(' ')[0]) || FP_SECRET.test(line));
}

function makeFpLog(now, tap) {   // namecheck: ok an existing name; this line only adds the tap
  const L = {t0: null, lines: [], bytes: 0, dropped: 0, ev: []};
  function line(raw) {
    if (L.t0 === null) L.t0 = now();
    const text = '+' + (now() - L.t0) + ' ' + raw;
    if (!consoleLineMayLeave(raw) || L.bytes + text.length > FP_LOG_MAX) { L.dropped++; return; }
    L.lines.push(text);
    L.bytes += text.length + 1;
  }
  const seq = () => L.ev.filter(x => x.t === 'ask' || x.t === 'ans').length;
  return {line, lines: () => L.lines, seq, event: record => { L.ev.push(record); if (tap) tap(record.t, record); }, asked: question => L.ev.some(x => x.t === 'ask' && x.q === question),
          text: () => L.lines.join('\n'), events: () => L.ev.slice(), dropped: () => L.dropped};
}

// The record as the events' `rec` hashes it: keys in order, so the same record always has the same text.
function fpCanonical(v) {
  if (Array.isArray(v)) return v.map(fpCanonical);
  return v && typeof v === 'object' ? Object.fromEntries(Object.keys(v).sort().map(k => [k, fpCanonical(v[k])])) : v;
}

// @req WEB-93
// The text a person hands to whoever repairs the setting: what the page and the board said, with no address, login or typed secret.
const MAC_ADDRESS_PATTERN = new RegExp('\\b[0-9a-f]{2}([:-])(?:[0-9a-f]{2}\\1){4}[0-9a-f]{2}\\b', 'gi');
const SECRET_KEY_PATTERN = new RegExp('("(?:ssid|pass\\w*|psk|token|secret|claim|uri\\d?|serial\\w*|sn|uid|eui\\w*|mac)"\\s*:\\s*)("(?:[^"\\\\]|\\\\.)*"|[^,}\\s]+)', 'gi');
const SERIAL_NUMBER_PATTERN = new RegExp('\\b(serial(?: number)?|s/n)\\s*[:=#]\\s*\\S+', 'gi');
// @req WEB-102 - an IPv4 address, and a network name after the words the firmware and the Wi-Fi driver print before it.
const IP_ADDRESS_PATTERN = new RegExp('\\b(?:\\d{1,3}\\.){3}\\d{1,3}\\b', 'g');
const NETWORK_NAME_PATTERN = new RegExp('([EWIDV] \\(\\d+\\) [\\w.-]+: ?(?:joining|joined|credentials stored for|no credentials stored - join|connected with)) .*', 'g');
const maskedText = (text, secrets) => (secrets || []).filter(Boolean).reduce((masked, secret) => masked.split(secret).join('redacted'),
  String(text).replace(MAC_ADDRESS_PATTERN, 'redacted').replace(NETWORK_NAME_PATTERN, '$1 redacted').replace(IP_ADDRESS_PATTERN, 'redacted')
    .replace(SECRET_KEY_PATTERN, '$1"redacted"').replace(SERIAL_NUMBER_PATTERN, '$1 redacted'));
const macAddressEnd = mac => { const bytes = String(mac || '').match(new RegExp('[0-9a-f]{2}', 'gi')) || []; return bytes.length >= 6 ? bytes.slice(-3).join(':') : ''; };
const REPORT_LOG_LINES = 50;
// `facts` is plain data: `lines` are the board's console lines as the log kept them, `log` the page's own, already filtered by consoleLineMayLeave. Nothing here reads the page.
function detailsReportText(facts, secrets) {
  const records = facts.lines.map(line => { try { return JSON.parse(line.replace(new RegExp('^\\+\\d+ '), '')); } catch (notJson) { return null; } }).filter(record => record && consoleLineMayLeave(JSON.stringify(record)));
  const rows = (title, list) => [title].concat(list.length ? list.map(row => '  ' + row) : ['  none']);
  const seen = scan => Object.entries(scan.confirmed || {}).map(([address, name]) => address + (name ? ' (' + name + ')' : '')).concat((scan.acked_only || []).map(address => address + ' (no answer to a read)')).join(', ') || 'nothing';
  const text = [].concat(
    ['LumiLang flashing page: details report', 'page ' + (facts.page || 'local') + ', panel ' + (facts.panel || 'none') + ', channel ' + facts.channel,
      'manifests: ' + (facts.manifests.join(', ') || 'none'), 'chip ' + (facts.chip || 'unknown') + ', mac ending ' + (macAddressEnd(facts.mac) || 'unknown')],
    facts.evidence ? [facts.evidence] : [],
    rows('i2c scans:', records.filter(record => record.t === 'i2cscan').map(scan => 'sda ' + scan.sda + ' scl ' + scan.scl + ': ' + scan.outcome + ', seen ' + seen(scan))),
    rows('ranked candidates:', facts.ranked.map(row => row.n + '. ' + row.board + ' (' + row.source + ', after ' + row.step + ')' + (row.why ? ': ' + row.why : ''))),
    ['named: ' + (facts.named ? facts.named.board + ', ' + facts.named.how + (facts.named.source ? ', source ' + facts.named.source : '') : 'none')],
    rows('asked and answered:', facts.answers
      .concat(records.filter(record => record.t === 'ask').map(record => 'asked ' + record.id + ': ' + record.q))),
    rows('touch and screen:', records.filter(record => ['touch', 'test', 'screen', 'confirm'].includes(record.t))
      .map(record => record.t + ' ' + [record.outcome, record.state, record.cause, record.method].filter(Boolean).join(' '))),
    ['log, the last ' + REPORT_LOG_LINES + ' lines:'], facts.log.slice(-REPORT_LOG_LINES).map(line => '  ' + line));
  return maskedText(text.join('\n'), secrets);
}
