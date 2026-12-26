// @req WEB-37
// @req WEB-102
// The log of this visit, for a help request (inlined into the page with the serial code): every line the board printed, every
// line this page sent and every step it took, in order, kept in this tab's memory only. The log is complete: no line and no part
// of a line is left out. Only secret values are replaced, each by the same name wherever it stands (<password-1>, <host-1>):
// passwords, broker logins, tokens, keys, pairing codes and the server's address. Network names and the board's hardware id stay.
// The firmware prints no password itself; this is the second net, and the only one for another maker's firmware.
// Quotes are written \x22 and \x27 in the shapes: the complexity check reads a bare one as the start of a string.
const LOG_PASSWORD_WORD = /^(?:\w*passwo?r[dt]|\w*passwd|\w*passphrase|\w*kennwort|(?:w|b|wifi|wlan|mqtt|user|ap|sta|ota|web|api|db|my|x)?(?:pass|pwd?|psk)|passcode|presharedkey|psk\w?|pmk)$/;
const LOG_TOKEN_WORD = /^(?:\w*token|\w*secret|bearer|authorization|authorisation|\w*apikey|\w*(?:private|wpa\w?|wep|wifi|wlan|network|security|encryption|access|auth|signing|session|client|shared|ota|local|device|noise|aes|master|link)key|claim\w*|credentials?|otp|nonce)$/;
const LOG_LOGIN_WORD = /^(?:\w*user(?:name)?|\w*login|account|email|mail|clientid|cn)$/;
const LOG_HOST_WORD = /^(?:\w*ur[il]\d?|\w*host(?:name)?|\w*server\w*|\w*broker|gw|gateway|dns\d?|(?:local|remote|station|sta|ap|wifi|my)?ip|endpoint)$/;
const LOG_CODE_WORD = /^(?:digits|pairingcode|pin|pincode|code)$/;
// The kind of secret a field's name announces: `Wifi_Pass1`, `x-password` and `wpa key` are read alike; `low_pass` is a filter.
function logSecretKind(name) {
  const plain = String(name).toLowerCase().replace(/[\s_-]+/g, '').replace(/(?:\d+|\(.*)$/, '');
  if (LOG_PASSWORD_WORD.test(plain)) return 'password';
  if (LOG_TOKEN_WORD.test(plain)) return 'token';
  if (LOG_LOGIN_WORD.test(plain)) return 'login';
  return LOG_HOST_WORD.test(plain) ? 'host' : LOG_CODE_WORD.test(plain) ? 'code' : plain === 'key' ? 'key' : null;
}

// What such a field holds when it holds no secret: a state, a count, stars, the start of a sentence. A word of the second list is one only when
// nothing follows it: `password: main street 12` is a password. In quotes stands a value, and hardly any word is none.
const LOG_NO_SECRET = new RegExp('^(?:(?:missing|wrong|invalid|expired|required|stored|kept|saved|unknown|error|failed|failure|timeout|timed|(?:dis)?connect(?:ed|ing)|(?:un)?reachable|refused|rejected|accepted|retry\\w*|waiting|not|never|too|is|was|for|must|has|incorrect|correct|found|changed|updated|len|length|size|bytes)(?![\\w-]|\\.\\w)(?:[ ,.:].*)?'
  + '|(?:true|false|null|none|nil|no|yes|on|off|ok|up|down|set|unset|empty|valid|online|offline|started|stopped|ready|default|main|app|task|idle|system|panel|mqtt|esp32\\w*)[ ,.:;!]*'
  + '|\\d{1,3}(?: ?(?:to|-|\\.\\.) ?\\d{1,3})? (?:char|byte|digit|letter|sign)\\w*.*|\\*+|<[a-z]+-\\d+>|0x[0-9a-f]{1,4}|0\\.0\\.0\\.0|127\\.0\\.0\\.1|255\\.[\\d.]+|-?\\d{1,3}|[^\\p{L}\\d]*)$', 'iu');
const LOG_QUOTED_NONE = /^(?:true|false|null|none|unset|empty|\*+|<[a-z]+-\d+>|[^\p{L}\d]*)$/iu;
// What follows the bare word in a sentence about a password or a login, and is neither.
const LOG_SPOKEN_ON = new RegExp('^(?:page|field|form|length|len|size|prompt|dialog|screen|check|checked|hash|manager|protected|protection|entry|entered|input|mismatch|differs?|need(?:ed|s)|reset|request(?:ed)?|sent|received|given|used|change|expires?|from|in|on|of|to|and|or|as|by|at|with|the|a|an|this|that|its|it|are|were|be|been|will|can|cannot|may|if|when|while|until|before|after|again|then'
  + '|partition|task|event|action|button|interface|pressed|data|defined|space|mode|level|code|name|names|id|ids|agent|session|success\\w*|succeeded|here|now|only|count|list|created|deleted|verified|ended|filter|band|through|over|all|tests?|did|does|do|could|would|should|have|had|but|so|because|via|into|out|matches|matched|expected|exists?|loaded|written|read|ssid|password|passwd|pass|user|username|token|secret|key|login|host)$', 'i');
// The ends of names that stand for a server; an open list would take `main.cpp` and `wifi.sta` for one.
const LOG_DOMAIN = '(?:com|net|org|io|dev|app|cloud|info|biz|me|tv|xyz|online|site|tech|ai|home|lan|local|localdomain|internal|arpa|example|test|box|eu|de|at|ch|li|uk|fr|nl|be|it|es|pt|pl|cz|dk|se|no|fi|ru|ua|us|ca|au|nz|br|mx|in|jp|cn|tw|kr|ie|gr|hu|ro)';
const LOG_NAME = '(?:(?:wpa\\d?|wep|wi-?fi|wlan|api|network|security|encryption|private|secret|access|auth|pre-shared|shared|pairing|pin|user)[ _-])?[a-z][\\w-]{0,30}';
// The places a secret stands in a line of any firmware: the expression, whose groups `name` and `value` say what is found, and the
// kind where no name does. A value named once is taken out everywhere, in the lines before it too.
const LOG_SECRET_SHAPES = [
  [new RegExp('(?<value>\\b[a-z][a-z0-9+.-]{1,12}://(?:[^\\s\\x22]{0,200}@)?[^\\s\\x22\\x27<>,)@]+)', 'dgi'), 'address'],
  [new RegExp('\\b(?:bearer|basic)\\s+(?<value>[\\w+/=.-]{8,})', 'dgi'), 'token'],
  [new RegExp('(?<value>\\beyJ[\\w-]{8,}\\.[\\w-]{8,}(?:\\.[\\w-]*)?)', 'dg'), 'token'],
  [new RegExp('(?<![\\w.+-])(?<value>[\\w.+-]{1,64}@(?:[\\w-]{1,63}\\.){1,8}[a-z]{2,})', 'dgi'), 'login'],
  [new RegExp('(?<![\\w.]|version[ :=]{0,3}|ver[ :=]{1,2}|\\bv|\\b(?:fw|firmware|sdk|idf|build|release)[ :=]{1,2})(?<value>(?:(?:25[0-5]|2[0-4]\\d|1?\\d?\\d)\\.){3}(?:25[0-5]|2[0-4]\\d|1?\\d?\\d))(?![\\w]|\\.\\d)', 'dgi'), 'host'],
  [new RegExp('(?<![\\w:])(?=[0-9a-f:]{6})(?=[a-f:]*\\d)(?<value>(?:[0-9a-f]{1,4}:){7}[0-9a-f]{1,4}|(?:[0-9a-f]{1,4}:){1,6}(?::[0-9a-f]{1,4}){1,6}|(?:[0-9a-f]{1,4}:){2,7}:)(?![\\w:])', 'dgi'), 'host'],
  [new RegExp('(?<![\\w./+-])(?!(?:[\\w-]+\\.)*lumilang\\.ai\\b)(?<value>(?:[\\w-]{1,63}\\.){1,8}' + LOG_DOMAIN + ')(?![\\w-]|\\.\\w)', 'dgi'), 'host'],
  [new RegExp('(?<![\\w./+-])(?!(?:[\\w-]+\\.)*lumilang\\.ai\\b)(?<value>(?:[\\w-]{1,63}\\.){1,8}(?!(?:c|cc|cpp|h|hpp|inc|ino|py|js|ts|S|s)\\b)[a-z][\\w-]{1,20})(?=:[1-9]\\d{1,4}\\b)', 'dgi'), 'host'],
  [new RegExp('\\b(?:with|to|at|from|reach|host|server|broker)\\s+(?<value>[a-z][a-z0-9-]{2,62})(?=:\\d{2,5}\\b)', 'dgi'), 'host'],
  [new RegExp('(?<![\\w.:-])(?<value>[a-z][a-z0-9-]{2,62})(?=\\s(?:does not|did not|doesn.t|cannot be|could not be) resolved?\\b)', 'dgi'), 'host'],
  [new RegExp('\\bbegin\\(\\s*\\x22[^\\x22]*\\x22\\s*,\\s*\\x22(?<value>(?:[^\\x22\\\\]|\\\\.)+)', 'dgi'), 'password'],
  [new RegExp('\\bCWJAP\\w*=\\x22(?:[^\\x22\\\\]|\\\\.)*\\x22,\\x22(?<value>(?:[^\\x22\\\\]|\\\\.)+)', 'dgi'), 'password'],
  [new RegExp('\\bWIFI:(?=.{0,200}?;P:|P:)(?:.{0,200}?;)?P:(?<value>(?:[^;\\\\]|\\\\.)+)', 'dgi'), 'password'],
  [new RegExp('\\x22(?:ssid|ap)\\x22\\s*:\\s*\\x22(?:[^\\x22\\\\]|\\\\.)*\\x22.{0,120}?\\x22key\\x22\\s*:\\s*\\x22(?<value>(?:[^\\x22\\\\]|\\\\.)+)', 'dgi'), 'password'],
  [new RegExp('(?<!(?:exit|error|status|return|reason|response|http|fault|key|scan)\\s)\\bcode\\s+(?:is\\s+)?(?<value>\\d[\\d -]{2,10}\\d)\\b', 'dgi'), 'code'],
  // `name: value`, `name=value`, `name -> value`, quoted or not. An unquoted value ends before the next `name=`, a comma, a bracket
  // or the line's end: a password may hold spaces. It is only looked at, not taken: `app: password: value` names two fields.
  [new RegExp('(?<!\\w|\\w-)(?<!(?:exit|error|status|return|reason|response|http|fault|scan)\\s)(?<name>' + LOG_NAME + ')(?:\\s\\([^()]{0,40}\\))?\\\\{0,7}[\\x22\\x27]?\\s{0,12}(?:[:=]>?|->|-(?=\\s)|\\b(?:is|was)\\b|\\||(?=\\[\\s?[\\x22\\x27]))(?=\\s{0,40}(?:\\[|\\{(?![\\x22\\x27]))?(?:\\\\{1,7}\\x22(?<slashed>.{0,300}?)(?:\\\\{1,7}\\x22|$)|\\x22(?<quoted>(?:[^\\x22\\\\]|\\\\.)*)(?:\\x22|$)|' +
    '\\x27(?<single>[^\\x27]*)(?:\\x27|$)|(?<value>[^\\s\\x22\\x27{\\[](?:.{0,300}?\\S)??)(?=\\s+[\\w-]+\\s*[=:]|\\s\\(|[,;][\\s\\x22]|[\\x22\\x27})\\]]*\\s*$)))', 'dgi'), null],
  // `password value`, a console command's way. After the plain word only what looks like a password: a sentence goes on in words.
  [new RegExp('(?<!\\w|\\w-)(?<name>' + LOG_NAME + ')(?=\\s{1,12}(?:\\((?=[\\x22\\x27])|\\(\\s{1,3})?(?:[\\x22\\x27](?<cited>[^\\x22\\x27]{3,})|(?<spoken>[^\\s\\x22\\x27;]{3,})))', 'dgi'), null]];

// What a line must hold before an expression above is worth its time, in their order: a log has thousands of lines and few secrets.
const LOG_NAMES_NEAR = /pass|pwd?|psk|pmk|wort|token|secret|bearer|auth|key|claim|credential|otp|nonce|user|login|account|mail|clientid|\bcn\b|ur[il]|host|server|broker|gw|gateway|dns|ip|endpoint|digits|pin|code/i;
const LOG_NEAR = [/:\/\//, /bearer|basic/i, /eyJ/, /@/, /\d\.\d/, /:[0-9a-f]{0,4}:/i, /[\w-]\.[a-z]/i, /\.[a-z][\w-]*:\d/i, /[a-z0-9-]:\d\d/i, /resolve/i, /begin/i, /cwjap/i, /wifi:/i, /key/i, /code/i, LOG_NAMES_NEAR, LOG_NAMES_NEAR];

function makeSerialLog(now = () => new Date()) {
  const MOST = 200000, WORD = /^\p{L}+$/u, SIGN = /[\ue000-\uf8ff]/, lines = [], kinds = [], values = [], signs = new Map();
  let gone = 0, last = '', known = [];

  // One character per secret stands in while a line is worked on, so no rule finds anything in a value already taken out.
  const signOf = (kind, value) => {
    const id = kind + ' ' + value;
    if (!signs.has(id)) {
      kinds.push(kind);
      values.push(value);
      signs.set(id, String.fromCharCode(0xE000 + Math.min(kinds.length - 1, 0x18FF)));
    }
    return signs.get(id);
  };
  const atSign = sign => sign.charCodeAt(0) - 0xE000;
  // Every form a line may carry a secret in: as it is, percent-encoded as each of the usual writers does it, in JSON, in base64.
  function formsOf(value) {
    let plain = value, encoded = value;
    try { plain = decodeURIComponent(value); } catch (notEncoded) { /* as it is */ }
    try { encoded = encodeURIComponent(plain); } catch (halfLetter) { /* a letter cut in two has no encoded form */ }
    const strict = encoded.replace(/[!'()*]/g, sign => '%' + sign.charCodeAt(0).toString(16).toUpperCase());
    const small = text => text.replace(/%[0-9A-F]{2}/g, code => code.toLowerCase());
    const base64 = btoa(String.fromCharCode(...new TextEncoder().encode(plain)));
    return [value, plain, encoded, strict, small(encoded), small(strict), encoded.replace(/%20/g, '+'), strict.replace(/%20/g, '+'),
      JSON.stringify(plain).slice(1, -1), JSON.stringify(value).slice(1, -1), base64, base64.replace(/=+$/, '')];
  }
  const forms = new Map(), alone = new Set();   // every form of every secret taken out wherever it stands, to its sign; and those only as a word of their own
  const learn = (kind, value, whole, word) => {
    const text = typeof value === 'string' ? value.trim() : '';
    if (!kind || text.length < 3) return;
    if (kind === 'address') { addressParts(text).forEach(part => learn(part.kind, part.value)); return; }
    formsOf(text).forEach(form => { if (form.length < 3) return;
      if (!forms.has(form)) { forms.set(form, signOf(kind, whole || text)); if (word) alone.add(form); } else if (!word) alone.delete(form); });
  };
  // An address is its login, its password and its host, so each is found alone too.
  function addressParts(text) {
    const found = new RegExp('^(?:[a-z][a-z0-9+.-]*://)?(?:([^:@/\\s]*)(?::(\\S*))?@)?(\\[[0-9a-f:]+\\]|[^:/?#\\s@]+)', 'i').exec(text) || [];
    return [['login', found[1]], ['password', found[2]], ['host', found[3]]].filter(([, value]) => value && !LOG_NO_SECRET.test(value)).map(([kind, value]) => ({kind, value}));
  }

  // Whether what stands in a named field is a secret of its kind, or the technical word it looks like.
  const HOST = new RegExp('^(?:[\\w-]+(?:\\.[\\w-]+)+|\\[[0-9a-f:]+\\]|[a-z][a-z0-9-]{2,62})(?::\\d+)?(?:/\\S*)?$', 'i');
  function secretValue(kind, value, group, name) {
    const spoken = group === 'spoken' || group === 'cited';
    if (kind === 'code') return /^\d[\d -]{2,10}\d$/.test(value);
    if (kind === 'host') return !spoken && !LOG_NO_SECRET.test(value) && !/^[A-Z0-9_]+$/.test(value) && HOST.test(value);
    if (kind === 'key') return !spoken && /^(?=.*\d)(?=.*[a-z])[\w+/=.-]{8,}$/i.test(value) && !/^0x/i.test(value);
    if (/quoted|slashed|single|cited/.test(group)) return !LOG_QUOTED_NONE.test(value);
    if (kind === 'login' && LOG_SPOKEN_ON.test(value.split(/\s/)[0])) return false;
    return !LOG_NO_SECRET.test(value) && (!spoken || spokenSecret(kind, value, name));
  }
  // `password value`: a sentence about a password goes on in words that are listed; after `token` or `claims` any plain word is one.
  function spokenSecret(kind, value, name) {
    if (/[:=]$|^\d{1,3}$/.test(value) || /^cn$/i.test(name) || LOG_SPOKEN_ON.test(value.replace(/[.,!?)]+$/, ''))) return false;
    if (kind === 'login') return /^[\p{L}\d][\p{L}\d._@+-]*$/u.test(value) && !/^e?mail$/i.test(name);
    return kind === 'password' || /[^\p{L}.,!?)(-]/u.test(value) || /\p{Ll}\p{Lu}/u.test(value);
  }
  // Around a spoken word stand the sentence's own signs, its brackets too; and a server's port is no secret.
  function bareValue(kind, group, text) {
    if (group === 'spoken' && text[0] === '(') return {value: text.slice(1).replace(/\)[,.!?:]*$/, ''), skipped: 1};
    if (group === 'spoken') return {value: text.replace(/^([\p{L}\d_-]+)[,.!?)]+$/u, '$1').replace(/,$/, ''), skipped: 0};
    return {value: kind === 'host' ? text.replace(/^([^:]+):\d{1,5}(?:\/\S*)?$/, '$1') : text, skipped: 0};
  }
  // What one place in a line holds: its kind, its value and where that begins; or nothing, when it is no secret.
  const PLACES = ['value', 'slashed', 'quoted', 'single', 'cited', 'spoken'];
  function secretOf(match, fixed) {
    const group = PLACES.find(name => match.groups[name] !== undefined), kind = fixed || logSecretKind(match.groups.name);
    if (!kind) return null;
    const {value, skipped} = bareValue(kind, group, match.groups[group]), at = match.indices.groups[group][0] + skipped;
    if (/^[\ue000-\uf8ff](?:\s|$)/.test(value)) return null;
    const secret = fixed ? kind === 'address' || !LOG_NO_SECRET.test(value) : secretValue(kind, value, group, match.groups.name);
    return secret ? {kind: kind === 'key' ? 'token' : kind, value, at, named: group === 'spoken' && (skipped ? /^(?:\p{Ll}+|\d+)$/u : /^\p{Ll}+$/u).test(value)} : null;
  }
  // The secrets of one line: where each stands and its kind.
  const read = new Map();   // the lines read so far in one drawing: most are looked at twice and unchanged
  function found(line) {
    if (read.has(line)) return read.get(line);
    const spans = [];
    for (const [index, [shape, fixed]] of LOG_SECRET_SHAPES.entries()) {
      if (!LOG_NEAR[index].test(line)) continue;
      for (const match of line.matchAll(shape)) {
        const met = secretOf(match, fixed);
        if (!met) continue;
        const address = met.kind === 'address';
        (address ? addressParts(met.value) : [met]).forEach(part => {
          const at = met.at + (!address ? 0 : part.kind === 'host' ? met.value.lastIndexOf(part.value) : met.value.indexOf(part.value));
          spans.push({start: at, end: at + part.value.length, named: met.named, kind: part.kind, value: part.value.replace(/[\ue000-\uf8ff]/g, sign => values[atSign(sign)])});
        });
      }
    }
    read.set(line, spans);
    return spans;
  }
  // Taken out of every other line too. A short plain word only where it is a word of its own, and one that every firmware uses only where it was
  // named: `password: page` must not empty each line that says "page".
  const everywhere = value => value.length > 7 || !WORD.test(value) || /\p{Ll}\p{Lu}/u.test(value);
  const common = value => LOG_NO_SECRET.test(value) || LOG_SPOKEN_ON.test(value) || logSecretKind(value) !== null;
  function learnLine(line) {
    for (const span of found(line)) {
      if (span.named) continue;   // a plain word in a sentence may be the sentence's: taken out where it stands, and elsewhere once a field, quotes or the page name it
      if (!common(span.value)) learn(span.kind, span.value, undefined, !everywhere(span.value));
      const first = span.value.split(/\s/)[0];
      if (first !== span.value && first.length > 3 && everywhere(first) && !common(first)) learn(span.kind, first, span.value);
    }
  }

  function keep(from, text) {
    lines.push({at: now().toISOString().slice(11, 23), from, text: String(text)});
    if (lines.length > MOST) { lines.shift(); gone++; }
  }
  function received(line) { last = line; keep('<', line); }
  // The page's own steps. The line of the board it repeats, and its shortened copy of a line it sent, stand here already.
  function page(line) { if (line !== last && !String(line).startsWith('> ')) keep('#', line); }
  // What the page tells the person, once for each time it changes.
  let told = '';
  function step(message) { if (message !== told) { told = message; keep('#', message); } }
  // A line sent is kept whole; what its verb says is a login or a password is learned from its place.
  function sent(line) {
    const words = String(line).trim().split(' '), verb = words[0];
    words.forEach(word => { const at = word.indexOf('='); if (at > 0 && logSecretKind(word.slice(0, at)) === 'password') learn('password', word.slice(at + 1)); });
    if (verb === 'wifi' && words[1] !== 'scan') learn('password', words.slice(2).join(' '));
    if (verb === 'keep' && words[1] === 'secret') learn(logSecretKind(words[3]) || 'token', words.slice(4).join(' '));
    if (verb === 'keep' && words[1] === 'set') learn(words[3] === 'uri' ? 'address' : words[3] === 'id' ? 'login' : logSecretKind(words[3] || ''), words.slice(4).join(' '));
    keep('>', line);
  }

  // The secrets of a line, in every form, longest first. A line is looked up piece by piece in an index of how the forms begin and end:
  // a log of many lines and many tokens would else be read once for each pair.
  const SIZES = [12, 9, 6, 3], starts = new Map(SIZES.map(size => [size, new Map()])), index = {head: new Map(), tail: new Map()};
  const put = (map, key, entry) => { if (map.has(key)) map.get(key).push(entry); else map.set(key, [entry]); };
  const near = (line, map, size) => {
    const met = new Set();
    for (let at = 0; map.size && at + size <= line.length; at++) for (const entry of map.get(line.slice(at, at + size)) || []) met.add(entry);
    return [...met].sort((a, b) => b[0].length - a[0].length);
  };
  function wordsOut(line, form, sign) {
    let out = line;
    for (let at = out.indexOf(form); at >= 0; at = out.indexOf(form, at + 1)) if (edge(out[at - 1]) && edge(out[at + form.length])) out = out.slice(0, at) + sign + out.slice(at + form.length);
    return out;
  }
  const taken = line => SIZES.flatMap(size => near(line, starts.get(size), size)).reduce((rest, [form, sign]) => (alone.has(form) ? wordsOut(rest, form, sign) : rest.split(form).join(sign)), line);
  function sorted() {
    known = [...forms];
    [index.head, index.tail, ...starts.values()].forEach(map => map.clear());
    for (const entry of known) {
      const size = SIZES.find(most => entry[0].length >= most);
      put(starts.get(size), entry[0].slice(0, size), entry);
      if (entry[0].length > 5 && !alone.has(entry[0]) && /password|token/.test(kinds[atSign(entry[1])])) { put(index.head, entry[0].slice(0, 4), entry); put(index.tail, entry[0].slice(-4), entry); }
    }
  }
  const inPlace = line => {
    let out = line;
    // From the end, the longer of two that overlap: a login the password starts with goes with it.
    const spans = [...found(line)].sort((a, b) => b.end - a.end || a.start - b.start);
    let limit = Infinity;
    for (const span of spans) {
      if (span.end > limit) continue;
      out = out.slice(0, span.start) + signOf(span.kind, span.value) + out.slice(span.end);
      limit = span.start;
    }
    return out;
  };
  // A reset ends a line inside a password with no line end, and another task's line may stand between its halves: a piece that starts
  // or ends one is found at its other side. Letters alone are a piece only where the line is cut there: at its end, or before what a start prints;
  // `connecting` holds no piece of `connectme`.
  const edge = side => side === undefined || !/[\p{L}\d]/u.test(side);
  const CUT = /^(?:ESP-ROM|rst:|ets |[EWIDV] \(|\x1b|\[)/;
  function isPiece(line, piece, at, cut) {
    const end = at + piece.length, before = edge(line[at - 1]), after = edge(line[end]);
    if (cut === 'head' ? end === line.length && (before || !WORD.test(piece)) : at === 0 && (after || !WORD.test(piece))) return true;
    if (piece.length < 5 || !(cut === 'head' ? before : after)) return false;
    return !WORD.test(piece) || (cut === 'head' && CUT.test(line.slice(end)));
  }
  function pieceIn(line, form, most, cut) {
    for (let size = form.length; size > most; size--) {
      const piece = cut === 'head' ? form.slice(0, size) : form.slice(-size), at = cut === 'head' ? line.indexOf(piece) : line.lastIndexOf(piece);
      if (at < 0) continue;
      if (size === form.length || (!/\s/.test(cut === 'head' ? piece[size - 1] : piece[0]) && isPiece(line, piece, at, cut))) return {at, size};
    }
    return null;
  }
  // The longest piece of any form: a shorter one of another form would leave the rest standing, as would a name found inside it.
  function pieces(line) {
    let out = line;
    for (const cut of ['head', 'tail']) {
      let best = null;
      for (const [form, sign] of near(out, index[cut], 4)) {
        const piece = pieceIn(out, form, best ? best.size : 3, cut);
        if (piece) best = {...piece, sign};
      }
      if (best) out = out.slice(0, best.at) + best.sign + out.slice(best.at + best.size);
    }
    return out;
  }

  // The log as the person reads it and sends it. `typed`: [kind, value] of what stands in the page's fields now; `head`: what the
  // page knows about this visit, above the lines.
  function text(typed, head) {
    (typed || []).forEach(([kind, value]) => learn(kind, value));
    let coloured = false;
    const clean = line => line.replace(/\x1b\[[0-9;]*m/g, () => { coloured = true; return ''; }).replace(/[\x00-\x08\x0b-\x1f\x7f\ue000-\uf8ff]/g, '\ufffd');
    read.clear();
    sorted();
    const bare = lines.map(line => clean(line.text));
    bare.map(taken).forEach(learnLine);
    sorted();
    // Numbered as they are met, from the top.
    const named = new Map(), counts = {};
    const nameOf = sign => {
      const kind = kinds[atSign(sign)];
      if (!named.has(sign)) { counts[kind] = (counts[kind] || 0) + 1; named.set(sign, '<' + kind + '-' + counts[kind] + '>'); }
      return named.get(sign);
    };
    const shown = line => inPlace(taken(pieces(line))).replace(/[\ue000-\uf8ff]/g, nameOf);
    const notes = [gone && '[the first ' + gone + ' lines of this visit are no longer held]', coloured && '[the codes that colour a terminal are not shown]'].filter(Boolean);
    return (head ? String(head).split('\n').map(shown) : []).concat(notes, lines.map((line, index) => line.at + ' ' + line.from + ' ' + shown(bare[index]))).join('\n');
  }
  return {received, sent, page, step, learn, text, size: () => lines.length};
}
const SERIAL_LOG = makeSerialLog();
if (typeof module !== 'undefined') module.exports = {makeSerialLog};
