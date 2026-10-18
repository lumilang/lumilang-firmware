// @req WEB-24
// @req WEB-16
// @req HW-51
// @req HW-149
// An ESP-IDF NVS image (v2) laid out entry for entry as nvs_partition_gen.py does; tools/test_page.js holds it to that tool's bytes.

let nvsTable = null;
// zlib.crc32(data, 0xFFFFFFFF), which is what both the generator and the chip compute.
function nvsCrc32(b) {
  if (!nvsTable) {
    nvsTable = new Uint32Array(256);
    for (let n = 0; n < 256; n++) {
      let c = n;
      for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1;
      nvsTable[n] = c >>> 0;
    }
  }
  let c = 0;
  for (const x of b) c = nvsTable[(c ^ x) & 0xFF] ^ (c >>> 8);
  return (c ^ 0xFFFFFFFF) >>> 0;
}

// rows: [namespace, key, type, value], in the order nvs_partition_gen's CSV would list them.
function nvsImage(rows, size) {
  const PAGE = 4096, ENTRIES = 126;
  const TYPES = {u8: [0x01, 'setUint8'], u32: [0x04, 'setUint32'], i32: [0x14, 'setInt32'], string: [0x21]};
  if (size % PAGE || size < 3 * PAGE) throw new Error('NVS size must be whole pages, three at least');
  const out = new Uint8Array(size).fill(0xFF), enc = new TextEncoder(), nsIdx = new Map();
  let page = -1, used = ENTRIES;
  const open = () => {
    if (page >= 0) new DataView(out.buffer, page * PAGE).setUint32(0, 0xFFFFFFFC, true);   // FULL
    page++;
    if ((page + 1) * PAGE >= size) throw new Error('NVS image too small for its entries');
    const h = out.subarray(page * PAGE, page * PAGE + 32), v = new DataView(out.buffer, page * PAGE);
    v.setUint32(0, 0xFFFFFFFE, true);   // ACTIVE
    v.setUint32(4, page, true);
    h[8] = 0xFE;                        // version 2
    v.setUint32(28, nvsCrc32(h.subarray(4, 28)), true);
    used = 0;
  };
  const entry = (ns, type, span, key, fill) => {
    if (key.length > 15) throw new Error('NVS key longer than 15: ' + key);
    const e = out.subarray(page * PAGE + 64 + used * 32, page * PAGE + 96 + used * 32);
    e[0] = ns; e[1] = type; e[2] = span; e[3] = 0xFF;
    e.fill(0, 8, 24);
    e.set(enc.encode(key), 8);
    fill(new DataView(out.buffer, e.byteOffset));
    const c = new Uint8Array(28);
    c.set(e.subarray(0, 4)); c.set(e.subarray(8, 32), 4);
    new DataView(out.buffer, e.byteOffset).setUint32(4, nvsCrc32(c), true);
  };
  const mark = n => {
    for (let i = 0; i < n; i++, used++) out[page * PAGE + 32 + (used >> 2)] &= ~(1 << ((used & 3) * 2));
  };
  const put = (ns, key, type, value) => {
    const t = TYPES[type];
    if (!t) throw new Error('NVS type not supported here: ' + type);
    if (type !== 'string') {
      if (used >= ENTRIES) open();
      entry(ns, t[0], 1, key, v => v[t[1]](24, value, true));
      mark(1);
      return;
    }
    const data = enc.encode(value + '\0');
    if (data.length > 4000) throw new Error('NVS string longer than 4000 bytes: ' + key);
    const span = 1 + Math.ceil(data.length / 32);
    if (used + span >= ENTRIES) open();
    entry(ns, t[0], span, key, v => { v.setUint16(24, data.length, true); v.setUint32(28, nvsCrc32(data), true); });
    mark(1);
    out.set(data, page * PAGE + 64 + used * 32);
    mark(span - 1);
  };
  open();
  for (const [ns, key, type, value] of rows) {
    if (!nsIdx.has(ns)) {
      nsIdx.set(ns, nsIdx.size + 1);
      put(0, ns, 'u8', nsIdx.size);
    }
    put(nsIdx.get(ns), key, type, value);
  }
  return out;
}

const NVS_BUS = {spi: 1, i80: 2, rgb: 3, dsi: 4, qspi: 5};   // panel.h panel_bus_t
const NVS_SENDER_KEYS = ['mac', 'ssid', 'pass', 'share', 'fp'];   // panel_setup.c not_a_field(): the sender's, never stored as the configuration

// `len=N` led line: N counts the bytes after it, or the line arrived cut short (panel_setup.c length_kept).
function nvsUnsealed(line) {
  const seal = /^\s*len=(\d+)(?: |$)/.exec(line);
  if (!seal) return line;
  const rest = line.slice(seal[0].length);
  const got = new TextEncoder().encode(rest).length;
  if (got !== +seal[1]) throw new Error(`the setup line arrived cut short: len=${seal[1]}, ${got} bytes after it`);
  return rest;
}

// A setup line's fields as panel_setup.c reads them: first `key=` wins; a key the schema lacks is a named error.
function nvsSetupFields(line) {
  const fields = {}, known = new Set(SETUP_NVS.map(row => row.key));
  for (const word of nvsUnsealed(line).split(' ').filter(Boolean)) {
    const at = word.indexOf('='), key = word.slice(0, at);
    if (at > 0 && NVS_SENDER_KEYS.includes(key)) continue;
    if (at <= 0 || !known.has(key)) throw new Error('setup key "' + word.slice(0, at > 0 ? at : 24) + '" is not in setup_fields.json');
    if (!(key in fields)) fields[key] = word.slice(at + 1);
  }
  return fields;
}

function nvsNumber(text, key) {
  if (!/^-?(?:\d+|0[xX][0-9a-fA-F]+)$/.test(text)) throw new Error(`setup ${key}: "${text}" is not a number`);
  return /x/i.test(text) ? parseInt(text, 16) : parseInt(text, 10);
}

// A row's text when the line omits it: its default_from field's, else its own default.
function nvsDefault(row, fields) {
  if (!row.default_from) return row.default;
  return row.default_from in fields ? fields[row.default_from] : nvsDefault(SETUP_NVS.find(from => from.key === row.default_from), fields);
}

// A number kind's row, refused outside the row's range when the line states it.
function nvsNumberRows(row, text, given) {
  const value = nvsNumber(text, row.key);
  if (given && row.range && (value < row.range[0] || value > row.range[1])) throw new Error(`setup ${row.key}: ${value} is outside ${row.range[0]}..${row.range[1]}`);
  return [[row.nvs[0], 'i32', value]];
}

// A list's rows, short lists filled from the row's default; `rgb` is seven timings and a flags item whose low bits are the last four keys.
function nvsListRows(row, text) {
  const items = text.split(',').map(item => nvsNumber(item, row.key));
  if (items.length > row.count || (row.kind === 'rgb' && items.length !== row.count)) throw new Error(`setup ${row.key}: ${items.length} items, at most ${row.count}`);
  const fill = row.default.split(',').map(item => +item);
  const all = row.nvs.map((_, item) => items[item] ?? fill[item]);
  if (row.kind !== 'rgb') return row.nvs.map((key, item) => [key, 'i32', all[item]]);
  return [...row.nvs.slice(0, 7).map((key, item) => [key, 'i32', all[item]]), ...row.nvs.slice(7).map((key, bit) => [key, 'u8', (all[7] >> bit) & 1])];
}

// Each kind's rows as [nvs key, type, value]; the types are panel_config.c's, the keys and defaults the schema's.
const NVS_KIND_ROWS = {
  bool: (row, text) => [[row.nvs[0], 'u8', /^[1ty]/.test(text) ? 1 : 0]],
  bus: (row, text) => [[row.nvs[0], 'i32', NVS_BUS[text]]],
  int: nvsNumberRows, byte: nvsNumberRows, aspect: nvsNumberRows, rot: nvsNumberRows,
  list: nvsListRows, fit: nvsListRows, rgb: nvsListRows,
  power: (row, text) => [[row.nvs[0], 'string', nvsPower(text)]],
  holds: (row, text) => [[row.nvs[0], 'string', nvsHolds(text)]],
};

function nvsStringRows(row, text) {
  if (text.length >= row.size) throw new Error(`setup ${row.key}: longer than ${row.size - 1} characters`);
  return [[row.nvs[0], 'string', text]];
}

function nvsFieldRows(row, fields) {
  const given = row.key in fields, text = given ? fields[row.key] : nvsDefault(row, fields);
  if (given && row.words && !row.words.includes(text)) throw new Error(`setup ${row.key}: "${text}" is none of ${row.words.join(', ')}`);
  return (NVS_KIND_ROWS[row.kind] || nvsStringRows)(row, text, given);
}

// @req HW-83. board_io_power_parse()'s form, or "": the panel refuses any other at boot, so none is written.
function nvsPower(text = '') {
  const pairs = text.split(',').map(pair => /^([0-9]|[1-3][0-9]|4[0-8]):([01])$/.exec(pair));
  const gpios = pairs.map(pair => pair && pair[1]);
  return text && pairs.length <= 4 && pairs.every(Boolean) && new Set(gpios).size === gpios.length ? text : '';
}

// @req HW-67. board_io_expander_holds_parse()'s form, or "": the panel drops any other at boot, so none is written.
function nvsHolds(text = '') {
  const holds = text.split(',').map(hold => /^0[xX]([0-9a-fA-F]{2}):([0-9]|1[0-5]):([01])$/.exec(hold));
  const ok = holds.every(hold => hold && parseInt(hold[1], 16) >= 0x08 && parseInt(hold[1], 16) <= 0x77);
  const keys = holds.map(hold => hold && parseInt(hold[1], 16) + ':' + hold[2]);
  return text && holds.length <= 4 && ok && new Set(keys).size === keys.length ? text : '';
}

// What the door's `setup` verb would store for this line: every NVS key of the schema, in its order; `mac=` is the door's check.
function nvsPanelcfg(line) {
  const fields = nvsSetupFields(line), sig = (fields.sig || '').split(',').map(pin => +pin);
  if (!fields.id || !(nvsNumber(fields.w || '0', 'w') > 0) || !(nvsNumber(fields.h || '0', 'h') > 0) || (!(sig[0] >= 0) && fields.bus !== 'dsi')) {   // DSI: rst may be absent (HW-69)
    throw new Error('this setup line does not describe a panel');
  }
  const stated = 'epdopt' in fields;   // @req HW-46: only a board that declares a variant has the e-paper keys
  const rows = SETUP_NVS.filter(row => stated || (row.key !== 'epd' && row.key !== 'epdopt')).flatMap(row => nvsFieldRows(row, fields));
  return [...rows, ['src', 'string', 'page']].map(([key, type, value]) => ['panelcfg', key, type, value]);   // DEV-28: who wrote it
}

// The `wifi` namespace panel_wifi.c reads; a value its buffers cannot hold reads back as no Wi-Fi at all.
function nvsWifi(ssid, pass = '') {
  if (!ssid) return [];
  const bytes = s => new TextEncoder().encode(s).length;
  if (bytes(ssid) > 32 || bytes(pass) > 64) throw new Error('A Wi-Fi name is at most 32 bytes, a password at most 64.');
  return [['wifi', 'ssid', 'string', ssid], ['wifi', 'pass', 'string', pass]];
}

// The fingerprint state the panel's first boot reads (HW-51): `skipped` is the only value a page writes; absence is `none`.
function nvsFp(skip) {
  return skip ? [['fp', 'state', 'string', 'skipped']] : [];
}

// @req HW-73: the install is a proposal the glass confirms at the panel's first boot (screen_confirm.c's trial).
function nvsTrial() {
  return [['setuprvt', 'pend', 'u8', 1], ['setuprvt', 'boots', 'u8', 0], ['setuprvt', 'src', 'string', 'page']];
}

// @req WEB-30: the opt-out box ticked stops the panel's screen reports; unticked writes nothing (absent is sharing on).
function nvsShare(off) {
  return off ? [['prefs', 'share', 'u8', 0]] : [];
}

const NVS = {image: nvsImage, panelcfg: nvsPanelcfg, wifi: nvsWifi, fp: nvsFp, trial: nvsTrial, share: nvsShare, crc32: nvsCrc32};
if (typeof module !== 'undefined') module.exports = NVS;

// @req HW-149. The setup line's keys, with the NVS keys each stores: lumilang-tools' setup_fields.json, kept here by `python3 tools/boardnvs.py --sync-js` because the page inlines this file.
// BEGIN setup_fields
const SETUP_NVS = JSON.parse(`[
{"key":"id","kind":"str","size":32,"default":null,"nvs":["id"]},
{"key":"ctrl","kind":"str","size":24,"default":"unknown","nvs":["ctrl"]},
{"key":"bus","kind":"bus","words":["spi","rgb","qspi","dsi","i80"],"default":"i80","nvs":["bus"]},
{"key":"w","kind":"int","default":"0","nvs":["w"]},
{"key":"h","kind":"int","default":"0","nvs":["h"]},
{"key":"dw","kind":"int","default":"0","nvs":["dw"]},
{"key":"sig","kind":"list","count":8,"default":"-1,-1,-1,-1,-1,-1,-1,-1","nvs":["s0","s1","s2","s3","s4","s5","s6","s7"]},
{"key":"data","kind":"list","count":16,"default":"-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1","nvs":["d0","d1","d2","d3","d4","d5","d6","d7","d8","d9","d10","d11","d12","d13","d14","d15"]},
{"key":"bl_low","kind":"bool","default":"0","nvs":["bl_low"]},
{"key":"swap_xy","kind":"bool","default":"0","nvs":["swap_xy"]},
{"key":"mirror_x","kind":"bool","default":"0","nvs":["mirror_x"]},
{"key":"mirror_y","kind":"bool","default":"0","nvs":["mirror_y"]},
{"key":"bgr","kind":"bool","default":"0","nvs":["bgr"]},
{"key":"swap_bytes","kind":"bool","default":"0","nvs":["swap_bytes"]},
{"key":"invert","kind":"bool","default":"0","nvs":["invert"]},
{"key":"rot","kind":"rot","words":["0","90","180","270"],"default_from":"rotm","nvs":["rot"]},
{"key":"rotm","kind":"rot","words":["0","90","180","270"],"default":"0","nvs":["rotm"]},
{"key":"rotby","kind":"path","words":["auto","controller","cpu","ppa"],"default":"","nvs":["rotby"]},
{"key":"madctl","kind":"byte","range":[-1,255],"default":"-1","nvs":["madctl"]},
{"key":"tsda","kind":"int","default":"-1","nvs":["tsda"]},
{"key":"tscl","kind":"int","default":"-1","nvs":["tscl"]},
{"key":"trst","kind":"int","default":"-1","nvs":["trst"]},
{"key":"tctrl","kind":"str","size":16,"default":"","nvs":["tctrl"]},
{"key":"tirq","kind":"int","default":"-1","nvs":["tirq"]},
{"key":"tadr","kind":"int","default":"0","nvs":["tadr"]},
{"key":"tcs","kind":"int","default":"-1","nvs":["tcs"]},
{"key":"tmiso","kind":"int","default":"-1","nvs":["tmiso"]},
{"key":"tcal","kind":"fit","count":5,"default":"-1,-1,-1,-1,-1","nvs":["tcal0","tcal1","tcal2","tcal3","tcal4"]},
{"key":"wmm","kind":"int","default":"0","nvs":["wmm"]},
{"key":"hmm","kind":"int","default":"0","nvs":["hmm"]},
{"key":"dmm","kind":"int","default":"0","nvs":["dmm"]},
{"key":"pxa","kind":"aspect","range":[750,1333],"default":"0","nvs":["pxa"]},
{"key":"pxby","kind":"pixel_by","words":["auto","off","stretch","ppa"],"default":"","nvs":["pxby"]},
{"key":"dsicopy","kind":"copy","words":["auto","ppa","cpu"],"default":"","nvs":["dsicopy"]},
{"key":"shape","kind":"shape","words":["rect","round"],"default":"","nvs":["shape"]},
{"key":"epd","kind":"epd","words":["proven","tricolour"],"default":"","nvs":["epd"]},
{"key":"epdopt","kind":"str","size":4,"default":"","nvs":["epdopt"]},
{"key":"rgb","kind":"rgb","count":8,"default":"0,0,0,0,0,0,0,0","nvs":["rpclk","rhpw","rhbp","rhfp","rvpw","rvbp","rvfp","rhsl","rvsl","rdeh","rpn"]},
{"key":"rgbrst","kind":"bool","default":"0","nvs":["rrst"]},
{"key":"bb","kind":"int","default":"0","nvs":["rbb"]},
{"key":"gap","kind":"list","count":2,"default":"0,0","nvs":["gapx","gapy"]},
{"key":"ispi","kind":"list","count":3,"default":"-1,-1,-1","nvs":["ics","isck","isda"]},
{"key":"keys","kind":"list","count":6,"default":"-1,-1,-1,-1,-1,-1","nvs":["k0","k1","k2","k3","k4","k5"]},
{"key":"dsi","kind":"list","count":4,"default":"0,0,0,0","nvs":["dln","dmbps","dldo","dldomv"]},
{"key":"exp","kind":"str","size":16,"default":"","nvs":["exp"]},
{"key":"expa","kind":"int","default":"0","nvs":["expa"]},
{"key":"expbus","kind":"list","count":2,"default":"-1,-1","nvs":["exsda","exscl"]},
{"key":"expio","kind":"list","count":7,"default":"-1,-1,-1,-1,-1,-1,-1","nvs":["x0","x1","x2","x3","x4","x5","x6"]},
{"key":"explow","kind":"int","default":"10","nvs":["exlow"]},
{"key":"expup","kind":"int","default":"0","nvs":["exup"]},
{"key":"exhold","kind":"holds","default":"","nvs":["exhold"]},
{"key":"pwr","kind":"power","default":"","nvs":["pwr"]},
{"key":"sdio","kind":"list","count":7,"default":"-1,-1,-1,-1,-1,-1,-1","nvs":["sdio0","sdio1","sdio2","sdio3","sdio4","sdio5","sdio6"]},
{"key":"batt","kind":"list","count":4,"default":"-1,0,-1,0","nvs":["bat0","bat1","bat2","bat3"]}]`);
// END setup_fields
