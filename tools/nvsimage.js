// @req WEB-24
// @req WEB-16
// @req HW-51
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

// A setup line read as panel_setup.c reads it: first `key=` wins, a list stops at its first non-number.
function nvsSetupFields(line) {
  const f = {};
  for (const tok of line.trim().split(/\s+/)) {
    const i = tok.indexOf('=');
    if (i > 0 && !(tok.slice(0, i) in f)) f[tok.slice(0, i)] = tok.slice(i + 1);
  }
  const list = (k, n, d) => {
    const v = [];
    for (const x of (f[k] || '').split(',')) if (v.length < n && /^-?\d+$/.test(x)) v.push(+x); else break;
    return v.concat(Array(n - v.length).fill(d));
  };
  return {f, list, int: (k, d) => (k in f ? parseInt(f[k], 10) || 0 : d),
          on: k => /^[1ty]/.test(f[k] || ''), str: (k, n, d) => (k in f ? f[k] : d).slice(0, n - 1)};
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

// What the door's `setup` verb would store for this line, in panel_config_store's order; `mac=` is the door's check.
function nvsPanelcfg(line) {
  const {f, list, int, on, str} = nvsSetupFields(line);
  const sig = list('sig', 8, -1), rgb = list('rgb', 8, null).includes(null) ? Array(8).fill(0) : list('rgb', 8, 0);
  if (!f.id || int('w', 0) <= 0 || int('h', 0) <= 0 || (sig[0] < 0 && f.bus !== 'dsi')) {   // DSI: rst may be absent (HW-69)
    throw new Error('this setup line does not describe a panel');
  }
  const ns = 'panelcfg', i32 = (k, v) => [ns, k, 'i32', v], u8 = (k, v) => [ns, k, 'u8', v ? 1 : 0];
  return [[ns, 'id', 'string', str('id', 32, '')], [ns, 'ctrl', 'string', str('ctrl', 24, 'unknown')],
    i32('bus', {spi: 1, rgb: 3, dsi: 4, qspi: 5}[f.bus] || 2), i32('w', int('w', 0)), i32('h', int('h', 0)), i32('dw', int('dw', 0)),
    ...sig.map((v, i) => i32('s' + i, v)), ...list('data', 16, -1).map((v, i) => i32('d' + i, v)),
    ...['bl_low', 'swap_xy', 'mirror_x', 'mirror_y', 'bgr', 'swap_bytes', 'invert'].map(k => u8(k, on(k))),
    i32('tsda', int('tsda', -1)), i32('tscl', int('tscl', -1)), i32('trst', int('trst', -1)),
    i32('tirq', int('tirq', -1)), i32('tadr', Number(f.tadr) || 0),   // @req HW-64
    i32('tcs', int('tcs', -1)), i32('tmiso', int('tmiso', -1)),
    ...list('tcal', 5, -1).map((count, item) => i32('tcal' + item, count)),   // @req HW-40: an XPT2046's fit, -1 none
    i32('wmm', int('wmm', 0)), i32('hmm', int('hmm', 0)), i32('dmm', int('dmm', 0)),
    i32('pxa', int('pxa', 0) >= 750 && int('pxa', 0) <= 1333 ? int('pxa', 0) : 0),   // @req HW-95: the door's range
    [ns, 'pxby', 'string', ''],   // @req HW-95: the page never chooses; the panel's auto
    [ns, 'dsicopy', 'string', ''],   // @req HW-93: the page never chooses; the panel's auto
    [ns, 'shape', 'string', /^(rect|round)$/.test(f.shape || '') ? f.shape : ''], [ns, 'tctrl', 'string', str('tctrl', 16, '')],
    ...['rpclk', 'rhpw', 'rhbp', 'rhfp', 'rvpw', 'rvbp', 'rvfp'].map((k, i) => i32(k, rgb[i])),
    ...['rhsl', 'rvsl', 'rdeh', 'rpn'].map((k, i) => u8(k, rgb[7] & (1 << i))),
    ...list('dsi', 4, 0).map((v, i) => i32(['dln', 'dmbps', 'dldo', 'dldomv'][i], v)),   // @req HW-69
    ...list('ispi', 3, -1).map((v, i) => i32(['ics', 'isck', 'isda'][i], v)),
    ...list('keys', 6, -1).map((v, i) => i32('k' + i, v)),   // @req HW-33 @req HW-42
    u8('rrst', on('rgbrst')), i32('rbb', int('bb', 0)),
    ...list('gap', 2, 0).map((v, i) => i32(['gapx', 'gapy'][i], v)),
    [ns, 'exp', 'string', str('exp', 16, '')], i32('expa', 'expa' in f ? parseInt(f.expa) || 0 : 0),   // @req HW-67: 0x20 or 32
    ...list('expbus', 2, -1).map((v, i) => i32(['exsda', 'exscl'][i], v)),
    ...list('expio', 7, -1).map((pin, role) => i32('x' + role, pin)), i32('exlow', int('explow', 10)),
    i32('exup', int('expup', 0)), [ns, 'exhold', 'string', nvsHolds(f.exhold)],
    ...list('sdio', 7, -1).map((pin, line) => i32('sdio' + line, pin)),   // @req HW-88
    ...list('batt', 4, -1).map((value, item) => i32('bat' + item, value)),   // @req HW-132
    [ns, 'pwr', 'string', nvsPower(f.pwr)],   // @req HW-83
    [ns, 'src', 'string', 'page']];   // DEV-28: who wrote it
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
